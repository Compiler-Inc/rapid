#include "macho_archive.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* UNIVERSAL */

enum {
    mf_header_size = 8, mf_stride32 = 20, mf_stride64 = 32,
    mf_max_align = 15, mf_x86_64h = 8, mf_inline_ranges = 8
};

static uint32_t mf_get32(const uint8_t *p, bool little) {
    if (little)
        return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
               (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
           (uint32_t)p[2] << 8 | (uint32_t)p[3];
}

static uint64_t mf_get64(const uint8_t *p, bool little) {
    uint64_t a = mf_get32(p, little), b = mf_get32(p + 4, little);
    return little ? (b << 32) | a : (a << 32) | b;
}

static void mf_put32(uint8_t *p, uint32_t value) {
    p[0] = (uint8_t)(value >> 24);
    p[1] = (uint8_t)(value >> 16);
    p[2] = (uint8_t)(value >> 8);
    p[3] = (uint8_t)value;
}

static void mf_put64(uint8_t *p, uint64_t value) {
    mf_put32(p, (uint32_t)(value >> 32));
    mf_put32(p + 4, (uint32_t)value);
}

MaStatus ma_arch_from_name(const char *name, MaArch *out) {
    if (!out) return MA_INVALID_ARGUMENT;
    *out = (MaArch){0};
    if (!name || !*name) return MA_INVALID_ARGUMENT;
    if (!strcmp(name, "arm64")) *out = (MaArch){MA_CPU_ARM64, MA_ARM64_ALL};
    else if (!strcmp(name, "arm64e")) *out = (MaArch){MA_CPU_ARM64, MA_ARM64E};
    else if (!strcmp(name, "x86_64")) *out = (MaArch){MA_CPU_X86_64, MA_X86_64_ALL};
    else if (!strcmp(name, "x86_64h")) *out = (MaArch){MA_CPU_X86_64, mf_x86_64h};
    else return MA_UNSUPPORTED;
    return MA_OK;
}

static uint64_t mf_key(MaArch arch) {
    return (uint64_t)arch.cpu_type << 32 | (arch.cpu_subtype & UINT32_C(0x00ffffff));
}

typedef struct mf_range {
    uint64_t key, begin, end;
} mf_range;

static int mf_by_key(const void *left, const void *right) {
    const mf_range *a = left, *b = right;
    return (a->key > b->key) - (a->key < b->key);
}

static int mf_by_begin(const void *left, const void *right) {
    const mf_range *a = left, *b = right;
    return (a->begin > b->begin) - (a->begin < b->begin);
}

/* Sorting only scratch records preserves the order of the input table.
 * On success the builder can consume these ranges in file offset order. */
static MaStatus mf_check(mf_range *ranges, size_t count) {
    if (count == 1) return MA_OK;
    qsort(ranges, count, sizeof(*ranges), mf_by_key);
    for (size_t i = 1; i < count; ++i)
        if (ranges[i - 1].key == ranges[i].key) return MA_DUPLICATE;
    qsort(ranges, count, sizeof(*ranges), mf_by_begin);
    for (size_t i = 1; i < count; ++i)
        if (ranges[i - 1].end > ranges[i].begin) return MA_BAD_FAT;
    return MA_OK;
}

typedef struct mf_table {
    MaBytes file;
    size_t count, stride;
    bool little;
} mf_table;

static MaStatus mf_entry(const mf_table *table, size_t index, MaSlice *out) {
    bool le = table->little, wide = table->stride == mf_stride64;
    const uint8_t *p = table->file.data + mf_header_size + index * table->stride;
    MaArch arch = {mf_get32(p, le), mf_get32(p + 4, le)};
    uint64_t offset = wide ? mf_get64(p + 8, le) : mf_get32(p + 8, le);
    uint64_t size = wide ? mf_get64(p + 16, le) : mf_get32(p + 12, le);
    uint32_t align = mf_get32(p + (wide ? 24 : 16), le);
    if (!arch.cpu_type || !size || (wide && mf_get32(p + 28, le)) ||
        align > mf_max_align || (offset & ((UINT64_C(1) << align) - 1)) ||
        offset < mf_header_size + table->count * table->stride ||
        offset > table->file.size || size > table->file.size - offset)
        return MA_BAD_FAT;
    *out = (MaSlice){arch, {table->file.data + (size_t)offset, (size_t)size}, align, offset};
    return MA_OK;
}

static MaStatus mf_open(MaBytes file, mf_table *table) {
    if (!file.data) return MA_INVALID_ARGUMENT;
    if (file.size < mf_header_size) return MA_BAD_FAT;
    if (file.size > PTRDIFF_MAX) return MA_OVERFLOW;
    uint32_t magic = mf_get32(file.data, false);
    bool le = magic == UINT32_C(0xbebafeca) || magic == UINT32_C(0xbfbafeca);
    if (le) magic = mf_get32(file.data, true);
    if (magic != UINT32_C(0xcafebabe) && magic != UINT32_C(0xcafebabf)) return MA_BAD_FAT;
    size_t count = mf_get32(file.data + 4, le);
    size_t stride = magic == UINT32_C(0xcafebabe) ? mf_stride32 : mf_stride64;
    if (!count || count > (file.size - mf_header_size) / (stride + 1)) return MA_BAD_FAT;
    if (count > SIZE_MAX / sizeof(mf_range)) return MA_OVERFLOW;
    *table = (mf_table){file, count, stride, le};
    mf_range local[mf_inline_ranges];
    mf_range *ranges = count <= mf_inline_ranges ? local : malloc(count * sizeof(*ranges));
    if (!ranges) return MA_NO_MEMORY;
    MaStatus status = MA_OK;
    for (size_t i = 0; i < count; ++i) {
        MaSlice slice;
        status = mf_entry(table, i, &slice);
        if (status != MA_OK) break;
        ranges[i] = (mf_range){mf_key(slice.arch), slice.offset, slice.offset + slice.bytes.size};
    }
    if (status == MA_OK) status = mf_check(ranges, count);
    if (ranges != local) free(ranges);
    return status;
}

MaStatus ma_fat_count(MaBytes file, size_t *count, bool *is64) {
    if (is64) *is64 = false;
    if (!count) return MA_INVALID_ARGUMENT;
    *count = 0;
    mf_table table;
    MaStatus status = mf_open(file, &table);
    if (status != MA_OK) return status;
    *count = table.count;
    if (is64) *is64 = table.stride == mf_stride64;
    return MA_OK;
}

MaStatus ma_fat_slice(MaBytes file, size_t index, MaSlice *out) {
    if (!out) return MA_INVALID_ARGUMENT;
    *out = (MaSlice){0};
    mf_table table;
    MaStatus status = mf_open(file, &table);
    if (status != MA_OK) return status;
    if (index >= table.count) return MA_NO_MATCH;
    return mf_entry(&table, index, out);
}

static uint64_t mf_generic(MaArch arch) {
    uint64_t key = mf_key(arch);
    if (key == mf_key((MaArch){MA_CPU_ARM64, MA_ARM64E}))
        return mf_key((MaArch){MA_CPU_ARM64, MA_ARM64_ALL});
    if (key == mf_key((MaArch){MA_CPU_X86_64, mf_x86_64h}))
        return mf_key((MaArch){MA_CPU_X86_64, MA_X86_64_ALL});
    return 0;
}

MaStatus ma_fat_select(MaBytes file, MaArch arch, bool fallback, MaSlice *out) {
    if (!out) return MA_INVALID_ARGUMENT;
    *out = (MaSlice){0};
    if (!arch.cpu_type) return MA_INVALID_ARGUMENT;
    mf_table table;
    MaStatus status = mf_open(file, &table);
    if (status != MA_OK) return status;
    uint64_t exact = mf_key(arch), generic = fallback ? mf_generic(arch) : 0;
    for (size_t i = 0; i < table.count; ++i) {
        const uint8_t *p = file.data + mf_header_size + i * table.stride;
        uint64_t key = mf_key((MaArch){mf_get32(p, table.little), mf_get32(p + 4, table.little)});
        if (key == exact) return mf_entry(&table, i, out);
        if (key == generic) {
            status = mf_entry(&table, i, out);
            if (status != MA_OK) return status;
        }
    }
    return out->bytes.data ? MA_OK : MA_NO_MATCH;
}

static uint32_t mf_alignment(const MaSlice *slice) {
    if (slice->align_log2) return slice->align_log2;
    return slice->arch.cpu_type == MA_CPU_ARM64 ? 14 : 12;
}

static MaStatus mf_layout(const MaSlice *slices, size_t count, size_t stride,
                          mf_range *ranges, size_t *size) {
    size_t cursor = mf_header_size + stride * count;
    for (size_t i = 0; i < count; ++i) {
        const MaSlice *s = &slices[i];
        uint32_t align = mf_alignment(s);
        if (!s->arch.cpu_type || !s->bytes.data || !s->bytes.size || align > mf_max_align)
            return MA_INVALID_ARGUMENT;
        size_t mask = ((size_t)1 << align) - 1;
        if (cursor > SIZE_MAX - mask) return MA_OVERFLOW;
        size_t offset = (cursor + mask) & ~mask;
        if (s->bytes.size > SIZE_MAX - offset) return MA_OVERFLOW;
        cursor = offset + s->bytes.size;
        if (cursor > PTRDIFF_MAX || (stride == mf_stride32 &&
            (offset > UINT32_MAX || s->bytes.size > UINT32_MAX)))
            return MA_OVERFLOW;
        ranges[i] = (mf_range){mf_key(s->arch), offset, cursor};
    }
    *size = cursor;
    return mf_check(ranges, count);
}

MaStatus ma_fat_build(const MaSlice *slices, size_t count, bool use64,
                      uint8_t **out, size_t *size) {
    if (out) *out = NULL;
    if (size) *size = 0;
    if (!out || !size || !slices || !count) return MA_INVALID_ARGUMENT;
    size_t stride = use64 ? mf_stride64 : mf_stride32;
    if (count > UINT32_MAX || count > (PTRDIFF_MAX - mf_header_size) / (stride + 1) ||
        (!use64 && count > (UINT32_MAX - mf_header_size) / (stride + 1)) ||
        count > SIZE_MAX / sizeof(mf_range)) return MA_OVERFLOW;
    mf_range local[mf_inline_ranges];
    mf_range *ranges = count <= mf_inline_ranges ? local : malloc(count * sizeof(*ranges));
    if (!ranges) return MA_NO_MEMORY;
    size_t total;
    MaStatus status = mf_layout(slices, count, stride, ranges, &total);
    uint8_t *buffer = NULL;
    if (status == MA_OK) {
        buffer = calloc(1, total);
        if (!buffer) status = MA_NO_MEMORY;
    }
    if (status == MA_OK) {
        mf_put32(buffer, use64 ? UINT32_C(0xcafebabf) : UINT32_C(0xcafebabe));
        mf_put32(buffer + 4, (uint32_t)count);
        for (size_t i = 0; i < count; ++i) {
            const MaSlice *s = &slices[i];
            uint8_t *p = buffer + mf_header_size + i * stride;
            mf_put32(p, s->arch.cpu_type);
            mf_put32(p + 4, s->arch.cpu_subtype);
            if (use64) {
                mf_put64(p + 8, ranges[i].begin);
                mf_put64(p + 16, s->bytes.size);
            } else {
                mf_put32(p + 8, (uint32_t)ranges[i].begin);
                mf_put32(p + 12, (uint32_t)s->bytes.size);
            }
            mf_put32(p + (use64 ? 24 : 16), mf_alignment(s));
            memcpy(buffer + (size_t)ranges[i].begin, s->bytes.data, s->bytes.size);
        }
        *out = buffer;
        *size = total;
    }
    if (ranges != local) free(ranges);
    return status;
}

/* PROPERTY LIST */

/* Decode both formats into the same small value tree. Binary references may
 * share values, so the allocation list owns nodes independently of edges. */
enum { MX_PENDING, MX_STRING, MX_ARRAY, MX_DICT, MX_OTHER, MX_DEPTH = 64 };
typedef struct mx_value {
    struct mx_value *next, **items;  /* alternating keys and values for dictionaries */
    size_t n;
    char *text;
    unsigned kind;
} mx_value;

typedef struct mx_doc {
    mx_value *nodes, **refs;
    MaStatus error;
    char *xml;
    const uint8_t *base, *table;
    uint8_t *used;
    size_t count, os, rs;
} mx_doc;

static mx_value *mx_new(mx_doc *d) {
    mx_value *v = calloc(1, sizeof(*v));
    if (!v) { d->error = MA_NO_MEMORY; return NULL; }
    v->next = d->nodes;
    d->nodes = v;
    return v;
}

static bool mx_scalar(uint32_t c) {
    return c == 9 || c == 10 || c == 13 || (c >= 32 && c <= 0xd7ff) ||
           (c >= 0xe000 && c <= 0xfffd) || (c >= 0x10000 && c <= 0x10ffff);
}

static bool mx_utf8(const uint8_t *s, size_t n) {
    for (size_t i = 0; i < n;) {
        uint32_t c = s[i++];
        if (c >= 128) {
            if (c < 0xc2 || c > 0xf4) return false;
            unsigned k = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
            if (k > n - i) return false;
            c &= 0x7f >> (k + 1);
            for (unsigned j = 0; j < k; j++) {
                if ((s[i] & 0xc0) != 0x80) return false;
                c = (c << 6) | (s[i++] & 63);
            }
            if ((k == 2 && c < 0x800) || (k == 3 && c < 0x10000)) return false;
        }
        if (!mx_scalar(c)) return false;
    }
    return true;
}

static char *mx_emit(char *s, uint32_t c) {
    if (c < 128) { *s++ = (char)c; return s; }
    unsigned n = c < 0x800 ? 1 : c < 0x10000 ? 2 : 3;
    *s++ = (char)((n == 1 ? 0xc0 : n == 2 ? 0xe0 : 0xf0) | (c >> (6 * n)));
    while (n) *s++ = (char)(0x80 | ((c >> (6 * --n)) & 63));
    return s;
}

static bool mx_entity(char **cursor, char **dst) {
    char *p = *cursor + 1;
    uint32_t c = 0;
    if (*p == '#') {
        p++;
        unsigned base = *p == 'x' ? 16 : 10;
        if (base == 16) p++;
        while (*p != ';') {
            unsigned k;
            if (*p >= '0' && *p <= '9') k = (unsigned)(*p - '0');
            else if (*p >= 'a' && *p <= 'f') k = (unsigned)(*p - 'a' + 10);
            else if (*p >= 'A' && *p <= 'F') k = (unsigned)(*p - 'A' + 10);
            else return false;
            if (k >= base || c > (0x10ffffu - k) / base) return false;
            c = c * base + k;
            p++;
        }
        if (!mx_scalar(c)) return false;
        p++;
    } else {
        static const char *const names[] = {"amp;", "lt;", "gt;", "quot;", "apos;"};
        for (unsigned i = 0; i < 5; i++) {
            size_t n = strlen(names[i]);
            if (!strncmp(p, names[i], n)) { c = (uint32_t)"&<>\"'"[i]; p += n; break; }
        }
        if (!c) return false;
    }
    *dst = mx_emit(*dst, c);
    *cursor = p;
    return true;
}

static bool mx_comment(char **cursor) {
    char *end = strstr(*cursor + 4, "--");
    if (!end || end[2] != '>') return false;
    *cursor = end + 3;
    return true;
}

static char *mx_space(char *p) { return p + strspn(p, " \t\r\n"); }

static bool mx_skip(char **cursor) {
    for (;;) {
        *cursor = mx_space(*cursor);
        if (strncmp(*cursor, "<!--", 4)) return true;
        if (!mx_comment(cursor)) return false;
    }
}

static bool mx_close(char **cursor, const char *tag) {
    char *p = *cursor;
    size_t n = strlen(tag);
    if (strncmp(p, "</", 2) || strncmp(p + 2, tag, n)) return false;
    p = mx_space(p + 2 + n);
    if (*p != '>') return false;
    *cursor = p + 1;
    return true;
}

/* Entity and CDATA expansion only shortens the writable input copy. */
static bool mx_text(char **cursor, const char *tag) {
    char *p = *cursor, *dst = p;
    while (*p) {
        if (*p == '&') {
            if (!mx_entity(&p, &dst)) return false;
        } else if (*p != '<') {
            if (!strncmp(p, "]]>", 3)) return false;
            if (*p == '\r') {
                p++;
                if (*p == '\n') p++;
                *dst++ = '\n';
            } else *dst++ = *p++;
        } else if (!strncmp(p, "<!--", 4)) {
            if (!mx_comment(&p)) return false;
        } else if (!strncmp(p, "<![CDATA[", 9)) {
            char *end = strstr(p + 9, "]]>");
            if (!end) return false;
            size_t count = (size_t)(end - (p + 9));
            memmove(dst, p + 9, count);
            dst += count;
            p = end + 3;
        } else {
            if (!mx_close(&p, tag)) return false;
            *dst = 0;
            *cursor = p;
            return true;
        }
    }
    return false;
}

static mx_value *mx_xml_value(mx_doc *d, char **cursor, bool key, unsigned depth) {
    char *p = *cursor, tag[9];
    if (depth >= MX_DEPTH || *p++ != '<') return NULL;
    size_t len = strspn(p, "abcdefghijklmnopqrstuvwxyz");
    if (!len || len >= sizeof(tag)) return NULL;
    memcpy(tag, p, len);
    tag[len] = 0;
    if (key != (strcmp(tag, "key") == 0)) return NULL;
    p = mx_space(p + len);
    bool empty = *p == '/';
    if (empty) ++p;
    if (*p++ != '>') return NULL;

    mx_value *v = mx_new(d);
    if (!v) return NULL;
    if (!strcmp(tag, "dict") || !strcmp(tag, "array")) {
        v->kind = tag[0] == 'd' ? MX_DICT : MX_ARRAY;
        size_t cap = 0;
        while (!empty) {
            if (!mx_skip(&p)) return NULL;
            if (mx_close(&p, tag)) break;
            bool want_key = v->kind == MX_DICT && !(v->n & 1);
            mx_value *child = mx_xml_value(d, &p, want_key, depth + 1);
            if (!child) return NULL;
            if (v->n == cap) {
                if (cap > SIZE_MAX / 2 / sizeof(*v->items)) return NULL;
                cap = cap ? 2 * cap : 4;
                mx_value **items = realloc(v->items, cap * sizeof(*items));
                if (!items) { d->error = MA_NO_MEMORY; return NULL; }
                v->items = items;
            }
            v->items[v->n++] = child;
        }
        if (v->kind == MX_DICT && (v->n & 1)) return NULL;
    } else {
        if (key || !strcmp(tag, "string")) v->kind = MX_STRING;
        else if (!strcmp(tag, "true") || !strcmp(tag, "false") || !strcmp(tag, "date") ||
                 !strcmp(tag, "integer") || !strcmp(tag, "real") || !strcmp(tag, "data"))
            v->kind = MX_OTHER;
        else return NULL;
        v->text = empty ? p - 1 : p;
        if (empty) *v->text = 0;
        else if (!mx_text(&p, tag)) return NULL;
        if ((!strcmp(tag, "true") || !strcmp(tag, "false")) && *mx_space(v->text)) return NULL;
    }
    *cursor = p;
    return v;
}

static mx_value *mx_xml(mx_doc *d, MaBytes input) {
    if (input.size == SIZE_MAX || !mx_utf8(input.data, input.size)) return NULL;
    d->xml = malloc(input.size + 1);
    if (!d->xml) { d->error = MA_NO_MEMORY; return NULL; }
    memcpy(d->xml, input.data, input.size);
    d->xml[input.size] = 0;
    char *p = d->xml;
    if (!strncmp(p, "\xef\xbb\xbf", 3)) p += 3;
    p = mx_space(p);
    if (!strncmp(p, "<?xml", 5) && mx_space(p + 5) != p + 5) {
        p = strstr(p + 5, "?>");
        if (!p) return NULL;
        p += 2;
    }
    if (!mx_skip(&p)) return NULL;
    if (!strncmp(p, "<!DOCTYPE", 9)) {
        if (mx_space(p + 9) == p + 9) return NULL;
        p = mx_space(p + 9);
        if (strncmp(p, "plist", 5)) return NULL;
        p += 5;
        /* External identifiers are inert. Internal declarations are rejected. */
        while (*p && *p != '>') {
            if (*p == '[' || *p == '<') return NULL;
            if (*p == '\'' || *p == '"') {
                p = strchr(p + 1, *p);
                if (!p) return NULL;
            }
            p++;
        }
        if (*p++ != '>' || !mx_skip(&p)) return NULL;
    }
    bool wrapped = !strncmp(p, "<plist", 6);
    if (wrapped) {
        if (p[6] != '>' && mx_space(p + 6) == p + 6) return NULL;
        p = mx_space(p + 6);
        if (!strncmp(p, "version", 7)) {
            p = mx_space(p + 7);
            if (*p++ != '=') return NULL;
            p = mx_space(p);
            char quote = *p++;
            if ((quote != '\'' && quote != '"') || strncmp(p, "1.0", 3) || p[3] != quote)
                return NULL;
            p = mx_space(p + 4);
        }
        if (*p++ != '>' || !mx_skip(&p)) return NULL;
    }
    mx_value *root = mx_xml_value(d, &p, false, 0);
    if (!root || !mx_skip(&p)) return NULL;
    if (wrapped && (!mx_close(&p, "plist") || !mx_skip(&p))) return NULL;
    return *p ? NULL : root;
}

static uint64_t mx_be(const uint8_t *p, size_t n) {
    uint64_t v = 0;
    while (n--) v = (v << 8) | *p++;
    return v;
}

static bool mx_string(mx_doc *d, mx_value *v, const uint8_t *p, size_t n, unsigned kind) {
    if (n > (SIZE_MAX - 1) / 3) return false;
    v->text = malloc((kind == 6 ? 3 * n : n) + 1);
    if (!v->text) { d->error = MA_NO_MEMORY; return false; }
    char *dst = v->text;
    if (kind == 6) {
        for (size_t i = 0; i < n; i++) {
            uint32_t c = (uint32_t)mx_be(p + 2 * i, 2);
            if (c >= 0xd800 && c <= 0xdbff) {
                if (++i == n) return false;
                uint32_t lo = (uint32_t)mx_be(p + 2 * i, 2);
                if (lo < 0xdc00 || lo > 0xdfff) return false;
                c = 0x10000 + ((c - 0xd800) << 10) + (lo - 0xdc00);
            }
            if (!mx_scalar(c)) return false;
            dst = mx_emit(dst, c);
        }
    } else {
        if (kind == 5)
            for (size_t i = 0; i < n; i++) if (p[i] >= 128) return false;
        if (!mx_utf8(p, n)) return false;
        memcpy(dst, p, n);
        dst += n;
    }
    *dst = 0;
    return true;
}

static mx_value *mx_object(mx_doc *d, uint64_t id, unsigned depth) {
    if (depth >= MX_DEPTH || id >= d->count) return NULL;
    mx_value *v = d->refs[id];
    if (v) return v->kind == MX_PENDING ? NULL : v;
    uint64_t offset = mx_be(d->table + id * d->os, d->os);
    if (offset < 8 || offset >= (uint64_t)(d->table - d->base)) return NULL;
    const uint8_t *start = d->base + offset, *p = start + 1;
    unsigned type = *start >> 4, info = *start & 15;
    size_t n = info, width = 1;
    unsigned kind = MX_OTHER;
    if (type == 0) {
        if (info != 0 && info != 8 && info != 9) return NULL;
        n = 0;
    } else if (type <= 3) {
        if ((type == 1 && info > 4) || (type == 2 && info != 2 && info != 3) ||
            (type == 3 && info != 3)) return NULL;
        n = (size_t)1 << info;
    } else if (type == 8) {
        n++;
    } else {
        if (type == 5 || type == 6 || type == 7) {
            kind = MX_STRING;
            width = type == 6 ? 2 : 1;
        } else if (type == 10 || type == 13) {
            kind = type == 10 ? MX_ARRAY : MX_DICT;
            width = d->rs * (type == 10 ? 1 : 2);
        } else if (type != 4) return NULL;
        if (info == 15) {
            if (p == d->table || *p < 0x10 || *p > 0x13) return NULL;
            size_t bytes = (size_t)1 << (*p++ & 15);
            if (bytes > (size_t)(d->table - p)) return NULL;
            uint64_t count = mx_be(p, bytes);
            if (count > (uint64_t)(d->table - p)) return NULL;
            n = (size_t)count;
            p += bytes;
        }
    }
    if (n > (size_t)(d->table - p) / width) return NULL;
    size_t span = (size_t)(p - start) + n * width;
    if (memchr(d->used + offset, 1, span)) return NULL;
    memset(d->used + offset, 1, span);
    v = d->refs[id] = mx_new(d);
    if (!v) return NULL;
    if (kind == MX_STRING && !mx_string(d, v, p, n, type)) return NULL;
    if ((kind == MX_ARRAY || kind == MX_DICT) && n) {
        v->n = kind == MX_ARRAY ? n : 2 * n;
        if (v->n > SIZE_MAX / sizeof(*v->items)) return NULL;
        v->items = malloc(v->n * sizeof(*v->items));
        if (!v->items) { d->error = MA_NO_MEMORY; return NULL; }
        for (size_t i = 0; i < v->n; i++) {
            /* Binary dictionaries put all key references before all values. */
            size_t j = kind == MX_ARRAY ? i : i / 2 + (i & 1) * n;
            mx_value *child = mx_object(d, mx_be(p + j * d->rs, d->rs), depth + 1);
            if (!child || (kind == MX_DICT && !(i & 1) && child->kind != MX_STRING))
                return NULL;
            v->items[i] = child;
        }
    }
    v->kind = kind;
    return v;
}

static mx_value *mx_binary(mx_doc *d, MaBytes input) {
    if (input.size < 42) return NULL;
    const uint8_t *t = input.data + input.size - 32;
    d->os = t[6];
    d->rs = t[7];
    uint64_t count = mx_be(t + 8, 8), root = mx_be(t + 16, 8), table = mx_be(t + 24, 8);
    if (!d->os || d->os > 8 || !d->rs || d->rs > 8 ||
        root >= count || table <= 8 || table >= input.size - 32 ||
        count > table - 8 || count > SIZE_MAX / sizeof(*d->refs) ||
        count * d->os != input.size - 32 - table) return NULL;
    d->base = input.data;
    d->table = d->base + table;
    d->count = (size_t)count;
    d->refs = calloc(d->count, sizeof(*d->refs));
    d->used = calloc((size_t)table, 1);
    if (!d->refs || !d->used) { d->error = MA_NO_MEMORY; return NULL; }
    mx_value *v = mx_object(d, root, 0);
    if (!v) return NULL;
    for (size_t i = 0; i < d->count; i++)
        if (!d->refs[i] && !mx_object(d, i, 0)) return NULL;
    return v;
}

static bool mx_fields(const mx_value *dict, const char *const *names, const mx_value **fields,
                      size_t count) {
    if (dict->kind != MX_DICT) return false;
    for (size_t i = 0; i < dict->n; i += 2) {
        for (size_t j = 0; j < count; j++) {
            if (strcmp(dict->items[i]->text, names[j])) continue;
            if (fields[j]) return false;
            fields[j] = dict->items[i + 1];
            break;
        }
    }
    return true;
}

static bool mx_path(const char *s, bool single) {
    const char *part = s;
    for (; ; s++) {
        if (*s == '/' || !*s) {
            if (s == part || (s - part == 1 && *part == '.') ||
                (s - part == 2 && part[0] == '.' && part[1] == '.')) return false;
            if (!*s) return true;
            if (single) return false;
            part = s + 1;
        } else if (*s == '\\' || *s == ':' || (unsigned char)*s < 32) return false;
    }
}

void ma_library_free(MaLibrary *library) {
    if (!library) return;
    free(library->identifier);
    free(library->library_path);
    free(library->headers_path);
    free(library->binary_path);
    *library = (MaLibrary){0};
}

static MaStatus mx_select(const mx_value *root, const char *platform, const char *variant,
                          const char *arch, MaLibrary *out) {
    const char *key = "AvailableLibraries";
    const mx_value *libs = NULL;
    if (!mx_fields(root, &key, &libs, 1) || !libs || libs->kind != MX_ARRAY)
        return MA_BAD_PLIST;
    enum { MX_ID, MX_PATH, MX_HEADERS, MX_BINARY, MX_PLATFORM, MX_VARIANT, MX_ARCHS };
    static const char *const names[] = {
        "LibraryIdentifier", "LibraryPath", "HeadersPath", "BinaryPath",
        "SupportedPlatform", "SupportedPlatformVariant", "SupportedArchitectures"
    };
    const mx_value *selected[4] = {0};
    for (size_t i = 0; i < libs->n; i++) {
        const mx_value *f[MX_ARCHS + 1] = {0};
        if (!mx_fields(libs->items[i], names, f, MX_ARCHS + 1) ||
            !f[MX_ID] || !f[MX_PATH] || !f[MX_PLATFORM] || !f[MX_ARCHS] ||
            f[MX_ARCHS]->kind != MX_ARRAY) return MA_BAD_PLIST;
        for (unsigned j = 0; j < MX_ARCHS; j++) {
            if (!f[j]) continue;
            if (f[j]->kind != MX_STRING || !*f[j]->text ||
                (j <= MX_BINARY && !mx_path(f[j]->text, j == MX_ID))) return MA_BAD_PLIST;
        }
        bool found = false;
        for (size_t j = 0; j < f[MX_ARCHS]->n; j++) {
            const mx_value *a = f[MX_ARCHS]->items[j];
            if (a->kind != MX_STRING || !*a->text) return MA_BAD_PLIST;
            if (!strcmp(a->text, arch)) found = true;
        }
        const char *flavor = f[MX_VARIANT] ? f[MX_VARIANT]->text : "";
        if (!found || strcmp(f[MX_PLATFORM]->text, platform) || strcmp(flavor, variant)) continue;
        if (selected[MX_ID]) return MA_DUPLICATE;
        memcpy(selected, f, sizeof(selected));
    }
    if (!selected[MX_ID]) return MA_NO_MATCH;
    char **paths[] = {&out->identifier, &out->library_path, &out->headers_path, &out->binary_path};
    for (unsigned i = 0; i < 4; i++) {
        if (!selected[i]) continue;
        size_t n = strlen(selected[i]->text) + 1;
        *paths[i] = malloc(n);
        if (!*paths[i]) { ma_library_free(out); return MA_NO_MEMORY; }
        memcpy(*paths[i], selected[i]->text, n);
    }
    return MA_OK;
}

MaStatus ma_xcframework_find(MaBytes plist, const char *platform, const char *variant,
                             const char *architecture, MaLibrary *out) {
    if (out) *out = (MaLibrary){0};
    if (!out || !plist.data || !platform || !*platform || !architecture || !*architecture)
        return MA_INVALID_ARGUMENT;
    if (plist.size > PTRDIFF_MAX) return MA_BAD_PLIST;
    mx_doc d = {.error = MA_BAD_PLIST};
    bool binary = plist.size >= 8 && !memcmp(plist.data, "bplist00", 8);
    mx_value *root = binary ? mx_binary(&d, plist) : mx_xml(&d, plist);
    MaStatus status = root ? mx_select(root, platform, variant ? variant : "", architecture, out)
                           : d.error;
    while (d.nodes) {
        mx_value *v = d.nodes;
        d.nodes = v->next;
        if (binary) free(v->text);
        free(v->items);
        free(v);
    }
    free(d.refs);
    free(d.used);
    free(d.xml);
    return status;
}

/* ARCHIVE */

enum { AR_MAGIC_SIZE = 8, AR_HEADER = 60 };
static const char ar_magic[] = "!<arch>\n";

typedef struct ArSymbol {
    const char *name;
    size_t member;
} ArSymbol;

typedef struct ArSymbols {
    ArSymbol *items;
    size_t count, capacity;
} ArSymbols;

struct MaArchive {
    MaMember *members;
    size_t count, capacity;
    MaIndexKind kind;
    ArSymbols symbols;
    size_t *buckets;
    size_t mask;
};

const char *ma_status_string(MaStatus status) {
    switch (status) {
    case MA_OK: return "success";
    case MA_INVALID_ARGUMENT: return "invalid argument";
    case MA_NO_MEMORY: return "allocation failed";
    case MA_OVERFLOW: return "size or offset overflow";
    case MA_BAD_ARCHIVE: return "malformed BSD archive";
    case MA_BAD_INDEX: return "malformed archive symbol index";
    case MA_BAD_OBJECT: return "malformed Mach-O object";
    case MA_BAD_FAT: return "malformed universal binary";
    case MA_BAD_PLIST: return "malformed library property list";
    case MA_NO_MATCH: return "no matching slice";
    case MA_DUPLICATE: return "duplicate slice";
    case MA_UNSUPPORTED: return "unsupported format";
    }
    return "unknown archive status";
}

static uint32_t ar_le32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t ar_word(const uint8_t *p, size_t width) {
    uint64_t v = ar_le32(p);
    if (width == 8) v |= (uint64_t)ar_le32(p + 4) << 32;
    return v;
}

static void ar_put(uint8_t *p, size_t width, uint64_t v) {
    for (size_t i = 0; i < width; ++i) p[i] = (uint8_t)(v >> (i * 8));
}

static MaStatus ar_append(ArSymbols *list, const char *name, size_t member) {
    if (list->count == list->capacity) {
        if (list->capacity > SIZE_MAX / 2 / sizeof(ArSymbol)) return MA_OVERFLOW;
        size_t cap = list->capacity ? list->capacity * 2 : 32;
        ArSymbol *next = realloc(list->items, cap * sizeof(*next));
        if (!next) return MA_NO_MEMORY;
        list->capacity = cap;
        list->items = next;
    }
    list->items[list->count++] = (ArSymbol){name, member};
    return MA_OK;
}

/* Non-object members are preserved by the archive writer and contribute
 * no symbols. N_UNDF entries include tentative definitions, which are
 * omitted by the default ranlib convention. The native index includes
 * external definitions even in sections carrying S_ATTR_NO_TOC. */
static MaStatus ar_scan_object(MaBytes bytes, size_t member, ArSymbols *list) {
    const uint8_t *base = bytes.data;
    if (bytes.size < 4) return MA_OK;
    uint32_t magic = ar_le32(base);
    bool large = magic == UINT32_C(0xfeedfacf);
    if (!large && magic != UINT32_C(0xfeedface)) return MA_OK;
    size_t pos = large ? 32 : 28;
    if (bytes.size < pos) return MA_BAD_OBJECT;
    if (ar_le32(base + 12) != 1) return MA_OK;
    size_t ncmds = ar_le32(base + 16), commands = ar_le32(base + 20);
    if (commands > bytes.size - pos || ncmds > commands / 8) return MA_BAD_OBJECT;
    size_t end = pos + commands;
    const uint8_t *table = NULL;
    size_t sections = 0;
    for (size_t i = 0; i < ncmds; ++i) {
        if (end - pos < 8) return MA_BAD_OBJECT;
        size_t length = ar_le32(base + pos + 4);
        if (length < 8 || length > end - pos || length % (large ? 8 : 4))
            return MA_BAD_OBJECT;
        uint32_t command = ar_le32(base + pos);
        if (command == (large ? 0x19u : 1u)) {
            size_t segment = large ? 72 : 56, stride = large ? 80 : 68;
            if (length < segment || (length - segment) % stride) return MA_BAD_OBJECT;
            size_t count = ar_le32(base + pos + segment - 8);
            if (count != (length - segment) / stride) return MA_BAD_OBJECT;
            sections += count;
        } else if (command == 2) {
            if (table || length != 24) return MA_BAD_OBJECT;
            table = base + pos;
        }
        pos += length;
    }
    if (pos != end) return MA_BAD_OBJECT;
    if (!table) return MA_OK;
    size_t off = ar_le32(table + 8), count = ar_le32(table + 12);
    size_t str = ar_le32(table + 16), len = ar_le32(table + 20);
    size_t stride = large ? 16 : 12;
    if (off > bytes.size || count > (bytes.size - off) / stride ||
        str > bytes.size || len > bytes.size - str ||
        (count && off < end) || (len && str < end)) return MA_BAD_OBJECT;
    if (len && count && str < off + stride * count && off < str + len) return MA_BAD_OBJECT;
    for (size_t i = 0; i < count; ++i) {
        const uint8_t *sym = base + off + i * stride;
        unsigned type = sym[4], kind = type & 0x0e;
        if ((type & 0xe0) || !(type & 1)) continue;
        if (kind == 0x0e) {
            if (!sym[5] || sym[5] > sections) return MA_BAD_OBJECT;
        } else if (kind == 0x0a) {
            uint64_t alias = ar_word(sym + 8, large ? 8 : 4);
            if (alias >= len || !base[str + alias] ||
                !memchr(base + str + alias, 0, len - (size_t)alias)) return MA_BAD_OBJECT;
        } else if (kind != 0x02) continue;
        size_t at = ar_le32(sym);
        if (at >= len) return MA_BAD_OBJECT;
        const char *name = (const char *)base + str + at;
        if (!*name || !memchr(name, 0, len - at)) return MA_BAD_OBJECT;
        MaStatus status = ar_append(list, name, member);
        if (status != MA_OK) return status;
    }
    return MA_OK;
}

static MaStatus ar_scan(const MaMember *members, size_t count, ArSymbols *list) {
    for (size_t i = 0; i < count; ++i) {
        MaStatus status = ar_scan_object(members[i].bytes, i, list);
        if (status != MA_OK) return status;
    }
    return MA_OK;
}

/* Hash the complete spelling and confirm collisions with strcmp. The first
 * definition in archive order wins when multiple objects export a name. */
static size_t ar_slot(const MaArchive *a, const char *name) {
    uint32_t h = UINT32_C(2166136261);
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p)
        h = (h ^ *p) * UINT32_C(16777619);
    size_t i = (h ^ (h >> 16)) & a->mask;
    while (a->buckets[i] && strcmp(name, a->symbols.items[a->buckets[i] - 1].name))
        i = (i + 1) & a->mask;
    return i;
}

static MaStatus ar_hash(MaArchive *a) {
    if (!a->symbols.count) return MA_OK;
    size_t capacity = 8;
    while (capacity / 2 < a->symbols.count) {
        if (capacity > SIZE_MAX / 2 / sizeof(size_t)) return MA_OVERFLOW;
        capacity *= 2;
    }
    a->buckets = calloc(capacity, sizeof(size_t));
    if (!a->buckets) return MA_NO_MEMORY;
    a->mask = capacity - 1;
    for (size_t i = 0; i < a->symbols.count; ++i) {
        const ArSymbol *s = &a->symbols.items[i];
        size_t slot = ar_slot(a, s->name);
        size_t old = a->buckets[slot];
        if (!old || a->symbols.items[old - 1].member > s->member)
            a->buckets[slot] = i + 1;
    }
    return MA_OK;
}

void ma_archive_free(MaArchive *a) {
    if (!a) return;
    for (size_t i = 0; i < a->count; ++i) free((void *)a->members[i].name);
    free(a->members);
    free(a->symbols.items);
    free(a->buckets);
    free(a);
}

size_t ma_archive_count(const MaArchive *a) { return a ? a->count : 0; }
size_t ma_archive_symbol_count(const MaArchive *a) { return a ? a->symbols.count : 0; }
MaIndexKind ma_archive_index_kind(const MaArchive *a) { return a ? a->kind : MA_INDEX_NONE; }

const MaMember *ma_archive_member(const MaArchive *a, size_t index) {
    return a && index < a->count ? &a->members[index] : NULL;
}

const char *ma_archive_symbol(const MaArchive *a, size_t i, size_t *member_index) {
    if (!a || i >= a->symbols.count) return NULL;
    if (member_index) *member_index = a->symbols.items[i].member;
    return a->symbols.items[i].name;
}

const MaMember *ma_archive_lookup(const MaArchive *a, const char *symbol) {
    if (!a || !symbol) return NULL;
    if (a->buckets) {
        size_t slot = a->buckets[ar_slot(a, symbol)];
        return slot ? &a->members[a->symbols.items[slot - 1].member] : NULL;
    }
    /* Sorted on-disk indexes can be queried without building another
     * index. For duplicate keys use the earliest physical member. */
    size_t lo = 0, hi = a->symbols.count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (strcmp(a->symbols.items[mid].name, symbol) < 0) lo = mid + 1;
        else hi = mid;
    }
    size_t best = SIZE_MAX;
    for (; lo < a->symbols.count; ++lo) {
        const ArSymbol *entry = &a->symbols.items[lo];
        if (strcmp(entry->name, symbol)) break;
        if (entry->member < best) best = entry->member;
    }
    return best == SIZE_MAX ? NULL : &a->members[best];
}

static const char *const ar_toc_names[] = {
    NULL, "__.SYMDEF", "__.SYMDEF SORTED", "__.SYMDEF_64", "__.SYMDEF_64 SORTED"
};

static MaIndexKind ar_kind(const char *s, size_t n) {
    for (int i = MA_INDEX_UNSORTED; i <= MA_INDEX_SORTED64; ++i) {
        if (strlen(ar_toc_names[i]) == n && !memcmp(s, ar_toc_names[i], n))
            return (MaIndexKind)i;
    }
    return MA_INDEX_NONE;
}

static size_t ar_width(MaIndexKind kind) {
    return kind == MA_INDEX_SORTED64 || kind == MA_INDEX_UNSORTED64 ? 8 : 4;
}

static bool ar_sorted(MaIndexKind kind) {
    return kind == MA_INDEX_SORTED || kind == MA_INDEX_SORTED64;
}

/* ran_off is the offset of a member header, never the start of its payload.
 * Member headers are strictly increasing, even when symbols are sorted. */
static size_t ar_member_index(const MaArchive *a, uint64_t offset) {
    size_t lo = 0, hi = a->count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        size_t pos = a->members[mid].header_offset;
        if (pos == offset) return mid;
        if (pos < offset) lo = mid + 1;
        else hi = mid;
    }
    return SIZE_MAX;
}

static MaStatus ar_read_index(MaArchive *a, MaBytes toc) {
    size_t width = ar_width(a->kind), stride = width * 2;
    if (toc.size < stride) return MA_BAD_INDEX;
    uint64_t table = ar_word(toc.data, width);
    if (table % stride || table > toc.size - stride) return MA_BAD_INDEX;
    size_t count = (size_t)table / stride, start = stride + (size_t)table;
    uint64_t length = ar_word(toc.data + start - width, width);
    if (length > toc.size - start || toc.size - start - length > 7) return MA_BAD_INDEX;
    for (size_t i = start + (size_t)length; i < toc.size; ++i)
        if (toc.data[i] && toc.data[i] != '\n') return MA_BAD_INDEX;
    if (count > SIZE_MAX / sizeof(ArSymbol)) return MA_OVERFLOW;
    if (count) {
        a->symbols.items = malloc(count * sizeof(ArSymbol));
        if (!a->symbols.items) return MA_NO_MEMORY;
        a->symbols.capacity = count;
    }
    const char *strings = (const char *)toc.data + start;
    const char *previous = NULL;
    size_t member = SIZE_MAX;
    while (length && strings[length - 1] != 0) --length;
    for (size_t i = 0; i < count; ++i) {
        const uint8_t *record = toc.data + width + i * stride;
        uint64_t strx = ar_word(record, width);
        uint64_t off = ar_word(record + width, width);
        if (member == SIZE_MAX || a->members[member].header_offset != off)
            member = ar_member_index(a, off);
        if (member == SIZE_MAX || strx >= length) return MA_BAD_INDEX;
        const char *name = strings + strx;
        if (!*name) return MA_BAD_INDEX;
        if (previous && ar_sorted(a->kind) && strcmp(previous, name) > 0) return MA_BAD_INDEX;
        a->symbols.items[a->symbols.count++] = (ArSymbol){name, member};
        previous = name;
    }
    return MA_OK;
}

/* BSD decimal fields are fixed-width and space-padded. Reject signs,
 * embedded whitespace and unrepresentable values before pointer arithmetic. */
static bool ar_decimal(const uint8_t *bytes, size_t n, size_t *out) {
    size_t i = 0, value = 0;
    while (i < n && bytes[i] == ' ') ++i;
    size_t first = i;
    while (i < n && bytes[i] >= '0' && bytes[i] <= '9') {
        unsigned digit = bytes[i++] - '0';
        if (value > (SIZE_MAX - digit) / 10) return false;
        value = value * 10 + digit;
    }
    if (first == i) return false;
    while (i < n && bytes[i] == ' ') ++i;
    *out = value;
    return i == n;
}

static MaStatus ar_push(MaArchive *a, const char *s, size_t n, MaBytes bytes, size_t off) {
    if (a->count == a->capacity) {
        if (a->capacity > SIZE_MAX / 2 / sizeof(MaMember)) return MA_OVERFLOW;
        size_t cap = a->capacity ? 2 * a->capacity : 8;
        MaMember *next = realloc(a->members, cap * sizeof(*next));
        if (!next) return MA_NO_MEMORY;
        a->members = next;
        a->capacity = cap;
    }
    char *name = malloc(n + 1);
    if (!name) return MA_NO_MEMORY;
    memcpy(name, s, n);
    name[n] = 0;
    a->members[a->count++] = (MaMember){name, bytes, off};
    return MA_OK;
}

static MaStatus ar_read_members(MaBytes file, MaArchive *a, bool use_index, bool lazy) {
    if (file.size > PTRDIFF_MAX) return MA_OVERFLOW;
    if (file.size < AR_MAGIC_SIZE || memcmp(file.data, ar_magic, AR_MAGIC_SIZE))
        return MA_BAD_ARCHIVE;
    size_t pos = AR_MAGIC_SIZE;
    MaBytes toc = {0};
    while (pos < file.size) {
        if (file.size - pos < AR_HEADER) return MA_BAD_ARCHIVE;
        const uint8_t *h = file.data + pos;
        size_t n;
        if (h[58] != 0x60 || h[59] != '\n' || !ar_decimal(h + 48, 10, &n) ||
            n > file.size - pos - AR_HEADER) return MA_BAD_ARCHIVE;
        const char *name = (const char *)h;
        size_t length = 16, skip = 0;
        if (!memcmp(h, "#1/", 3)) {
            if (!ar_decimal(h + 3, 13, &skip) || !skip || skip > n) return MA_BAD_ARCHIVE;
            name += AR_HEADER;
            length = skip;
            while (length && !name[length - 1]) --length;
        } else {
            while (length && name[length - 1] == ' ') --length;
            if (length && name[0] == '/') return MA_UNSUPPORTED;
            if (length && name[length - 1] == '/') --length;
        }
        if (!length || memchr(name, 0, length) || memchr(name, '\n', length) ||
            memchr(name, '\r', length)) return MA_BAD_ARCHIVE;
        MaBytes payload = {h + AR_HEADER + skip, n - skip};
        MaIndexKind kind = ar_kind(name, length);
        if (kind != MA_INDEX_NONE) {
            if (a->kind != MA_INDEX_NONE) return MA_BAD_INDEX;
            a->kind = kind;
            toc = payload;
        } else {
            MaStatus status = ar_push(a, name, length, payload, pos);
            if (status != MA_OK) return status;
        }
        pos += AR_HEADER + n;
        if (n & 1) {
            if (pos == file.size || file.data[pos] != '\n') return MA_BAD_ARCHIVE;
            ++pos;
        }
    }
    if (!use_index) return MA_OK;
    MaStatus status = toc.data ? ar_read_index(a, toc) : ar_scan(a->members, a->count, &a->symbols);
    if (status != MA_OK || (lazy && ar_sorted(a->kind))) return status;
    return ar_hash(a);
}

static MaStatus ar_open(MaBytes file, MaArchive **out, bool lazy) {
    if (!out) return MA_INVALID_ARGUMENT;
    *out = NULL;
    if (!file.data) return MA_INVALID_ARGUMENT;
    MaArchive *a = calloc(1, sizeof(*a));
    if (!a) return MA_NO_MEMORY;
    MaStatus status = ar_read_members(file, a, true, lazy);
    if (status == MA_OK) *out = a;
    else ma_archive_free(a);
    return status;
}

MaStatus ma_archive_open(MaBytes file, MaArchive **out) {
    return ar_open(file, out, false);
}

MaStatus ma_archive_open_lazy(MaBytes file, MaArchive **out) {
    return ar_open(file, out, true);
}

MaStatus ma_archive_open_arch(MaBytes file, MaArch arch, bool fallback, MaArchive **out) {
    if (!out) return MA_INVALID_ARGUMENT;
    *out = NULL;
    if (!arch.cpu_type || !file.data) return MA_INVALID_ARGUMENT;
    if (file.size < AR_MAGIC_SIZE || memcmp(file.data, ar_magic, AR_MAGIC_SIZE)) {
        MaSlice slice;
        MaStatus status = ma_fat_select(file, arch, fallback, &slice);
        if (status != MA_OK) return status;
        file = slice.bytes;
        arch = slice.arch;
        fallback = false;
    }
    MaArchive *a = NULL;
    MaStatus status = ma_archive_open(file, &a);
    if (status != MA_OK) return status;
    for (size_t i = 0; i < a->count; ++i) {
        MaBytes bytes = a->members[i].bytes;
        if (bytes.size < 4) continue;
        uint32_t magic = ar_le32(bytes.data);
        if (magic != UINT32_C(0xfeedfacf) && magic != UINT32_C(0xfeedface)) continue;
        if (bytes.size < (magic == UINT32_C(0xfeedfacf) ? 32u : 28u)) {
            ma_archive_free(a);
            return MA_BAD_OBJECT;
        }
        MaArch actual = {ar_le32(bytes.data + 4), ar_le32(bytes.data + 8)};
        uint64_t generic = fallback ? mf_generic(arch) : 0;
        if (mf_key(arch) != mf_key(actual) && (!generic || generic != mf_key(actual))) {
            ma_archive_free(a);
            return MA_NO_MATCH;
        }
    }
    *out = a;
    return MA_OK;
}

/* A deterministic BSD archive. The 60-byte header leaves a four-byte
 * residue, so the extended name needs four bytes beyond a multiple of eight.
 * Object padding belongs to ar_size and uses the conventional newline byte. */
typedef struct ArLayout {
    size_t offset, name_size, padded, next;
} ArLayout;

static MaStatus ar_layout(size_t pos, size_t length, size_t size, ArLayout *layout) {
    if (length > SIZE_MAX - 11 || size > SIZE_MAX - 7) return MA_OVERFLOW;
    size_t name_size = ((length + 7) & ~(size_t)7) + 4;
    size_t padded = (size + 7) & ~(size_t)7;
    if (pos > SIZE_MAX - AR_HEADER || name_size > SIZE_MAX - pos - AR_HEADER ||
        padded > SIZE_MAX - pos - AR_HEADER - name_size ||
        (uint64_t)name_size + padded > UINT64_C(9999999999)) return MA_OVERFLOW;
    *layout = (ArLayout){pos, name_size, padded, pos + AR_HEADER + name_size + padded};
    return MA_OK;
}

static uint8_t *ar_header(uint8_t *file, const ArLayout *layout, const char *name) {
    uint8_t *h = file + layout->offset;
    memset(h, ' ', AR_HEADER);
    char number[32];
    int len = snprintf(number, sizeof(number), "#1/%zu", layout->name_size);
    memcpy(h, number, (size_t)len);
    h[16] = h[28] = h[34] = '0';
    memcpy(h + 40, "100644", 6);
    len = snprintf(number, sizeof(number), "%zu", layout->name_size + layout->padded);
    memcpy(h + 48, number, (size_t)len);
    h[58] = 0x60;
    h[59] = '\n';
    memcpy(h + AR_HEADER, name, strlen(name));
    return h + AR_HEADER + layout->name_size;
}

static int ar_symbol_order(const void *left, const void *right) {
    const ArSymbol *a = left, *b = right;
    int cmp = strcmp(a->name, b->name);
    return cmp ? cmp : (a->member > b->member) - (a->member < b->member);
}

/* A sorted ranlib table requires unique names. Preserve the original
 * order for duplicate definitions so the first member keeps precedence. */
static MaStatus ar_prepare_order(ArSymbols *symbols, MaIndexKind *kind) {
    if (!ar_sorted(*kind) || symbols->count < 2) return MA_OK;
    size_t n = symbols->count;
    ArSymbol *copy = malloc(n * sizeof(*copy));
    if (!copy) return MA_NO_MEMORY;
    memcpy(copy, symbols->items, n * sizeof(*copy));
    qsort(copy, n, sizeof(*copy), ar_symbol_order);
    for (size_t i = 1; i < n; ++i) {
        if (!strcmp(copy[i - 1].name, copy[i].name)) {
            *kind = *kind == MA_INDEX_SORTED64 ? MA_INDEX_UNSORTED64 : MA_INDEX_UNSORTED;
            free(copy);
            return MA_OK;
        }
    }
    free(symbols->items);
    symbols->items = copy;
    symbols->capacity = n;
    return MA_OK;
}

static MaStatus ar_toc_layout(const ArSymbols *symbols, MaIndexKind kind, ArLayout *layout) {
    size_t width = ar_width(kind), stride = 2 * width;
    if (symbols->count > SIZE_MAX / stride - 1) return MA_OVERFLOW;
    size_t table = symbols->count * stride, strings = 0;
    for (size_t i = 0; i < symbols->count; ++i) {
        size_t n = strlen(symbols->items[i].name) + 1;
        if (n > SIZE_MAX - strings) return MA_OVERFLOW;
        strings += n;
    }
    if (strings > SIZE_MAX - table - stride ||
        (width == 4 && (table > UINT32_MAX || strings > UINT32_MAX - 7)))
        return MA_OVERFLOW;
    return ar_layout(AR_MAGIC_SIZE, strlen(ar_toc_names[kind]), stride + table + strings, layout);
}

static void ar_write_toc(uint8_t *file, MaIndexKind kind, const ArSymbols *symbols,
                         const ArLayout *toc, const ArLayout *members) {
    size_t width = ar_width(kind), table = symbols->count * 2 * width;
    uint8_t *p = ar_header(file, toc, ar_toc_names[kind]);
    ar_put(p, width, table);
    ar_put(p + width + table, width, toc->padded - table - 2 * width);
    uint8_t *strings = p + 2 * width + table;
    size_t used = 0;
    for (size_t i = 0; i < symbols->count; ++i) {
        const ArSymbol *s = &symbols->items[i];
        size_t n = strlen(s->name) + 1;
        uint8_t *record = p + width + 2 * width * i;
        ar_put(record, width, used);
        ar_put(record + width, width, members[s->member].offset);
        memcpy(strings + used, s->name, n);
        used += n;
    }
}

MaStatus ma_archive_build(const MaMember *members, size_t count, MaIndexKind kind,
                          uint8_t **out, size_t *size) {
    if (out) *out = NULL;
    if (size) *size = 0;
    if (!out || !size || (!members && count) || (unsigned)kind > MA_INDEX_SORTED64)
        return MA_INVALID_ARGUMENT;
    if (count > SIZE_MAX / sizeof(ArLayout)) return MA_OVERFLOW;
    ArLayout *layout = count ? malloc(count * sizeof(*layout)) : NULL;
    if (count && !layout) return MA_NO_MEMORY;
    ArSymbols symbols = {0};
    ArLayout toc = {0};
    MaStatus status = MA_OK;
    size_t total = AR_MAGIC_SIZE;
    for (size_t i = 0; i < count; ++i) {
        const MaMember *m = members + i;
        if (!m->name || !*m->name || strchr(m->name, '\n') || strchr(m->name, '\r') ||
            ar_kind(m->name, strlen(m->name)) != MA_INDEX_NONE ||
            (m->bytes.size && !m->bytes.data)) {
            status = MA_INVALID_ARGUMENT;
            goto done;
        }
        status = ar_layout(total, strlen(m->name), m->bytes.size, &layout[i]);
        if (status != MA_OK) goto done;
        total = layout[i].next;
    }
    if (kind != MA_INDEX_NONE) {
        status = ar_scan(members, count, &symbols);
        if (status != MA_OK) goto done;
        status = ar_prepare_order(&symbols, &kind);
        if (status != MA_OK) goto done;
        status = ar_toc_layout(&symbols, kind, &toc);
        if (status != MA_OK) goto done;
        size_t delta = toc.next - AR_MAGIC_SIZE;
        if (delta > SIZE_MAX - total) {
            status = MA_OVERFLOW;
            goto done;
        }
        total += delta;
        for (size_t i = 0; i < count; ++i) {
            layout[i].offset += delta;
            if (ar_width(kind) == 4 && layout[i].offset > UINT32_MAX) {
                status = MA_OVERFLOW;
                goto done;
            }
        }
    }
    if (total > PTRDIFF_MAX) {
        status = MA_OVERFLOW;
        goto done;
    }
    uint8_t *file = calloc(1, total);
    if (!file) {
        status = MA_NO_MEMORY;
        goto done;
    }
    memcpy(file, ar_magic, AR_MAGIC_SIZE);
    if (kind != MA_INDEX_NONE) ar_write_toc(file, kind, &symbols, &toc, layout);
    for (size_t i = 0; i < count; ++i) {
        uint8_t *body = ar_header(file, &layout[i], members[i].name);
        MaBytes source = members[i].bytes;
        if (source.size) memcpy(body, source.data, source.size);
        memset(body + source.size, '\n', layout[i].padded - source.size);
    }
    *out = file;
    *size = total;
done:
    free(layout);
    free(symbols.items);
    return status;
}

static MaStatus ar_reindex_thin(MaBytes file, MaIndexKind kind, uint8_t **out, size_t *size) {
    MaArchive *a = calloc(1, sizeof(*a));
    if (!a) return MA_NO_MEMORY;
    MaStatus status = ar_read_members(file, a, false, false);
    if (status == MA_OK) status = ma_archive_build(a->members, a->count, kind, out, size);
    ma_archive_free(a);
    return status;
}

MaStatus ma_archive_reindex(MaBytes file, MaIndexKind kind, uint8_t **out, size_t *size) {
    if (out) *out = NULL;
    if (size) *size = 0;
    if (!file.data || !out || !size || (unsigned)kind > MA_INDEX_SORTED64)
        return MA_INVALID_ARGUMENT;
    if (file.size < AR_MAGIC_SIZE || !memcmp(file.data, ar_magic, AR_MAGIC_SIZE))
        return ar_reindex_thin(file, kind, out, size);

    /* Validate the complete container first. A slice must be a thin BSD
     * archive. Never recurse into nested universal binaries. */
    mf_table table;
    MaStatus status = mf_open(file, &table);
    if (status != MA_OK) return status;
    if (table.count > SIZE_MAX / sizeof(MaSlice)) return MA_OVERFLOW;
    MaSlice *slices = calloc(table.count, sizeof(*slices));
    if (!slices) return MA_NO_MEMORY;
    for (size_t i = 0; i < table.count; ++i) {
        MaSlice input;
        status = mf_entry(&table, i, &input);
        if (status != MA_OK) break;
        uint8_t *data = NULL;
        size_t length = 0;
        status = ar_reindex_thin(input.bytes, kind, &data, &length);
        if (status != MA_OK) break;
        slices[i] = (MaSlice){input.arch, {data, length}, input.align_log2, 0};
    }
    if (status == MA_OK)
        status = ma_fat_build(slices, table.count, table.stride == mf_stride64, out, size);
    for (size_t i = 0; i < table.count; ++i) free((void *)slices[i].bytes.data);
    free(slices);
    return status;
}
