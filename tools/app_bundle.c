#if defined(__MACH__)
#define _DARWIN_C_SOURCE 1
#else
#define _POSIX_C_SOURCE 200809L
#endif
#include "app_bundle.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>
#if defined(__MACH__) && !defined(RAPIDC_AB_PORTABLE)
#include <CommonCrypto/CommonDigest.h>
#define AB_SYSTEM_DIGEST 1
#endif

static AbStatus ab_validate(const AbBundle *bundle);

/* STAGING */

typedef struct as_item {
    const AbFile *file;
    size_t shared;
} as_item;

typedef struct as_plan {
    as_item *items;
    size_t max_path, max_target, actions;
} as_plan;

static bool as_path(const uint8_t *p, size_t n) {
    if (!p || !n) return false;
    size_t start = 0;
    for (size_t i = 0; i <= n; ++i) {
        if (i == n || p[i] == '/') {
            size_t len = i - start;
            if (!len || (len == 1 && p[start] == '.') ||
                (len == 2 && p[start] == '.' && p[start + 1] == '.')) return false;
            start = i + 1;
        } else if (p[i] < 32 || p[i] == 127 || p[i] == '\\' || p[i] == ':') {
            return false;
        } else if (p[i] >= 0x80) {
            /* The same spelling goes into UTF-8 ZIP names and XML seals. */
            uint8_t lead = p[i];
            if (lead < 0xc2 || lead > 0xf4) return false;
            unsigned extra = lead < 0xe0 ? 1 : lead < 0xf0 ? 2 : 3;
            if (extra > n - i - 1) return false;
            uint8_t next = p[i + 1];
            if ((lead == 0xe0 && next < 0xa0) || (lead == 0xed && next >= 0xa0) ||
                (lead == 0xf0 && next < 0x90) || (lead == 0xf4 && next >= 0x90) ||
                (lead == 0xef && next == 0xbf && p[i + 2] >= 0xbe)) return false;
            for (unsigned j = 0; j < extra; ++j)
                if ((p[++i] & 0xc0) != 0x80) return false;
        }
    }
    return true;
}

/* A slash sorts before any valid filename byte. Each directory's children
 * then form one contiguous range, immediately after any conflicting file. */
static unsigned as_key(unsigned char c) {
    if (c == '/') return 1;
    return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
}

static int as_order(const void *left, const void *right) {
    const as_item *a = left, *b = right;
    const char *x = a->file->path, *y = b->file->path;
    while (*x && as_key(*x) == as_key(*y)) { ++x; ++y; }
    return (int)as_key(*x) - (int)as_key(*y);
}

static AbStatus as_common(const char *a, const char *b, size_t *shared) {
    bool alias = false;
    size_t i = 0;
    while (as_key(a[i]) == as_key(b[i])) {
        if (!a[i]) return AB_DUPLICATE;
        if (a[i] != b[i]) alias = true;
        if (a[i] == '/') {
            if (alias) return AB_DUPLICATE;
            *shared = i + 1;
        }
        ++i;
    }
    if ((!a[i] && b[i] == '/') || (!b[i] && a[i] == '/')) return AB_BAD_PATH;
    return AB_OK;
}

static AbStatus as_prepare(const AbBundle *bundle, as_plan *plan) {
    if (!bundle || !bundle->name || !bundle->files || !bundle->count) return AB_INVALID;
    size_t name_len = strlen(bundle->name);
    if (name_len <= 4 || strcmp(bundle->name + name_len - 4, ".app") ||
        strchr(bundle->name, '/') || !as_path((const uint8_t *)bundle->name, name_len))
        return AB_BAD_PATH;
    if (bundle->count > PTRDIFF_MAX / sizeof(AbFile) ||
        bundle->count > PTRDIFF_MAX / sizeof(as_item)) return AB_OVERFLOW;
    plan->items = calloc(bundle->count, sizeof(*plan->items));
    if (!plan->items) return AB_NO_MEMORY;
    for (size_t i = 0; i < bundle->count; ++i) {
        const AbFile *f = &bundle->files[i];
        if (!f->path) return AB_BAD_PATH;
        size_t len = strlen(f->path);
        if (!as_path((const uint8_t *)f->path, len)) return AB_BAD_PATH;
        if (f->data.size && !f->data.data) return AB_INVALID;
        if (f->data.size > PTRDIFF_MAX) return AB_OVERFLOW;
        if (f->mode == (AB_SYMLINK | 0777)) {
            if (!as_path(f->data.data, f->data.size)) return AB_BAD_PATH;
            if (f->data.size > plan->max_target) plan->max_target = f->data.size;
        } else if (f->mode && f->mode != 0644 && f->mode != 0755) return AB_INVALID;
        if (len > plan->max_path) plan->max_path = len;
        plan->items[i].file = f;
    }
    qsort(plan->items, bundle->count, sizeof(*plan->items), as_order);
    plan->actions = bundle->count;
    for (size_t i = 0; i < bundle->count; ++i) {
        as_item *item = plan->items + i;
        if (i) {
            AbStatus status = as_common(item[-1].file->path, item->file->path, &item->shared);
            if (status != AB_OK) return status;
        }
        for (const char *p = item->file->path + item->shared; *p; ++p) {
            if (*p != '/') continue;
            if (plan->actions == SIZE_MAX) return AB_OVERFLOW;
            ++plan->actions;
        }
    }
    return AB_OK;
}

static AbStatus ab_validate(const AbBundle *bundle) {
    as_plan plan = {0};
    AbStatus status = as_prepare(bundle, &plan);
    free(plan.items);
    return status;
}

typedef struct as_created {
    const char *path;
    size_t prefix; /* Directory prefix length, or zero for a leaf. */
} as_created;

typedef struct as_stage {
    as_created *created;
    size_t count;
    char *scratch, *target;
} as_stage;

static int as_open_dir(int parent, const char *name) {
    return openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
}

/* Only descend through a single component per open. New directories must
 * be created exclusively, even on filesystems with additional name aliases. */
static int as_parent(int root, const char *path, size_t shared, as_stage *stage, char **leaf) {
    int dir = root;
    char *part = stage->scratch, *slash;
    while ((slash = strchr(part, '/')) != NULL) {
        *slash = 0;
        size_t len = (size_t)(slash - stage->scratch);
        bool create = len >= shared;
        if (create) {
            if (mkdirat(dir, part, 0700)) goto fail;
            stage->created[stage->count++] = (as_created){path, len};
        }
        int next = as_open_dir(dir, part);
        if (next < 0) goto fail;
        if (dir != root) close(dir);
        dir = next;
        if (create && fchmod(dir, 0755)) goto fail;
        part = slash + 1;
    }
    *leaf = part;
    return dir;
fail:
    if (dir != root) close(dir);
    return -1;
}

static bool as_leaf(int dir, const char *leaf, const AbFile *file, as_stage *stage) {
    if (file->mode == (AB_SYMLINK | 0777)) {
        memcpy(stage->target, file->data.data, file->data.size);
        stage->target[file->data.size] = 0;
        if (symlinkat(stage->target, dir, leaf)) return false;
        stage->created[stage->count++] = (as_created){file->path, 0};
        return true;
    }
    int fd = openat(dir, leaf, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    stage->created[stage->count++] = (as_created){file->path, 0};
    size_t pos = 0;
    while (pos < file->data.size) {
        size_t n = file->data.size - pos;
        if (n > 1048576) n = 1048576;
        ssize_t written = write(fd, file->data.data + pos, n);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) break;
        pos += (size_t)written;
    }
    bool ok = pos == file->data.size && !fchmod(fd, file->mode ? file->mode : 0644);
    return close(fd) == 0 && ok;
}

/* Reverse only successful creations. Never recursively remove other
 * contents or follow links encountered during rollback. */
static void as_discard(int root, as_stage *stage) {
    while (stage->count) {
        as_created item = stage->created[--stage->count];
        size_t n = item.prefix ? item.prefix : strlen(item.path);
        memcpy(stage->scratch, item.path, n);
        stage->scratch[n] = 0;
        char *leaf;
        int dir = as_parent(root, item.path, SIZE_MAX, stage, &leaf);
        if (dir < 0) continue;
        unlinkat(dir, leaf, item.prefix ? AT_REMOVEDIR : 0);
        if (dir != root) close(dir);
    }
}

static AbStatus as_write_tree(int root, const as_plan *plan, size_t count, as_stage *stage) {
    int dir = root;
    bool ok = true;
    for (size_t i = 0; i < count; ++i) {
        const as_item *item = &plan->items[i];
        const char *path = item->file->path, *leaf = path + item->shared;
        if (strchr(leaf, '/') || (i && strchr(item[-1].file->path + item->shared, '/'))) {
            if (dir != root) close(dir);
            memcpy(stage->scratch, path, strlen(path) + 1);
            char *name;
            dir = as_parent(root, path, item->shared, stage, &name);
            if (dir < 0) return AB_IO_ERROR;
            leaf = name;
        }
        if (!as_leaf(dir, leaf, item->file, stage)) { ok = false; break; }
    }
    if (dir != root) close(dir);
    return ok && !fchmod(root, 0755) ? AB_OK : AB_IO_ERROR;
}

AbStatus ab_write(const AbBundle *bundle, const char *parent) {
    if (!parent || !*parent) return AB_INVALID;
    as_plan plan = {0};
    as_stage stage = {0};
    AbStatus status = as_prepare(bundle, &plan);
    if (status != AB_OK) goto done;
    if (plan.actions > PTRDIFF_MAX / sizeof(*stage.created)) {
        status = AB_OVERFLOW;
        goto done;
    }
    stage.created = malloc(plan.actions * sizeof(*stage.created));
    stage.scratch = malloc(plan.max_path + 1);
    if (plan.max_target) stage.target = malloc(plan.max_target + 1);
    if (!stage.created || !stage.scratch || (plan.max_target && !stage.target)) {
        status = AB_NO_MEMORY;
        goto done;
    }
    status = AB_IO_ERROR;
    int dir = as_open_dir(AT_FDCWD, parent);
    if (dir < 0) goto done;
    if (mkdirat(dir, bundle->name, 0700)) {
        if (errno == EEXIST) status = AB_DUPLICATE;
    } else {
        int root = as_open_dir(dir, bundle->name);
        if (root >= 0) {
            status = as_write_tree(root, &plan, bundle->count, &stage);
            if (status != AB_OK) as_discard(root, &stage);
            close(root);
        }
        if (status != AB_OK) unlinkat(dir, bundle->name, AT_REMOVEDIR);
    }
    close(dir);
done:
    free(stage.target);
    free(stage.scratch);
    free(stage.created);
    free(plan.items);
    return status;
}

/* ZIP */

/* Classic ZIP, with known sizes in both headers and no data descriptors.
 * All-ones count, size and offset fields are reserved for ZIP64. */
enum { az_local = 30, az_central = 46, az_end = 22 };
static const char az_prefix[] = "Payload/";

typedef struct az_entry {
    const AbFile *file;
    uint32_t offset;
    uint16_t name_len;
} az_entry;

typedef struct az_buffer {
    uint8_t *data;
    size_t len, cap;
} az_buffer;

static void az_put16(uint8_t *p, uint16_t n) {
    p[0] = (uint8_t)n;
    p[1] = (uint8_t)(n >> 8);
}

static void az_put32(uint8_t *p, uint32_t n) {
    az_put16(p, (uint16_t)n);
    az_put16(p + 2, (uint16_t)(n >> 16));
}

static int az_compare(const void *a, const void *b) {
    const az_entry *x = a, *y = b;
    return strcmp(x->file->path, y->file->path);
}

static AbStatus az_reserve(az_buffer *z, size_t add) {
    if (add >= UINT32_MAX - z->len) return AB_OVERFLOW;
    size_t need = z->len + add;
    if (need <= z->cap) return AB_OK;
    size_t cap = z->cap > UINT32_MAX / 2 ? UINT32_MAX - 1 : 2 * z->cap;
    if (cap < 4096) cap = 4096;
    if (cap < need) cap = need;
    uint8_t *data = realloc(z->data, cap);
    if (!data) return AB_NO_MEMORY;
    z->data = data;
    z->cap = cap;
    return AB_OK;
}

/* Reset between entries to reuse the compressor but never its dictionary.
 * Write directly into the ZIP buffer, reacquiring the pointer after growth. */
static AbStatus az_payload(az_buffer *z, z_stream *stream, CsBytes input) {
    if (!stream) {
        AbStatus status = az_reserve(z, input.size);
        if (status != AB_OK) return status;
        if (input.size) memcpy(z->data + z->len, input.data, input.size);
        z->len += input.size;
        return AB_OK;
    }
    if (deflateReset(stream) != Z_OK) return AB_COMPRESSION_ERROR;
    stream->next_in = (Bytef *)input.data;
    stream->avail_in = (uInt)input.size;
    for (;;) {
        AbStatus status = az_reserve(z, 1);
        if (status != AB_OK) return status;
        uInt room = (uInt)(z->cap - z->len);
        stream->next_out = z->data + z->len;
        stream->avail_out = room;
        int result = deflate(stream, Z_FINISH);
        z->len += room - stream->avail_out;
        if (result == Z_STREAM_END) return AB_OK;
        if (result == Z_MEM_ERROR) return AB_NO_MEMORY;
        if (result != Z_OK || room == stream->avail_out) return AB_COMPRESSION_ERROR;
    }
}

static AbStatus az_write(az_buffer *z, z_stream *stream, const char *app, az_entry *e) {
    const AbFile *f = e->file;
    AbStatus status = az_reserve(z, az_local + e->name_len);
    if (status != AB_OK) return status;
    e->offset = (uint32_t)z->len;
    uint8_t *p = z->data + z->len;
    memset(p, 0, az_local);
    az_put32(p, 0x04034b50);
    az_put16(p + 4, 20);
    az_put16(p + 6, 0x0800); /* UTF-8 names */
    az_put16(p + 8, stream ? AB_DEFLATE : AB_STORE);
    az_put16(p + 12, 0x0021); /* 1980-01-01 at midnight */
    az_put32(p + 14, (uint32_t)crc32(0, f->data.data, (uInt)f->data.size));
    az_put32(p + 22, (uint32_t)f->data.size);
    az_put16(p + 26, e->name_len);
    size_t prefix = sizeof(az_prefix) - 1, name = strlen(app);
    p += az_local;
    memcpy(p, az_prefix, prefix);
    memcpy(p + prefix, app, name);
    p[prefix + name] = '/';
    memcpy(p + prefix + name + 1, f->path, e->name_len - prefix - name - 1);
    z->len += az_local + e->name_len;
    size_t start = z->len;
    status = az_payload(z, stream, f->data);
    if (status == AB_OK) az_put32(z->data + e->offset + 18, (uint32_t)(z->len - start));
    return status;
}

static void az_directory(az_buffer *z, const az_entry *entries, size_t count) {
    size_t start = z->len;
    for (size_t i = 0; i < count; i++) {
        const az_entry *e = &entries[i];
        const uint8_t *local = z->data + e->offset;
        uint8_t *p = z->data + z->len;
        memset(p, 0, az_central);
        az_put32(p, 0x02014b50);
        az_put16(p + 4, 0x0314); /* Unix, ZIP 2.0 */
        memcpy(p + 6, local + 4, az_local - 4);
        uint32_t mode = e->file->mode ? e->file->mode : 0644;
        if ((mode & AB_SYMLINK) != AB_SYMLINK) mode |= 0100000;
        az_put32(p + 38, mode << 16);
        az_put32(p + 42, e->offset);
        memcpy(p + az_central, local + az_local, e->name_len);
        z->len += az_central + e->name_len;
    }
    uint8_t *end = z->data + z->len;
    memset(end, 0, az_end);
    az_put32(end, 0x06054b50);
    az_put16(end + 8, (uint16_t)count);
    az_put16(end + 10, (uint16_t)count);
    az_put32(end + 12, (uint32_t)(z->len - start));
    az_put32(end + 16, (uint32_t)start);
    z->len += az_end;
}

AbStatus ab_ipa(const AbBundle *bundle, AbMethod method, uint8_t **out, size_t *size) {
    if (out) *out = NULL;
    if (size) *size = 0;
    if (!out || !size || !bundle || (method != AB_STORE && method != AB_DEFLATE))
        return AB_INVALID;
    if (bundle->count >= UINT16_MAX) return AB_OVERFLOW;
    AbStatus status = ab_validate(bundle);
    if (status != AB_OK) return status;
    size_t count = bundle->count, app = strlen(bundle->name);
    if (app > UINT16_MAX - sizeof(az_prefix)) return AB_OVERFLOW;
    az_entry *entries = count ? malloc(count * sizeof(*entries)) : NULL;
    if (count && !entries) return AB_NO_MEMORY;
    az_buffer z = {0};
    z_stream stream = {0};
    uint64_t directory = az_end, local = 0;
    for (size_t i = 0; i < count; i++) {
        const AbFile *f = &bundle->files[i];
        size_t path = strlen(f->path);
        if (path > UINT16_MAX - sizeof(az_prefix) - app || f->data.size >= UINT32_MAX) {
            status = AB_OVERFLOW;
            goto done;
        }
        uint16_t len = (uint16_t)(sizeof(az_prefix) + app + path);
        entries[i] = (az_entry){f, 0, len};
        directory += az_central + len;
        local += az_local + len;
        if (method == AB_STORE) local += f->data.size;
    }
    if (directory + local >= UINT32_MAX) { status = AB_OVERFLOW; goto done; }
    if (count > 1) qsort(entries, count, sizeof(*entries), az_compare);
    if (method == AB_DEFLATE) {
        int rc = deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS,
                              8, Z_DEFAULT_STRATEGY);
        if (rc != Z_OK) {
            status = rc == Z_MEM_ERROR ? AB_NO_MEMORY : AB_COMPRESSION_ERROR;
            goto done;
        }
    } else {
        status = az_reserve(&z, (size_t)(directory + local));
    }
    for (size_t i = 0; i < count && status == AB_OK; i++)
        status = az_write(&z, method == AB_DEFLATE ? &stream : NULL, bundle->name, &entries[i]);
    if (method == AB_DEFLATE && deflateEnd(&stream) != Z_OK && status == AB_OK)
        status = AB_COMPRESSION_ERROR;
    if (status == AB_OK) status = az_reserve(&z, (size_t)directory);
    if (status == AB_OK) {
        az_directory(&z, entries, count);
        *out = z.data;
        *size = z.len;
    }
done:
    if (status != AB_OK) free(z.data);
    free(entries);
    return status;
}

/* SIGNING */

const char *ab_status_string(AbStatus status) {
    switch (status) {
    case AB_OK: return "success";
    case AB_INVALID: return "invalid bundle arguments";
    case AB_NO_MEMORY: return "allocation failed";
    case AB_OVERFLOW: return "output too large";
    case AB_BAD_PATH: return "invalid bundle path";
    case AB_DUPLICATE: return "duplicate bundle entry";
    case AB_SIGN_ERROR: return "cannot sign target";
    case AB_IO_ERROR: return "cannot stage bundle";
    case AB_COMPRESSION_ERROR: return "compression failed";
    }
    return "unknown bundle error";
}

void ab_free(AbBundle *bundle) {
    if (!bundle) return;
    for (size_t i = 0; i < bundle->count; ++i) {
        free((void *)bundle->files[i].path);
        free((void *)bundle->files[i].data.data);
    }
    free(bundle->files);
    free(bundle->name);
    *bundle = (AbBundle){0};
}

typedef struct AbXml {
    uint8_t *data;
    size_t size, capacity;
    AbStatus error;
} AbXml;

static void ab_append(AbXml *xml, const void *bytes, size_t size) {
    if (xml->error || !size) return;
    if (size > UINT32_MAX - xml->size) { xml->error = AB_OVERFLOW; return; }
    size_t need = xml->size + size;
    if (need > xml->capacity) {
        size_t next = xml->capacity ? xml->capacity : 1024;
        while (next < need) next = next > SIZE_MAX / 2 ? need : next * 2;
        uint8_t *p = realloc(xml->data, next);
        if (!p) { xml->error = AB_NO_MEMORY; return; }
        xml->data = p;
        xml->capacity = next;
    }
    memcpy(xml->data + xml->size, bytes, size);
    xml->size = need;
}

static void ab_text(AbXml *xml, const char *s) {
    ab_append(xml, s, strlen(s));
}

static void ab_escape(AbXml *xml, const uint8_t *p, size_t n) {
    size_t start = 0;
    for (size_t i = 0; i < n; ++i) {
        if (p[i] < 32) { xml->error = AB_BAD_PATH; return; }
        if (p[i] != '&' && p[i] != '<' && p[i] != '>') continue;
        ab_append(xml, p + start, i - start);
        ab_text(xml, p[i] == '&' ? "&amp;" : p[i] == '<' ? "&lt;" : "&gt;");
        start = i + 1;
    }
    if (start < n) ab_append(xml, p + start, n - start);
}

static void ab_string(AbXml *xml, const char *s) {
    ab_text(xml, "<string>");
    ab_escape(xml, (const uint8_t *)s, strlen(s));
    ab_text(xml, "</string>\n");
}

static void ab_plist(AbXml *xml) {
    ab_text(xml, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                 "<plist version=\"1.0\">\n<dict>\n");
}

static AbStatus ab_finish(AbXml *xml, CsBytes *result) {
    ab_text(xml, "</dict>\n</plist>\n");
    if (xml->error) {
        free(xml->data);
        return xml->error;
    }
    *result = (CsBytes){xml->data, xml->size};
    return AB_OK;
}

static AbStatus ab_info(const AbOptions *opt, const AbTarget *t, CsBytes *result) {
    AbXml xml = {0};
    ab_plist(&xml);
    ab_text(&xml, "<key>CFBundleDevelopmentRegion</key><string>en</string>\n"
                  "<key>CFBundleExecutable</key>");
    ab_string(&xml, t->executable);
    ab_text(&xml, "<key>CFBundleIdentifier</key>");
    ab_string(&xml, t->identifier);
    ab_text(&xml, "<key>CFBundleInfoDictionaryVersion</key><string>6.0</string>\n"
                  "<key>CFBundleName</key>");
    ab_string(&xml, t->executable);
    ab_text(&xml, "<key>CFBundlePackageType</key>");
    ab_string(&xml, t->kind == AB_APP ? "APPL" : t->kind == AB_FRAMEWORK ? "FMWK" : "XPC!");
    ab_text(&xml, "<key>CFBundleShortVersionString</key><string>1.0</string>\n"
                  "<key>CFBundleSupportedPlatforms</key><array>");
    ab_string(&xml, opt->simulator ? "iPhoneSimulator" : "iPhoneOS");
    ab_text(&xml, "</array>\n<key>CFBundleVersion</key><string>1</string>\n"
                  "<key>MinimumOSVersion</key>");
    ab_string(&xml, opt->minimum_os ? opt->minimum_os : "17.0");
    if (t->kind == AB_APP)
        ab_text(&xml, "<key>LSRequiresIPhoneOS</key><true/>\n"
                      "<key>UIDeviceFamily</key><array><integer>1</integer>"
                      "<integer>2</integer></array>\n");
    return ab_finish(&xml, result);
}

static void ab_data(AbXml *xml, const uint8_t *bytes, size_t n) {
    static const char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    ab_text(xml, "<data>");
    for (size_t i = 0; i < n; i += 3) {
        uint32_t x = (uint32_t)bytes[i] << 16;
        if (i + 1 < n) x |= (uint32_t)bytes[i + 1] << 8;
        if (i + 2 < n) x |= bytes[i + 2];
        char group[4] = {alphabet[x >> 18], alphabet[(x >> 12) & 63],
                         i + 1 < n ? alphabet[(x >> 6) & 63] : '=',
                         i + 2 < n ? alphabet[x & 63] : '='};
        ab_append(xml, group, sizeof(group));
    }
    ab_text(xml, "</data>\n");
}

/* The legacy files dictionary uses SHA-1. The version 2 seals and the
 * CodeDirectory independently bind every regular resource with SHA-256. */
#ifndef AB_SYSTEM_DIGEST
static uint32_t ab_rotl(uint32_t x, unsigned amount) {
    return (x << amount) | (x >> (32 - amount));
}

static void ab_sha1_block(uint32_t state[5], const uint8_t block[64]) {
    uint32_t w[80];
    for (unsigned i = 0; i < 16; ++i) {
        const uint8_t *p = block + 4 * i;
        w[i] = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
    }
    for (unsigned i = 16; i < 80; ++i)
        w[i] = ab_rotl(w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16], 1);
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3], e = state[4];
    for (unsigned i = 0; i < 80; ++i) {
        uint32_t v;
        if (i < 20) v = ((b & c) | (~b & d)) + 0x5a827999u;
        else if (i < 40) v = (b ^ c ^ d) + 0x6ed9eba1u;
        else if (i < 60) v = ((b & c) | (b & d) | (c & d)) + 0x8f1bbcdcu;
        else v = (b ^ c ^ d) + 0xca62c1d6u;
        uint32_t t = ab_rotl(a, 5) + v + e + w[i];
        e = d; d = c; c = ab_rotl(b, 30); b = a; a = t;
    }
    state[0] += a; state[1] += b; state[2] += c; state[3] += d; state[4] += e;
}
#endif

static void ab_sha1(CsBytes bytes, uint8_t result[20]) {
#ifdef AB_SYSTEM_DIGEST
    static const uint8_t empty = 0;
    CC_SHA1(bytes.size ? bytes.data : &empty, (CC_LONG)bytes.size, result);
#else
    uint32_t state[] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0};
    size_t pos = 0;
    while (bytes.size - pos >= 64) {
        ab_sha1_block(state, bytes.data + pos);
        pos += 64;
    }
    size_t n = bytes.size - pos, end = n >= 56 ? 128 : 64;
    uint8_t last[128] = {0};
    if (n) memcpy(last, bytes.data + pos, n);
    last[n] = 0x80;
    for (unsigned i = 0; i < 8; ++i)
        last[end - 1 - i] = (uint8_t)(((uint64_t)bytes.size * 8) >> (8 * i));
    ab_sha1_block(state, last);
    if (end == 128) ab_sha1_block(state, last + 64);
    for (unsigned i = 0; i < 20; ++i) result[i] = (uint8_t)(state[i / 4] >> (24 - 8 * (i % 4)));
#endif
}

AbStatus ab_info_plist(const AbOptions *options, const AbTarget *target, CsBytes *out) {
    if (out) *out = (CsBytes){0};
    if (!out || !options || !target || (unsigned)target->kind >= AB_DYLIB ||
        !target->executable || !target->identifier) return AB_INVALID;
    return ab_info(options, target, out);
}

typedef struct AbWork {
    const AbTarget *target;
    const char *root, *executable, *seal;
    size_t depth;
    CsBytes plist;
} AbWork;

static int ab_file_order(const void *x, const void *y) {
    const AbFile *a = x, *b = y;
    return strcmp(a->path, b->path);
}

static int ab_target_order(const void *x, const void *y) {
    const AbWork *a = x, *b = y;
    if (a->depth != b->depth) return a->depth > b->depth ? -1 : 1;
    return strcmp(a->root, b->root);
}

/* All code targets and resource paths are known before signing. Sorting
 * once makes each nested directory a contiguous range of files. */
static size_t ab_lower(const AbBundle *bundle, const char *name) {
    size_t low = 0, high = bundle->count;
    while (low < high) {
        size_t mid = low + (high - low) / 2;
        if (strcmp(bundle->files[mid].path, name) < 0) low = mid + 1;
        else high = mid;
    }
    return low;
}

static void ab_rules(AbXml *xml, bool v2) {
    ab_text(xml, v2 ? "<key>rules2</key>\n<dict>\n" : "<key>rules</key>\n<dict>\n");
    if (v2) ab_text(xml,
        "<key>.*\\.dSYM($|/)</key><dict><key>weight</key><real>11</real></dict>\n"
        "<key>^(.*/)?\\.DS_Store$</key><dict><key>omit</key><true/>"
        "<key>weight</key><real>2000</real></dict>\n");
    ab_text(xml,
        "<key>^.*</key><true/>\n"
        "<key>^.*\\.lproj/</key><dict><key>optional</key><true/>"
        "<key>weight</key><real>1000</real></dict>\n"
        "<key>^.*\\.lproj/locversion.plist$</key><dict><key>omit</key><true/>"
        "<key>weight</key><real>1100</real></dict>\n"
        "<key>^Base\\.lproj/</key><dict><key>weight</key><real>1010</real></dict>\n");
    if (v2) {
        ab_text(xml,
            "<key>^Info\\.plist$</key><dict><key>omit</key><true/>"
            "<key>weight</key><real>20</real></dict>\n"
            "<key>^PkgInfo$</key><dict><key>omit</key><true/>"
            "<key>weight</key><real>20</real></dict>\n"
            "<key>^embedded\\.provisionprofile$</key><dict><key>weight</key>"
            "<real>20</real></dict>\n"
            "<key>^version\\.plist$</key><dict><key>weight</key><real>20</real></dict>\n");
    } else ab_text(xml, "<key>^version.plist$</key><true/>\n");
    ab_text(xml, "</dict>\n");
}

static void ab_seal_entry(AbXml *xml, const AbFile *file, const char *name, bool v2) {
    const char *last = strrchr(name, '/');
    const char *base = last ? last + 1 : name;
    bool link = (file->mode & 0170000) == AB_SYMLINK;
    if (v2 && (!strcmp(name, "Info.plist") || !strcmp(name, "PkgInfo") ||
               !strcmp(base, ".DS_Store"))) return;
    if (!v2 && link) return;
    bool optional = strstr(name, ".lproj/") && strncmp(name, "Base.lproj/", 11);
    if (last && last - name >= 6 && !memcmp(last - 6, ".lproj", 6) &&
        !strcmp(base, "locversion.plist")) return;
    ab_text(xml, "<key>");
    ab_escape(xml, (const uint8_t *)name, strlen(name));
    ab_text(xml, "</key>\n");
    if (link) {
        ab_text(xml, "<dict>");
        if (optional) ab_text(xml, "<key>optional</key><true/>");
        ab_text(xml, "<key>symlink</key><string>");
        ab_escape(xml, file->data.data, file->data.size);
        ab_text(xml, "</string></dict>\n");
        return;
    }
    if (v2 || optional) ab_text(xml, "<dict>\n");
    uint8_t digest[32];
    if (v2) {
        ab_text(xml, "<key>hash2</key>");
        cs_sha256(file->data, digest);
    } else {
        if (optional) ab_text(xml, "<key>hash</key>");
        ab_sha1(file->data, digest);
    }
    ab_data(xml, digest, v2 ? 32 : 20);
    if (optional) ab_text(xml, "<key>optional</key><true/>\n");
    if (v2 || optional) ab_text(xml, "</dict>\n");
}

/* These top-level directories select a different bundle layout in
 * native readers. Flat mobile bundles bind the root Info.plist. */
static bool ab_reserved(const char *name) {
    static const char *const folders[] = {"Contents/", "Resources/", "_CodeSignature/"};
    for (size_t i = 0; i < sizeof(folders) / sizeof(*folders); ++i) {
        const char *p = folders[i];
        size_t j = 0;
        while (p[j] && as_key(name[j]) == as_key(p[j])) ++j;
        if (!p[j]) return true;
    }
    return false;
}

static AbStatus ab_resources(AbBundle *bundle, const AbWork *work, CsBytes *out) {
    AbXml xml = {0};
    ab_plist(&xml);
    size_t prefix = work->depth ? work->depth + 1 : 0;
    size_t begin = ab_lower(bundle, work->root);
    for (unsigned pass = 0; pass < 2; ++pass) {
        ab_text(&xml, pass ? "<key>files2</key>\n<dict>\n" : "<key>files</key>\n<dict>\n");
        for (size_t i = begin; i < bundle->count && !xml.error; ++i) {
            const AbFile *f = bundle->files + i;
            if (prefix) {
                if (strncmp(work->root, f->path, work->depth)) break;
                if (f->path[work->depth] != '/') continue;
            }
            if (f->path == work->executable || f->path == work->seal) continue;
            const char *name = f->path + prefix;
            if (!pass && ab_reserved(name)) { xml.error = AB_BAD_PATH; break; }
            ab_seal_entry(&xml, f, name, pass == 1);
        }
        ab_text(&xml, "</dict>\n");
    }
    ab_rules(&xml, false);
    ab_rules(&xml, true);
    return ab_finish(&xml, out);
}

static uint32_t ab_le(const uint8_t *p) {
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint32_t ab_be(const uint8_t *p) {
    return p[3] | (uint32_t)p[2] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[0] << 24;
}

/* Locate the freshly generated ad hoc directory. Its hash array grows
 * backwards from hashOffset. Slot 3 covers the external CodeResources. */
static bool ab_bind_resources(uint8_t *image, size_t size, const char *identifier,
                              CsBytes resources) {
    if (size < 32 || ab_le(image + 20) > size - 32) return false;
    size_t end = 32 + (size_t)ab_le(image + 20);
    for (size_t pos = 32; end - pos >= 8;) {
        uint8_t *cmd = image + pos;
        size_t n = ab_le(cmd + 4);
        if (n < 8 || n > end - pos) return false;
        if (ab_le(cmd) != 0x1d) { pos += n; continue; }
        if (n != 16) return false;
        size_t start = ab_le(cmd + 8);
        if (start < end || start > size || size - start < 20 ||
            ab_le(cmd + 12) != size - start) return false;
        uint8_t *blob = image + start;
        size_t length = ab_be(blob + 4), off = ab_be(blob + 16);
        if (ab_be(blob) != 0xfade0cc0u || length > size - start || off < 20 ||
            off > length || length - off < 88 || ab_be(blob + 12) != 0) return false;
        uint8_t *cd = blob + off;
        size_t hashes = ab_be(cd + 16), id = ab_be(cd + 20), slots = ab_be(cd + 24);
        size_t bytes = ab_be(cd + 4), len = strlen(identifier);
        if (ab_be(cd) != 0xfade0c02u || bytes > length - off || hashes > bytes ||
            ab_be(cd + 12) != 2 || cd[36] != 32 || cd[37] != 2 || id < 88 ||
            id > hashes || len >= hashes - id || (slots != 2 && slots != 7) ||
            hashes - id - len - 1 != (slots == 2 ? 3 : 7) * 32 ||
            memcmp(cd + id, identifier, len)) return false;
        cd[id + len] = 0;
        if (slots == 2) cd[27] = 3;
        cs_sha256(resources, cd + hashes - 3 * 32);
        return true;
    }
    return false;
}

static AbStatus ab_sign(AbBundle *bundle, const AbWork *work, uint32_t page,
                        const CsSigner *signer) {
    const AbTarget *t = work->target;
    CsBytes resources = {0};
    if (work->seal) {
        AbFile *seal = bundle->files + ab_lower(bundle, work->seal);
        AbStatus status = ab_resources(bundle, work, &seal->data);
        if (status != AB_OK) return status;
        resources = seal->data;
    }
    CsOptions cs = {.identifier = t->identifier, .page_size = page,
                    .info_plist = work->plist, .entitlements_xml = t->entitlements_xml,
                    .signer = signer};
    char *reserved = NULL;
    if (signer) {
        /* Bind external CodeResources before computing the CMS signature so
         * the signed CodeDirectory requires no post-hoc modification. */
        cs.resources = resources;
    } else if (work->seal && !t->entitlements_xml.size) {
        /* Without entitlements the standalone signer allocates two special
         * slots. Reserve one more digest immediately after the identifier,
         * so binding resources changes no file offsets or hashed code pages. */
        size_t n = strlen(t->identifier);
        if (n > UINT32_MAX - 33) return AB_OVERFLOW;
        reserved = malloc(n + 33);
        if (!reserved) return AB_NO_MEMORY;
        memcpy(reserved, t->identifier, n);
        memset(reserved + n, '-', 32);
        reserved[n + 32] = 0;
        cs.identifier = reserved;
    }
    uint8_t *signed_image = NULL;
    size_t size = 0;
    CsStatus result = cs_sign_macho(t->binary, &cs, &signed_image, &size);
    free(reserved);
    if (result == CS_NO_MEMORY) return AB_NO_MEMORY;
    if (result == CS_OVERFLOW) return AB_OVERFLOW;
    if (result != CS_OK) return AB_SIGN_ERROR;
    if (!signer && work->seal && !ab_bind_resources(signed_image, size, t->identifier, resources)) {
        free(signed_image);
        return AB_SIGN_ERROR;
    }
    AbFile *exe = bundle->files + ab_lower(bundle, work->executable);
    exe->data = (CsBytes){signed_image, size};
    return AB_OK;
}

static AbStatus ab_insert(AbBundle *bundle, const char *root, const char *name,
                          CsBytes data, uint32_t mode, AbFile **added) {
    if (!name || !*name) return AB_BAD_PATH;
    if (data.size && !data.data) return AB_INVALID;
    if (data.size >= UINT32_MAX) return AB_OVERFLOW;
    size_t base = strlen(root), len = strlen(name);
    if (base > UINT16_MAX || len > UINT16_MAX - base) return AB_OVERFLOW;
    char *path = malloc(base + len + 2);
    if (!path) return AB_NO_MEMORY;
    if (base) {
        memcpy(path, root, base);
        path[base++] = '/';
    }
    memcpy(path + base, name, len + 1);
    uint8_t *owned = NULL;
    if (data.size) {
        owned = malloc(data.size);
        if (!owned) { free(path); return AB_NO_MEMORY; }
        memcpy(owned, data.data, data.size);
    }
    AbFile *file = &bundle->files[bundle->count++];
    *file = (AbFile){path, {owned, data.size}, mode ? mode : 0644};
    if (added) *added = file;
    return AB_OK;
}

static bool ab_suffix(const char *path, const char *suffix) {
    size_t n = strlen(path), k = strlen(suffix);
    return n > k && !strcmp(path + n - k, suffix);
}

static AbStatus ab_prepare_target(const AbOptions *opt, AbBundle *bundle,
                                  const AbTarget *t, AbWork *work) {
    if ((unsigned)t->kind > AB_DYLIB || (t == opt->targets) != (t->kind == AB_APP) ||
        !t->identifier || !*t->identifier || !t->binary.data || !t->binary.size ||
        (t->entitlements_xml.size && !t->entitlements_xml.data)) return AB_INVALID;
    const char *root = t->path ? t->path : "";
    if ((t->kind == AB_APP && *root) ||
        (t->kind == AB_EXTENSION && !ab_suffix(root, ".appex")) ||
        (t->kind == AB_FRAMEWORK && !ab_suffix(root, ".framework")) ||
        (t->kind == AB_DYLIB && !ab_suffix(root, ".dylib"))) return AB_BAD_PATH;
    bool dylib = t->kind == AB_DYLIB;
    if (!dylib && (!t->executable || !*t->executable || strchr(t->executable, '/')))
        return AB_BAD_PATH;
    if (t->binary.size > UINT32_MAX) return AB_OVERFLOW;
    uint32_t type = dylib || t->kind == AB_FRAMEWORK ? 6 : 2;
    if (t->binary.size < 32 || ab_le(t->binary.data + 12) != type) return AB_SIGN_ERROR;
    *work = (AbWork){.target = t, .root = root, .depth = strlen(root)};
    AbFile *file;
    AbStatus status = ab_insert(bundle, dylib ? "" : root, dylib ? root : t->executable,
                                (CsBytes){0}, 0755, &file);
    if (status != AB_OK) return status;
    work->executable = file->path;
    if (dylib) return t->info_plist.size ? AB_INVALID : AB_OK;
    status = ab_insert(bundle, root, "Info.plist", t->info_plist, 0644, &file);
    if (status != AB_OK) return status;
    if (!t->info_plist.size) {
        status = ab_info(opt, t, &file->data);
        if (status != AB_OK) return status;
    }
    work->plist = file->data;
    status = ab_insert(bundle, root, "_CodeSignature/CodeResources", (CsBytes){0}, 0644, &file);
    if (status == AB_OK) work->seal = file->path;
    return status;
}

AbStatus ab_build(const AbOptions *opt, AbBundle *out) {
    if (out) *out = (AbBundle){0};
    if (!out || !opt || !opt->name || !opt->targets || !opt->target_count ||
        (opt->resource_count && !opt->resources) ||
        (opt->page_size && opt->page_size != 4096 && opt->page_size != 16384))
        return AB_INVALID;
    size_t max = PTRDIFF_MAX / sizeof(AbFile);
    if (opt->resource_count >= max || opt->target_count > (max - opt->resource_count - 1) / 3 ||
        opt->target_count > PTRDIFF_MAX / sizeof(AbWork)) return AB_OVERFLOW;
    size_t capacity = opt->resource_count + 3 * opt->target_count + 1;
    AbBundle bundle = {.name = strdup(opt->name), .files = calloc(capacity, sizeof(AbFile))};
    AbWork *work = calloc(opt->target_count, sizeof(*work));
    AbStatus status = AB_NO_MEMORY;
    if (!bundle.name || !bundle.files || !work) goto done;
    status = ab_insert(&bundle, "", "PkgInfo", (CsBytes){(const uint8_t *)"APPL????", 8},
                       0644, NULL);
    for (size_t i = 0; i < opt->resource_count && status == AB_OK; ++i) {
        const AbFile *r = &opt->resources[i];
        status = ab_insert(&bundle, "", r->path, r->data, r->mode, NULL);
    }
    for (size_t i = 0; i < opt->target_count && status == AB_OK; ++i)
        status = ab_prepare_target(opt, &bundle, &opt->targets[i], &work[i]);
    if (status == AB_OK) status = ab_validate(&bundle);
    if (status != AB_OK) goto done;
    qsort(bundle.files, bundle.count, sizeof(*bundle.files), ab_file_order);
    qsort(work, opt->target_count, sizeof(*work), ab_target_order);
    for (size_t i = 0; i < opt->target_count && status == AB_OK; ++i)
        status = ab_sign(&bundle, &work[i], opt->page_size, opt->signer);
done:
    free(work);
    if (status == AB_OK) *out = bundle;
    else ab_free(&bundle);
    return status;
}
