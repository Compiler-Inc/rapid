#include "../tools/app_bundle.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

static unsigned checks, failures;

#define CHECK(expr) do { \
    ++checks; \
    if (!(expr)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
        ++failures; \
    } \
} while (0)

#define CONTENT(s) {(const uint8_t *)(s), sizeof(s) - 1}
#define SHARED "Frameworks/Shared.framework"
#define ACTION "PlugIns/Action.appex"
#define EXTRA "Frameworks/libExtra.dylib"
#define SEAL "_CodeSignature/CodeResources"

static const AbFile resources[] = {
    {"en.lproj/Localizable.strings", CONTENT("\"title\" = \"Sample\";\n"), 0644},
    {"Theme.bundle/content.dat", CONTENT("\0\1\2\3theme\0contents"), 0},
    {"Readme.txt", CONTENT("This is a plain resource.\n"), 0644},
    {"Alias.txt", CONTENT("Readme.txt"), AB_SYMLINK | 0777},
    {"A&B.txt", CONTENT("one & two\n"), 0644},
    {SHARED "/Palette.bundle/tint.dat", CONTENT("tint"), 0644},
    {ACTION "/label.txt", CONTENT("action"), 0644}
};

static const char *const executables[] = {"Sample", SHARED "/Shared", EXTRA, ACTION "/Action"};
static const char *const plists[] = {"Info.plist", SHARED "/Info.plist", NULL, ACTION "/Info.plist"};
static const char *const seals[] = {SEAL, SHARED "/" SEAL, NULL, ACTION "/" SEAL};

static AbOptions configure(AbTarget targets[4], const CsBytes inputs[4]) {
    targets[0] = (AbTarget){.kind = AB_APP, .path = "", .executable = "Sample",
        .identifier = "org.example.sample", .binary = inputs[0]};
    targets[1] = (AbTarget){.kind = AB_FRAMEWORK, .path = SHARED, .executable = "Shared",
        .identifier = "org.example.sample.shared", .binary = inputs[1]};
    targets[2] = (AbTarget){.kind = AB_DYLIB, .path = EXTRA, .executable = "libExtra.dylib",
        .identifier = "org.example.sample.extra", .binary = inputs[2]};
    targets[3] = (AbTarget){.kind = AB_EXTENSION, .path = ACTION, .executable = "Action",
        .identifier = "org.example.sample.action", .binary = inputs[3]};
    return (AbOptions){.name = "Sample.app", .targets = targets, .target_count = 4,
        .resources = resources, .resource_count = sizeof(resources) / sizeof(*resources),
        .simulator = true, .minimum_os = "17.0", .page_size = 16384};
}

static bool success(AbStatus status, const char *operation) {
    if (status == AB_OK) return true;
    fprintf(stderr, "%s: %s\n", operation, ab_status_string(status));
    return false;
}

static bool equal(CsBytes a, CsBytes b) {
    return a.size == b.size && (!a.size || (a.data && b.data && !memcmp(a.data, b.data, a.size)));
}

static const AbFile *lookup(const AbBundle *bundle, const char *name) {
    for (size_t i = 0; i < bundle->count; ++i)
        if (!strcmp(bundle->files[i].path, name)) return bundle->files + i;
    return NULL;
}

static uint16_t le16(const uint8_t *p) {
    return (uint16_t)(p[0] | (unsigned)p[1] << 8);
}

static uint32_t le32(const uint8_t *p) {
    return le16(p) | (uint32_t)le16(p + 2) << 16;
}

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void put32(uint8_t *p, uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i));
}

static void put64(uint8_t *p, uint64_t v) {
    put32(p, (uint32_t)v);
    put32(p + 4, (uint32_t)(v >> 32));
}

enum { TEXT = 32, SECTION = 104, LINKEDIT = 184, LAST = 256,
       BODY = 2048, LINK_OFFSET = 16384, IMAGE_SIZE = LINK_OFFSET + 384 };

static CsBytes make_image(uint8_t *p, unsigned index) {
    const bool dylib = index == 1 || index == 2;
    const uint64_t vm = dylib ? 0 : UINT64_C(0x100000000);
    memset(p, 0, IMAGE_SIZE);
    put32(p, UINT32_C(0xfeedfacf));
    put32(p + 4, 0x0100000c);
    put32(p + 12, dylib ? 6 : 2);
    put32(p + 16, 3);
    put32(p + 20, LAST - TEXT + (dylib ? 64 : 24));
    put32(p + 24, dylib ? 0x85 : 0x200085);
    put32(p + TEXT, 0x19);
    put32(p + TEXT + 4, 152);
    memcpy(p + TEXT + 8, "__TEXT", 6);
    put64(p + TEXT + 24, vm);
    put64(p + TEXT + 32, LINK_OFFSET);
    put64(p + TEXT + 48, LINK_OFFSET);
    put32(p + TEXT + 56, 5);
    put32(p + TEXT + 60, 5);
    put32(p + TEXT + 64, 1);
    memcpy(p + SECTION, "__text", 6);
    memcpy(p + SECTION + 16, "__TEXT", 6);
    put64(p + SECTION + 32, vm + BODY);
    put64(p + SECTION + 40, 8);
    put32(p + SECTION + 48, BODY);
    put32(p + SECTION + 52, 2);
    put32(p + SECTION + 64, UINT32_C(0x80000400));
    put32(p + LINKEDIT, 0x19);
    put32(p + LINKEDIT + 4, 72);
    memcpy(p + LINKEDIT + 8, "__LINKEDIT", 10);
    put64(p + LINKEDIT + 24, vm + LINK_OFFSET);
    put64(p + LINKEDIT + 32, LINK_OFFSET);
    put64(p + LINKEDIT + 40, LINK_OFFSET);
    put64(p + LINKEDIT + 48, IMAGE_SIZE - LINK_OFFSET);
    put32(p + LINKEDIT + 56, 1);
    put32(p + LINKEDIT + 60, 1);
    if (dylib) {
        const char *name = index == 1 ? "@rpath/Shared.framework/Shared" : "@rpath/libExtra.dylib";
        put32(p + LAST, 0x0d);
        put32(p + LAST + 4, 64);
        put32(p + LAST + 8, 24);
        memcpy(p + LAST + 24, name, strlen(name) + 1);
    } else {
        put32(p + LAST, UINT32_C(0x80000028));
        put32(p + LAST + 4, 24);
        put64(p + LAST + 8, BODY);
    }
    put32(p + BODY, UINT32_C(0x52800000) | index << 5);
    put32(p + BODY + 4, UINT32_C(0xd65f03c0));
    for (size_t i = LINK_OFFSET; i < IMAGE_SIZE; ++i) p[i] = (uint8_t)(i + index);
    return (CsBytes){p, IMAGE_SIZE};
}

/* Decode each central-directory entry and its local record, then compare
 * actual file contents and Unix modes with the staged bundle. */
static bool zip_payload(CsBytes packed, unsigned method, CsBytes expected) {
    if (method == AB_STORE) return equal(packed, expected);
    if (method != AB_DEFLATE || packed.size > UINT_MAX || expected.size >= UINT_MAX) return false;
    uint8_t *buf = malloc(expected.size + 1);
    if (!buf) return false;
    z_stream z = {0};
    z.next_in = (Bytef *)packed.data;
    z.avail_in = (uInt)packed.size;
    z.next_out = buf;
    z.avail_out = (uInt)expected.size + 1;
    bool ok = inflateInit2(&z, -MAX_WBITS) == Z_OK;
    if (ok) {
        ok = inflate(&z, Z_FINISH) == Z_STREAM_END && z.total_in == packed.size &&
             equal((CsBytes){buf, z.total_out}, expected);
        inflateEnd(&z);
    }
    free(buf);
    return ok;
}

static bool zip_valid(CsBytes zip, const AbBundle *bundle, AbMethod method) {
    static const char prefix[] = "Payload/Sample.app/";
    if (zip.size < 22) return false;
    size_t end = zip.size - 22;
    const uint8_t *e = zip.data + end;
    size_t count = le16(e + 10), pos = le32(e + 16);
    if (le32(e) != 0x06054b50 || le16(e + 20) || count != le16(e + 8) ||
        pos > end || le32(e + 12) != end - pos) return false;
    size_t directory = pos, matched = 0;
    bool seen[64] = {false};
    if (bundle->count > sizeof(seen) / sizeof(*seen)) return false;
    for (size_t i = 0; i < count; ++i) {
        if (end - pos < 46) return false;
        const uint8_t *c = zip.data + pos;
        size_t n = le16(c + 28), extra = le16(c + 30), comment = le16(c + 32);
        size_t compressed = le32(c + 20), off = le32(c + 42);
        if (le32(c) != 0x02014b50 || !n || n + extra + comment > end - pos - 46 ||
            off > directory || directory - off < 30) return false;
        pos += 46 + n + extra + comment;
        const uint8_t *local = zip.data + off;
        unsigned codec = le16(c + 10);
        size_t header = 30 + n + le16(local + 28);
        if (le32(local) != 0x04034b50 || codec != (unsigned)method ||
            memcmp(c + 8, local + 6, 22) || le16(local + 26) != n ||
            header > directory - off || compressed > directory - off - header ||
            memcmp(c + 46, local + 30, n)) return false;
        if (c[46 + n - 1] == '/') continue;
        if (n <= sizeof(prefix) - 1 || memcmp(c + 46, prefix, sizeof(prefix) - 1)) return false;
        const uint8_t *name = c + 46 + sizeof(prefix) - 1;
        size_t length = n - (sizeof(prefix) - 1), j = 0;
        while (j < bundle->count && (strlen(bundle->files[j].path) != length ||
               memcmp(bundle->files[j].path, name, length))) ++j;
        if (j == bundle->count || seen[j]) return false;
        seen[j] = true;
        ++matched;
        const AbFile *f = bundle->files + j;
        unsigned mode = le32(c + 38) >> 16;
        bool link = (f->mode & 0170000) == AB_SYMLINK;
        unsigned permissions = f->mode ? (f->mode & 0777) : 0644;
        if ((mode & 0170000) != (link ? (unsigned)AB_SYMLINK : 0100000u) ||
            (mode & 0777) != permissions || le32(c + 24) != f->data.size ||
            le32(c + 16) != crc32(0, f->data.data, (uInt)f->data.size) ||
            !zip_payload((CsBytes){local + header, compressed}, codec, f->data)) return false;
    }
    return pos == end && matched == bundle->count;
}

static void check_ipa(const AbBundle *bundle, AbMethod method) {
    uint8_t *first = NULL, *second = NULL;
    size_t a = 0, b = 0;
    CHECK(success(ab_ipa(bundle, method, &first, &a), "encode"));
    CHECK(success(ab_ipa(bundle, method, &second, &b), "repeat encode"));
    CHECK(first && second && equal((CsBytes){first, a}, (CsBytes){second, b}));
    CHECK(first && zip_valid((CsBytes){first, a}, bundle, method));
    free(second);
    free(first);
}

static char *xml_text(const AbFile *f) {
    if (!f || !f->data.size || memchr(f->data.data, 0, f->data.size)) return NULL;
    char *s = malloc(f->data.size + 1);
    if (s) {
        memcpy(s, f->data.data, f->data.size);
        s[f->data.size] = 0;
    }
    return s;
}

static bool field(const char *xml, const char *key, const char *value) {
    char expected[192];
    int n = snprintf(expected, sizeof(expected), "<key>%s</key><string>%s</string>", key, value);
    return n > 0 && (size_t)n < sizeof(expected) && strstr(xml, expected);
}

/* Decode the value under one files2 key, without reusing the writer's
 * encoder or accepting a matching hash listed under some other filename. */
static bool sealed(const char *xml, const char *path, const char *key,
                   const uint8_t *digest, size_t length) {
    static const char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char entry[128], tag[64];
    snprintf(entry, sizeof(entry), "<key>%s</key>", path);
    snprintf(tag, sizeof(tag), "<key>%s</key>", key);
    const char *files = strstr(xml, "<key>files2</key>");
    const char *record = files ? strstr(files, entry) : NULL;
    const char *end = record ? strstr(record, "</dict>") : NULL;
    const char *hash = record ? strstr(record, tag) : NULL;
    const char *p = hash ? strstr(hash, "<data>") : NULL;
    if (!p || !end || p >= end) return false;
    p += 6;
    size_t n = 0;
    unsigned bits = 0, value = 0;
    for (; p < end && *p != '<'; ++p) {
        if (*p == '=' || *p == '\n' || *p == ' ' || *p == '\t' || *p == '\r') continue;
        const char *digit = strchr(alphabet, *p);
        if (!digit) return false;
        value = (value << 6) | (unsigned)(digit - alphabet);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (n == length || digest[n++] != (uint8_t)(value >> bits)) return false;
        }
    }
    return n == length && !strncmp(p, "</data>", 7);
}

static CsBytes slot(CsBytes blob, uint32_t type) {
    if (blob.size < 12 || be32(blob.data) != UINT32_C(0xfade0cc0)) return (CsBytes){0};
    size_t total = be32(blob.data + 4), count = be32(blob.data + 8);
    if (total < 12 || total > blob.size || count > (total - 12) / 8) return (CsBytes){0};
    for (size_t i = 0; i < count; ++i) {
        const uint8_t *entry = blob.data + 12 + i * 8;
        if (be32(entry) != type) continue;
        size_t off = be32(entry + 4);
        if (off < 12 + 8 * count || off > total - 8) break;
        size_t n = be32(blob.data + off + 4);
        if (n >= 8 && n <= total - off) return (CsBytes){blob.data + off, n};
    }
    return (CsBytes){0};
}

/* Check the ad hoc directory directly, including the external resource
 * envelope in special slot three and every page of the finalized file. */
static bool verify_target(const AbBundle *bundle, const AbOptions *o, size_t i,
                          uint8_t cdhash[32]) {
    const AbTarget *target = o->targets + i;
    const AbFile *binary = lookup(bundle, executables[i]);
    const AbFile *info = plists[i] ? lookup(bundle, plists[i]) : NULL;
    const AbFile *seal = seals[i] ? lookup(bundle, seals[i]) : NULL;
    if (!binary || binary->mode != 0755 || (plists[i] && (!info || !seal))) return false;
    CsBytes file = binary->data;
    if (file.size < IMAGE_SIZE || memcmp(file.data + TEXT, target->binary.data + TEXT, 152) ||
        memcmp(file.data + BODY, target->binary.data + BODY, IMAGE_SIZE - BODY)) return false;
    size_t end = (size_t)le32(file.data + 20) + 32, offset = 0;
    if (end > BODY || end > file.size) return false;
    for (size_t pos = 32; end - pos >= 8;) {
        const uint8_t *p = file.data + pos;
        size_t size = le32(p + 4);
        if (size < 8 || size > end - pos) return false;
        if (le32(p) == 0x1d && size == 16) {
            offset = le32(p + 8);
            if (offset > file.size || le32(p + 12) != file.size - offset) return false;
        }
        pos += size;
    }
    if (offset < IMAGE_SIZE) return false;
    CsBytes blob = {file.data + offset, file.size - offset};
    CsBytes cd = slot(blob, 0);
    if (cd.size < 88 || be32(cd.data) != UINT32_C(0xfade0c02) || !(be32(cd.data + 12) & 2) ||
        cd.data[36] != 32 || cd.data[37] != 2 || cd.data[39] != 14 ||
        be32(cd.data + 32) != offset) return false;
    size_t hash = be32(cd.data + 16), id = be32(cd.data + 20);
    size_t special = be32(cd.data + 24), pages = be32(cd.data + 28);
    if (special < (seal ? 3u : 2u) || special > 7 || hash < special * 32 ||
        hash > cd.size || pages != (offset + o->page_size - 1) / o->page_size ||
        pages * 32 != cd.size - hash || id >= cd.size ||
        strlen(target->identifier) >= cd.size - id ||
        memcmp(cd.data + id, target->identifier, strlen(target->identifier) + 1)) return false;
    CsBytes slots[8] = {{0}};
    if (info) slots[1] = info->data;
    slots[2] = slot(blob, 2);
    if (seal) slots[3] = seal->data;
    slots[5] = slot(blob, 5);
    slots[7] = slot(blob, 7);
    if (!slots[2].data) return false;
    if (target->entitlements_xml.size && (special != 7 || !slots[5].data || !slots[7].data ||
        !equal((CsBytes){slots[5].data + 8, slots[5].size - 8}, target->entitlements_xml)))
        return false;
    for (size_t j = 1; j <= special; ++j) {
        uint8_t digest[32] = {0};
        if (slots[j].size) cs_sha256(slots[j], digest);
        if (memcmp(cd.data + hash - j * 32, digest, 32)) return false;
    }
    for (size_t j = 0; j < pages; ++j) {
        uint8_t digest[32];
        size_t start = j * o->page_size, n = offset - start;
        if (n > o->page_size) n = o->page_size;
        cs_sha256((CsBytes){file.data + start, n}, digest);
        if (memcmp(cd.data + hash + j * 32, digest, 32)) return false;
    }
    cs_sha256(cd, cdhash);
    return true;
}

static void check_seal(const AbBundle *bundle, size_t index) {
    char *xml = xml_text(lookup(bundle, seals[index]));
    CHECK(xml && strstr(xml, "<key>files2</key>") && strstr(xml, "<key>rules2</key>"));
    if (!xml) return;
    size_t prefix = index ? strlen(seals[index]) - strlen(SEAL) : 0;
    for (size_t i = 0; i < bundle->count; ++i) {
        const AbFile *f = bundle->files + i;
        if (strncmp(f->path, seals[index], prefix) || !strcmp(f->path, plists[index]) ||
            !strcmp(f->path, executables[index]) || !strcmp(f->path, seals[index])) continue;
        const char *name = f->path + prefix;
        if (!strcmp(name, "PkgInfo")) continue;
        if (f->mode == (AB_SYMLINK | 0777)) {
            CHECK(strstr(xml, "<key>Alias.txt</key>") && field(xml, "symlink", "Readme.txt"));
            continue;
        }
        if (!strcmp(name, "A&B.txt")) name = "A&amp;B.txt";
        uint8_t digest[32];
        cs_sha256(f->data, digest);
        bool matches = sealed(xml, name, "hash2", digest, sizeof(digest));
        if (!matches) fprintf(stderr, "missing or incorrect seal for %s in %s\n", name, seals[index]);
        CHECK(matches);
    }
    if (!index) {
        CHECK(strstr(xml, "<key>optional</key><true/>"));
        CHECK(!strstr(xml, "<key>A&B.txt</key>"));
        const char *v2 = strstr(xml, "<key>files2</key>");
        const char *pkg = strstr(xml, "<key>PkgInfo</key>");
        CHECK(v2 && pkg && pkg < v2 && !strstr(v2, "<key>PkgInfo</key>"));
        CHECK(v2 && !strstr(v2, "<key>Info.plist</key>"));
        CHECK(!strstr(xml, "<key>Sample</key>"));
        CHECK(!strstr(xml, "<key>" SEAL "</key>"));
    }
    free(xml);
}

static void check_bundle(const AbOptions *o) {
    AbBundle bundle = {0};
    CHECK(success(ab_build(o, &bundle), "build"));
    if (!bundle.files) return;
    CHECK(!strcmp(bundle.name, o->name));
    CHECK(bundle.count == o->resource_count + 11);
    const AbFile *pkg = lookup(&bundle, "PkgInfo");
    CHECK(pkg && equal(pkg->data, (CsBytes)CONTENT("APPL????")));
    const AbFile *dylib = lookup(&bundle, EXTRA);
    CHECK(dylib && cs_verify_macho(dylib->data, (CsBytes){0}, NULL) == CS_OK);
    uint8_t hashes[4][32] = {{0}};
    static const char *const types[] = {"APPL", "FMWK", NULL, "XPC!"};
    for (size_t i = 0; i < 4; ++i) {
        CHECK(verify_target(&bundle, o, i, hashes[i]));
        if (!plists[i]) continue;
        char *info = xml_text(lookup(&bundle, plists[i]));
        CHECK(info && field(info, "CFBundleIdentifier", o->targets[i].identifier));
        CHECK(info && field(info, "CFBundleExecutable", o->targets[i].executable));
        CHECK(info && field(info, "CFBundlePackageType", types[i]));
        CHECK(info && field(info, "MinimumOSVersion", o->minimum_os));
        free(info);
        check_seal(&bundle, i);
    }
    for (size_t i = 0; i < o->resource_count; ++i) {
        const AbFile *src = o->resources + i, *f = lookup(&bundle, src->path);
        CHECK(f && equal(src->data, f->data));
        CHECK(f && (f->mode ? f->mode : 0644) == (src->mode ? src->mode : 0644));
    }
    check_ipa(&bundle, AB_STORE);
    check_ipa(&bundle, AB_DEFLATE);

    /* Only the nested framework and its containing app should change. */
    AbFile modified[sizeof(resources) / sizeof(*resources)];
    memcpy(modified, resources, sizeof(resources));
    modified[5].data = (CsBytes)CONTENT("another tint");
    AbOptions changed = *o;
    changed.resources = modified;
    AbBundle rebuilt = {0};
    CHECK(success(ab_build(&changed, &rebuilt), "rebuild"));
    if (rebuilt.files) {
        for (size_t i = 0; i < 4; ++i) {
            uint8_t digest[32] = {0};
            CHECK(verify_target(&rebuilt, &changed, i, digest));
            CHECK((memcmp(digest, hashes[i], 32) != 0) == (i < 2));
        }
        check_seal(&rebuilt, 0);
        check_seal(&rebuilt, 1);
        ab_free(&rebuilt);
    }
    ab_free(&bundle);
}

static void check_order_and_depth(AbOptions o) {
    AbTarget targets[4] = {o.targets[0], o.targets[3], o.targets[2], o.targets[1]};
    targets[0].entitlements_xml = (CsBytes){0};
    targets[1].info_plist = (CsBytes)CONTENT(
        "<plist version=\"1.0\"><dict><key>CFBundleExecutable</key><string>Action</string>"
        "<key>CFBundleIdentifier</key><string>org.example.sample.action</string>"
        "<key>CFBundlePackageType</key><string>XPC!</string></dict></plist>");
    targets[3].path = ACTION "/" SHARED;
    AbFile extra[] = {
        {ACTION "/" SHARED "/extra", CONTENT("nested"), 0644},
        {"Base.lproj/Title.strings", CONTENT("value"), 0644},
        {"fr.lproj/locversion.plist", CONTENT("omitted"), 0644},
        {"fr.lproj/empty", {NULL, 0}, 0644},
        {"fr.lproj/link", CONTENT("empty"), AB_SYMLINK | 0777}
    };
    o.targets = targets;
    o.resources = extra;
    o.resource_count = sizeof(extra) / sizeof(extra[0]);
    o.page_size = 4096;
    o.simulator = false;
    AbBundle first = {0}, second = {0};
    CHECK(success(ab_build(&o, &first), "nested"));
    if (!first.files) return;
    const AbFile *plist = lookup(&first, ACTION "/Info.plist");
    CHECK(plist && equal(plist->data, targets[1].info_plist));
    char *xml = xml_text(lookup(&first, SEAL));
    CHECK(xml && !strstr(xml, "<key>fr.lproj/locversion.plist</key>"));
    CHECK(xml && strstr(xml, "<key>fr.lproj/empty</key>"));
    CHECK(xml && strstr(xml, "<key>" ACTION "/" SHARED "/" SEAL "</key>"));
    free(xml);
    xml = xml_text(lookup(&first, ACTION "/" SEAL));
    CHECK(xml && strstr(xml, "<key>" SHARED "/Shared</key>"));
    free(xml);
    xml = xml_text(lookup(&first, "Info.plist"));
    CHECK(xml && strstr(xml, "<string>iPhoneOS</string>"));
    free(xml);
    AbTarget tmp = targets[3];
    targets[3] = targets[1];
    targets[1] = tmp;
    AbFile resource = extra[4];
    extra[4] = extra[0];
    extra[0] = resource;
    CHECK(success(ab_build(&o, &second), "reorder"));
    CHECK(first.count == second.count);
    for (size_t i = 0; i < first.count; ++i) {
        const AbFile *a = first.files + i, *b = lookup(&second, a->path);
        CHECK(b && equal(a->data, b->data));
    }
    check_ipa(&first, AB_STORE);
    check_ipa(&second, AB_DEFLATE);
    ab_free(&second);
    ab_free(&first);
}

static void reject_resources(AbOptions o, const AbFile *files, size_t n, AbStatus expected) {
    o.resources = files;
    o.resource_count = n;
    AbBundle bundle = {0};
    AbStatus status = ab_build(&o, &bundle);
    CHECK(status == expected);
    if (status != expected)
        fprintf(stderr, "expected %s for %s, got %s\n", ab_status_string(expected),
                n ? files[0].path : o.name, ab_status_string(status));
    if (status == AB_OK) ab_free(&bundle);
}

static void check_rejections(AbOptions o) {
    static const char *const invalid[] = {
        "/absolute", "../escape", "sub/../name", "a//b", "a/./b", "a\\b", "a\nb"
    };
    AbFile files[] = {{"file", CONTENT("data"), 0644}, {"file", CONTENT("other"), 0644}};
    reject_resources(o, files, 2, AB_DUPLICATE);
    files[1].path = "FILE";
    reject_resources(o, files, 2, AB_DUPLICATE);
    files[1].path = "file/sub";
    reject_resources(o, files, 2, AB_BAD_PATH);
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
        files[0].path = invalid[i];
        reject_resources(o, files, 1, AB_BAD_PATH);
    }
    files[0].path = "Contents/file";
    reject_resources(o, files, 1, AB_BAD_PATH);
    files[0].path = SHARED "/Resources/tint.dat";
    reject_resources(o, files, 1, AB_BAD_PATH);
    files[0].path = ACTION "/_CodeSignature/stale";
    reject_resources(o, files, 1, AB_BAD_PATH);
    files[0].path = "Info.plist";
    reject_resources(o, files, 1, AB_DUPLICATE);
    files[0].path = SHARED "/Shared";
    reject_resources(o, files, 1, AB_DUPLICATE);
    files[0] = (AbFile){"link", CONTENT("../outside"), AB_SYMLINK | 0777};
    reject_resources(o, files, 1, AB_BAD_PATH);
    files[0].data = (CsBytes)CONTENT("/absolute");
    reject_resources(o, files, 1, AB_BAD_PATH);
    o.name = "../Sample.app";
    reject_resources(o, NULL, 0, AB_BAD_PATH);
}

static CsBytes read_binary(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return (CsBytes){0};
    long n = fseek(f, 0, SEEK_END) ? -1 : ftell(f);
    uint8_t *data = NULL;
    if (n > 0 && !fseek(f, 0, SEEK_SET)) {
        data = malloc((size_t)n);
        if (data && fread(data, 1, (size_t)n, f) != (size_t)n) {
            free(data);
            data = NULL;
        }
    }
    fclose(f);
    return (CsBytes){data, data ? (size_t)n : 0};
}

static bool write_ipa(const AbBundle *bundle, const char *parent, AbMethod method) {
    const char *filename = method == AB_STORE ? "store.ipa" : "deflate.ipa";
    uint8_t *data = NULL;
    size_t length = 0;
    if (!success(ab_ipa(bundle, method, &data, &length), "encode")) return false;
    size_t size = strlen(parent) + strlen(filename) + 2;
    char *path = malloc(size);
    if (path) snprintf(path, size, "%s/%s", parent, filename);
    FILE *f = path ? fopen(path, "wbx") : NULL;
    bool ok = f && fwrite(data, 1, length, f) == length;
    if (f && fclose(f)) ok = false;
    if (ok) printf("%s %zu bytes\n", path, length);
    else fprintf(stderr, "cannot write %s\n", filename);
    free(path);
    free(data);
    return ok;
}

static int run_files(char **argv, bool simulator) {
    CsBytes input[4] = {{0}};
    bool ok = true;
    for (size_t i = 0; i < 4; ++i) {
        input[i] = read_binary(argv[2 + i]);
        if (!input[i].data) {
            fprintf(stderr, "cannot read %s\n", argv[2 + i]);
            ok = false;
            break;
        }
    }
    if (ok) {
        AbTarget targets[4];
        AbOptions options = configure(targets, input);
        options.simulator = simulator;
        AbBundle bundle = {0};
        ok = success(ab_build(&options, &bundle), "build");
        if (ok) {
            ok = success(ab_write(&bundle, argv[1]), "write app") &&
                 write_ipa(&bundle, argv[1], AB_STORE) && write_ipa(&bundle, argv[1], AB_DEFLATE);
            ab_free(&bundle);
        }
    }
    for (size_t i = 0; i < 4; ++i) free((void *)input[i].data);
    return ok ? 0 : 1;
}

int main(int argc, char **argv) {
    if (argc == 6) return run_files(argv, true);
    if (argc == 7 && !strcmp(argv[1], "--device")) return run_files(argv + 1, false);
    if (argc != 1) {
        fprintf(stderr, "usage: %s [--device] PARENT MAIN FRAMEWORK DYLIB EXTENSION\n", argv[0]);
        return 2;
    }
    static uint8_t images[4][IMAGE_SIZE];
    CsBytes inputs[4];
    for (unsigned i = 0; i < 4; ++i) inputs[i] = make_image(images[i], i);
    AbTarget targets[4];
    AbOptions o = configure(targets, inputs);
    targets[0].entitlements_xml = (CsBytes)CONTENT(
        "<plist version=\"1.0\"><dict><key>org.example.feature</key><true/></dict></plist>");
    check_bundle(&o);
    check_order_and_depth(o);
    check_rejections(o);
    printf("%u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
