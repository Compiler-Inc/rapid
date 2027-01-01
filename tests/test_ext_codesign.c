#include "../linker/codesign.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const char xml[] =
    "<plist version=\"1.0\"><dict><key>org.example.feature</key><true/></dict></plist>";
static const uint8_t der[] = {
    0x70, 0x1f, 0x02, 0x01, 0x01, 0xb0, 0x1a, 0x30, 0x18, 0x0c, 0x13,
    'o', 'r', 'g', '.', 'e', 'x', 'a', 'm', 'p', 'l', 'e', '.', 'f', 'e', 'a',
    't', 'u', 'r', 'e', 0x01, 0x01, 0xff
};
static const uint8_t empty_requirements[] = {
    0xfa, 0xde, 0x0c, 0x01, 0, 0, 0, 12, 0, 0, 0, 0
};
static unsigned checks, failures;

#define CHECK(expr) do { \
    checks++; \
    if (!(expr)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
        failures++; \
    } \
} while (0)

static CsBytes bytes(const void *p, size_t n) {
    return (CsBytes){p, n};
}

static CsBytes string_bytes(const char *s) {
    return bytes(s, strlen(s));
}

static bool equal(CsBytes a, CsBytes b) {
    return a.size == b.size && (!a.size || (a.data && b.data && !memcmp(a.data, b.data, a.size)));
}

static CsOptions options(void) {
    return (CsOptions){.identifier = "org.example.fixture", .entitlements_xml = string_bytes(xml)};
}

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void put32(uint8_t *p, uint32_t v) {
    for (unsigned i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (i * 8));
}

static void put64(uint8_t *p, uint64_t v) {
    put32(p, (uint32_t)v);
    put32(p + 4, (uint32_t)(v >> 32));
}

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0];
}

static void check_sha(CsBytes data, const char *expected) {
    static const char hex[] = "0123456789abcdef";
    uint8_t digest[32];
    char actual[65] = {0};
    cs_sha256(data, digest);
    for (size_t i = 0; i < sizeof(digest); i++) {
        actual[2 * i] = hex[digest[i] >> 4];
        actual[2 * i + 1] = hex[digest[i] & 15];
    }
    CHECK(!strcmp(actual, expected));
}

static void check_entitlements(void) {
    static const char nested[] =
        "<dict><key>task-list</key><array><string>abc</string><integer>42</integer><false/></array>"
        "<key>enabled</key><true/><key>topic</key><string>code &amp; data</string>"
        "<key>dictionary</key><dict><key>inner</key><true/></dict></dict>";
    static const uint8_t expected[] = {
        0x70, 0x5f, 0x02, 0x01, 0x01, 0xb0, 0x5a, 0x30, 0x1a, 0x0c, 0x0a, 0x64, 0x69, 0x63,
        0x74, 0x69, 0x6f, 0x6e, 0x61, 0x72, 0x79, 0xb0, 0x0c, 0x30, 0x0a, 0x0c, 0x05, 0x69,
        0x6e, 0x6e, 0x65, 0x72, 0x01, 0x01, 0xff, 0x30, 0x0c, 0x0c, 0x07, 0x65, 0x6e, 0x61,
        0x62, 0x6c, 0x65, 0x64, 0x01, 0x01, 0xff, 0x30, 0x18, 0x0c, 0x09, 0x74, 0x61, 0x73,
        0x6b, 0x2d, 0x6c, 0x69, 0x73, 0x74, 0x30, 0x0b, 0x0c, 0x03, 0x61, 0x62, 0x63, 0x02,
        0x01, 0x2a, 0x01, 0x01, 0x00, 0x30, 0x14, 0x0c, 0x05, 0x74, 0x6f, 0x70, 0x69, 0x63,
        0x0c, 0x0b, 0x63, 0x6f, 0x64, 0x65, 0x20, 0x26, 0x20, 0x64, 0x61, 0x74, 0x61
    };
    static const char limits[] =
        "<?xml version='1.0'?><!DOCTYPE plist><plist><!--bounds--><dict><key>k</key><array>"
        "<string>&#x1f340;&#233;</string><integer>-9223372036854775808</integer>"
        "<integer>9223372036854775807</integer><integer>-129</integer><integer>-128</integer>"
        "<integer>127</integer><integer>128</integer><data>AAH/</data></array></dict></plist>";
    static const uint8_t boundary_der[] = {
        0x70, 0x3b, 0x02, 0x01, 0x01, 0xb0, 0x36, 0x30, 0x34, 0x0c, 0x01, 0x6b, 0x30, 0x2f,
        0x0c, 0x06, 0xf0, 0x9f, 0x8d, 0x80, 0xc3, 0xa9, 0x02, 0x08, 0x80, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x02, 0x08, 0x7f, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0x02, 0x02, 0xff, 0x7f, 0x02, 0x01, 0x80, 0x02, 0x01, 0x7f, 0x02, 0x02, 0x00, 0x80,
        0x04, 0x03, 0x00, 0x01, 0xff
    };
    uint8_t *p = NULL;
    size_t n = 0;
    CHECK(cs_entitlements_der(string_bytes(nested), &p, &n) == CS_OK);
    CHECK(equal(bytes(p, n), bytes(expected, sizeof(expected))));
    free(p);
    CHECK(cs_entitlements_der(string_bytes(limits), &p, &n) == CS_OK);
    CHECK(equal(bytes(p, n), bytes(boundary_der, sizeof(boundary_der))));
    free(p);

    /* A 256-byte string forces long-form lengths at every enclosing level. */
    static const uint8_t prefix[] = {
        0x70, 0x82, 0x01, 0x12, 0x02, 0x01, 0x01, 0xb0, 0x82, 0x01, 0x0b, 0x30, 0x82, 0x01,
        0x07, 0x0c, 0x01, 0x6b, 0x0c, 0x82, 0x01, 0x00
    };
    char long_xml[320];
    int len = snprintf(long_xml, sizeof(long_xml), "<dict><key>k</key><string>%0256d</string></dict>", 0);
    CHECK(len > 0 && (size_t)len < sizeof(long_xml));
    CHECK(cs_entitlements_der(string_bytes(long_xml), &p, &n) == CS_OK);
    CHECK(p && n == sizeof(prefix) + 256 && !memcmp(p, prefix, sizeof(prefix)) &&
          !memcmp(p + sizeof(prefix), strchr(long_xml, '0'), 256));
    free(p);

    static const char *const bad[] = {
        "<dict><key>a</key><true/><key>&#97;</key><false/></dict>",
        "<dict><key>k</key><integer>-9223372036854775809</integer></dict>",
        "<dict><key>k</key><integer>9223372036854775808</integer></dict>",
        "<dict><key>\xc0\x80</key><true/></dict>",
        "<dict><key>k</key><string>&#xd800;</string></dict>",
        "<dict><key>k</key><string>&unknown;</string></dict>",
        "<dict><key>k</key><data>AB==</data></dict>",
        "<!DOCTYPE plist [<!ENTITY k 'v'>]><plist><dict/></plist>"
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++) {
        n = 1;
        CHECK(cs_entitlements_der(string_bytes(bad[i]), &p, &n) == CS_BAD_ENTITLEMENTS);
        CHECK(!p && !n);
        free(p);
    }
}

static void check_vectors(void) {
    check_entitlements();
    check_sha((CsBytes){0}, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    check_sha(string_bytes("abc"), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    check_sha(string_bytes("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
              "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    uint8_t *large = malloc(1000000);
    CHECK(large);
    if (large) {
        memset(large, 'a', 1000000);
        check_sha(bytes(large, 1000000),
                  "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
        free(large);
    }
    uint8_t *p = NULL;
    size_t n = 0;
    CHECK(cs_entitlements_der(string_bytes(xml), &p, &n) == CS_OK);
    CHECK(equal(bytes(p, n), bytes(der, sizeof(der))));
    free(p);

    const char *bad[] = {"<dict><key>missing value</key></dict>", "<plist><dict>", "not a plist"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++) {
        p = NULL;
        n = 17;
        CHECK(cs_entitlements_der(string_bytes(bad[i]), &p, &n) != CS_OK);
        CHECK(!p && !n);
        free(p);
    }
}

/* Decode the index separately from the verifier so a writer/reader mismatch
 * cannot be hidden by the two routines sharing the same offset convention. */
static CsBytes slot(CsBytes blob, uint32_t type) {
    CsBytes none = {0};
    if (!blob.data || blob.size < 12 || be32(blob.data) != UINT32_C(0xfade0cc0)) return none;
    size_t total = be32(blob.data + 4), count = be32(blob.data + 8);
    if (total < 12 || total > blob.size || count > (total - 12) / 8) return none;
    for (size_t i = 0; i < count; i++) {
        const uint8_t *item = blob.data + 12 + 8 * i;
        if (be32(item) != type) continue;
        size_t off = be32(item + 4);
        if (off < 12 + count * 8 || off > total - 8) return none;
        size_t n = be32(blob.data + off + 4);
        if (n < 8 || n > total - off) return none;
        return bytes(blob.data + off, n);
    }
    return none;
}

static void check_directory(CsBytes code, CsBytes blob, const CsOptions *o, const CsInfo *info) {
    CsBytes cd = slot(blob, 0), req = slot(blob, 2), text = slot(blob, 5), binary = slot(blob, 7);
    CHECK(equal(req, bytes(empty_requirements, sizeof(empty_requirements))));
    CHECK(text.data && be32(text.data) == UINT32_C(0xfade7171) &&
          equal(bytes(text.data + 8, text.size - 8), string_bytes(xml)));
    CHECK(binary.data && be32(binary.data) == UINT32_C(0xfade7172) &&
          equal(bytes(binary.data + 8, binary.size - 8), bytes(der, sizeof(der))));
    CHECK(cd.size >= 88 && be32(cd.data) == UINT32_C(0xfade0c02));
    if (cd.size < 88) return;
    const uint8_t *d = cd.data;
    const size_t page = o->page_size ? o->page_size : 16384;
    const size_t pages = (code.size + page - 1) / page;
    CHECK(be32(d + 8) == (o->version ? o->version : 0x20400));
    CHECK((be32(d + 12) & 2) && (info->flags & 2));
    CHECK(be32(d + 24) == 7 && info->special_count == 7);
    CHECK(be32(d + 28) == pages && info->page_count == pages);
    CHECK(be32(d + 32) == code.size && d[36] == 32 && d[37] == 2);
    CHECK(d[39] == (page == 4096 ? 12 : 14) && info->page_size == page);
    size_t id = be32(d + 20), off = be32(d + 16);
    CHECK(id <= cd.size && strlen(o->identifier) < cd.size - id &&
          !strcmp((const char *)d + id, o->identifier));
    CHECK(info->identifier && !strcmp(info->identifier, o->identifier));
    CHECK(info->version == be32(d + 8));
    uint8_t hash[32];
    cs_sha256(cd, hash);
    CHECK(!memcmp(hash, info->directory_hash, sizeof(hash)));
    CHECK(off >= 7 * 32 && off <= cd.size && pages <= (cd.size - off) / 32);
    if (off < 7 * 32 || off > cd.size || pages > (cd.size - off) / 32) return;
    CsBytes special[8] = {{0}, o->info_plist, req, {0}, {0}, text, {0}, binary};
    for (size_t i = 1; i <= 7; i++) {
        memset(hash, 0, sizeof(hash));
        if (special[i].size) cs_sha256(special[i], hash);
        CHECK(!memcmp(d + off - i * 32, hash, sizeof(hash)));
    }
    for (size_t i = 0; i < pages; i++) {
        size_t n = code.size - i * page;
        cs_sha256(bytes(code.data + i * page, n < page ? n : page), hash);
        CHECK(!memcmp(d + off + i * 32, hash, sizeof(hash)));
    }
}

/* Linker-generated signatures can contain only a CodeDirectory followed
 * by unused space reserved by LC_CODE_SIGNATURE. */
static void check_linker_directory(void) {
    uint8_t blob[160] = {
        0xfa, 0xde, 0x0c, 0xc0, 0, 0, 0, 144, 0, 0, 0, 1,
        0, 0, 0, 0, 0, 0, 0, 20,
        0xfa, 0xde, 0x0c, 2, 0, 0, 0, 124, 0, 2, 4, 0, 0, 2, 0, 2,
        0, 0, 0, 92, 0, 0, 0, 88, 0, 0, 0, 0, 0, 0, 0, 1,
        0, 0, 0, 3, 32, 2, 0, 12
    };
    CsBytes code = string_bytes("abc"), none = {0}, signature = bytes(blob, sizeof(blob));
    memcpy(blob + 108, "abc", 4);
    cs_sha256(code, blob + 112);
    CsInfo info;
    CHECK(cs_verify_superblob(code, signature, none, &info) == CS_OK);
    CHECK(info.flags == 0x20002 && info.special_count == 0 && info.signature_size == 160);
    CHECK(!info.requirements.size && !info.entitlements_xml.size && !info.entitlements_der.size);
    blob[159] = 1;
    CHECK(cs_verify_superblob(code, signature, none, &info) == CS_BAD_SIGNATURE);
    CHECK(info.identifier == NULL && info.page_count == 0);
    blob[159] = 0;
    for (size_t n = 0; n < 144; ++n)
        CHECK(cs_verify_superblob(code, bytes(blob, n), none, NULL) != CS_OK);
    blob[59] = 32;
    CHECK(cs_verify_superblob(code, signature, none, NULL) == CS_UNSUPPORTED);
}

static void check_blobs(void) {
    static uint8_t code[16385];
    for (size_t i = 0; i < sizeof(code); i++) code[i] = (uint8_t)(37 * i + 11);
    CsOptions o = options();
    o.info_plist = string_bytes("<plist><dict/></plist>");
    CsInfo info;
    uint8_t *p = NULL;
    size_t n = 0;
    for (unsigned k = 0; k < 4; k++) {
        o.page_size = k & 1 ? 4096 : 16384;
        o.version = k & 2 ? 0x20500 : 0x20400;
        CsBytes data = bytes(code, sizeof(code) - (k >= 2));
        CHECK(cs_build_superblob(data, &o, &p, &n) == CS_OK);
        if (!p) continue;
        CsBytes blob = bytes(p, n);
        CsStatus result = cs_verify_superblob(data, blob, o.info_plist, &info);
        CHECK(result == CS_OK);
        if (result == CS_OK) check_directory(data, blob, &o, &info);
        code[data.size - 1] ^= 1;
        CHECK(cs_verify_superblob(data, blob, o.info_plist, &info) == CS_PAGE_MISMATCH);
        code[data.size - 1] ^= 1;
        CHECK(cs_verify_superblob(data, blob, string_bytes("wrong"), &info) == CS_SLOT_MISMATCH);
        CsBytes cd = slot(blob, 0);
        if (cd.size >= 20 && be32(cd.data + 16) <= cd.size && be32(cd.data + 16) >= 7 * 32) {
            for (size_t j = 2; j <= 7; j += j == 2 ? 3 : 2) {
                size_t at = (size_t)(cd.data - p) + be32(cd.data + 16) - j * 32;
                p[at] ^= 1;
                CHECK(cs_verify_superblob(data, blob, o.info_plist, &info) == CS_SLOT_MISMATCH);
                p[at] ^= 1;
            }
        }
        CHECK(cs_verify_superblob(data, bytes(p, 11), o.info_plist, &info) != CS_OK);
        if (n >= 20) {
            memset(p + 16, 0xff, 4);
            CHECK(cs_verify_superblob(data, blob, o.info_plist, &info) != CS_OK);
        }
        free(p);
        p = NULL;
    }
    o.page_size = 8192;
    CHECK(cs_build_superblob(bytes(code, sizeof(code)), &o, &p, &n) != CS_OK && !p && !n);
    o.page_size = 4096;
    o.requirements = string_bytes("bad");
    CHECK(cs_build_superblob(bytes(code, sizeof(code)), &o, &p, &n) != CS_OK && !p && !n);
}

/* Reuse the independently hashed full pages across boundary cases. A
 * distinct tag per 4 KiB also exposes swapped or repeated page digests. */
static void check_page_boundaries(void) {
    enum { boundary = 4 * 1024 * 1024 };
    uint8_t *storage = malloc(boundary + 2);
    uint8_t *hashes = malloc((boundary / 4096) * 32);
    CHECK(storage && hashes);
    if (!storage || !hashes) {
        free(storage);
        free(hashes);
        return;
    }
    uint8_t *data = storage + 1; /* unaligned input */
    memset(data, 0xa5, boundary + 1);
    for (size_t i = 0; i < boundary; i += 4096) put32(data + i, (uint32_t)i);

    CsOptions o = options();
    for (uint32_t page = 4096; page <= 16384; page *= 4) {
        o.page_size = page;
        for (size_t i = 0; i < boundary / page; ++i)
            cs_sha256(bytes(data + i * page, page), hashes + 32 * i);
        const size_t sizes[] = {3 * page + 1, boundary - 1, boundary, boundary + 1};
        for (size_t i = 0; i < sizeof(sizes) / sizeof(*sizes); ++i) {
            CsBytes code = bytes(data, sizes[i]);
            size_t full = code.size / page, tail = code.size % page;
            size_t pages = full + (tail != 0);
            uint8_t *out = NULL;
            size_t length = 0;
            CHECK(cs_build_superblob(code, &o, &out, &length) == CS_OK && out);
            if (!out) continue;
            CsBytes blob = bytes(out, length);
            CsInfo info = {0};
            CHECK(cs_verify_superblob(code, blob, o.info_plist, &info) == CS_OK);
            CHECK(info.page_size == page && info.page_count == pages);
            CHECK(equal(info.requirements, bytes(empty_requirements, sizeof(empty_requirements))));
            CHECK(equal(info.entitlements_der, bytes(der, sizeof(der))));
            CsBytes cd = slot(blob, 0);
            uint8_t digest[32];
            cs_sha256(cd, digest);
            CHECK(!memcmp(digest, info.directory_hash, sizeof(digest)));
            size_t off = cd.size >= 20 ? be32(cd.data + 16) : SIZE_MAX;
            CHECK(off <= cd.size && cd.size - off == pages * 32);
            if (off <= cd.size && cd.size - off == pages * 32) {
                CHECK(!memcmp(cd.data + off, hashes, 32 * full));
                if (tail) {
                    cs_sha256(bytes(data + full * page, tail), digest);
                    CHECK(!memcmp(cd.data + off + full * 32, digest, sizeof(digest)));
                }
            }
            if (code.size == boundary + 1) {
                /* Whole SuperBlob from the sequential implementation. */
                check_sha(blob, page == 4096
                    ? "d72b11814cbeb1145edb9a7abe5dd3f7a3f15de84f531426cbc2bbf46c11f231"
                    : "f206be25848a0d6f5bdaea3d6f5686fbdf2d3a5aaf2bdc568bbcc7701e3be945");
                uint8_t *repeat = NULL;
                size_t repeated_size = 0;
                CHECK(cs_build_superblob(code, &o, &repeat, &repeated_size) == CS_OK);
                CHECK(equal(blob, bytes(repeat, repeated_size)));
                free(repeat);
                const size_t changed[] = {0, (full / 2) * page + 17, code.size - 1};
                for (size_t j = 0; j < sizeof(changed) / sizeof(*changed); ++j) {
                    data[changed[j]] ^= 1;
                    CHECK(cs_verify_superblob(code, blob, o.info_plist, NULL) == CS_PAGE_MISMATCH);
                    data[changed[j]] ^= 1;
                }
            }
            free(out);
        }
    }
    free(hashes);
    free(storage);
}

static void check_explicit_slots(void) {
    /* One designated requirement with a true expression. */
    static const uint8_t requirements[] = {
        0xfa, 0xde, 0x0c, 1, 0, 0, 0, 36, 0, 0, 0, 1,
        0, 0, 0, 3, 0, 0, 0, 20,
        0xfa, 0xde, 0x0c, 0, 0, 0, 0, 16, 0, 0, 0, 1, 0, 0, 0, 1
    };
    CsOptions o = {.identifier = "org.example.fixture"};
    CsBytes code = string_bytes("code"), none = {0};
    uint8_t *p = NULL;
    size_t n = 0;
    CsInfo info;
    CHECK(cs_build_superblob(code, &o, &p, &n) == CS_OK);
    if (p) {
        CsBytes blob = bytes(p, n);
        CHECK(cs_verify_superblob(code, blob, none, &info) == CS_OK &&
              info.page_count == 1 && info.special_count == 2);
        CHECK(!slot(blob, 5).size && !slot(blob, 7).size);
        CHECK(equal(slot(blob, 2), bytes(empty_requirements, sizeof(empty_requirements))));
        if (n >= 28 && be32(p + 8) >= 2) {
            uint8_t original[8];
            memcpy(original, p + 20, 8);
            memcpy(p + 20, p + 12, 4); /* duplicate slot type */
            CHECK(cs_verify_superblob(code, blob, none, &info) != CS_OK);
            memcpy(p + 20, original, 8);
            memcpy(p + 24, p + 16, 4); /* two slots sharing one byte range */
            CHECK(cs_verify_superblob(code, blob, none, &info) != CS_OK);
        }
        free(p);
        p = NULL;
    }

    o.requirements = bytes(requirements, sizeof(requirements));
    o.entitlements_der = bytes(der, sizeof(der));
    o.info_plist = string_bytes("<plist><dict/></plist>");
    CHECK(cs_build_superblob(code, &o, &p, &n) == CS_OK);
    if (p) {
        CsBytes blob = bytes(p, n);
        CHECK(equal(slot(blob, 2), o.requirements));
        CHECK(!slot(blob, 5).size && slot(blob, 7).size == sizeof(der) + 8);
        CHECK(cs_verify_superblob(code, blob, o.info_plist, &info) == CS_OK &&
              info.special_count == 7 && !info.entitlements_xml.size &&
              equal(info.entitlements_der, o.entitlements_der));
        CHECK(cs_verify_superblob(code, blob, none, &info) != CS_OK);
        CHECK(cs_verify_superblob(code, blob, string_bytes("other"), &info) == CS_SLOT_MISMATCH);
        free(p);
        p = NULL;
    }
    uint8_t short_req[sizeof(requirements) - 4];
    memcpy(short_req, requirements, sizeof(short_req));
    short_req[7] = sizeof(short_req);
    short_req[27] = 12;
    o.requirements = bytes(short_req, sizeof(short_req));
    CHECK(cs_build_superblob(code, &o, &p, &n) == CS_BAD_REQUIREMENTS && !p && !n);
    o.requirements = bytes(requirements, sizeof(requirements));
    o.entitlements_der.size--;
    CHECK(cs_build_superblob(code, &o, &p, &n) == CS_BAD_ENTITLEMENTS && !p && !n);
    uint8_t differing[sizeof(der)];
    memcpy(differing, der, sizeof(der));
    differing[sizeof(der) - 1] = 0; /* valid DER with a false value */
    o.entitlements_der = bytes(differing, sizeof(differing));
    o.entitlements_xml = string_bytes(xml);
    CHECK(cs_build_superblob(code, &o, &p, &n) == CS_BAD_ENTITLEMENTS && !p && !n);
}

enum { TEXT = 32, SECTION = 104, LINKEDIT = 184, MAIN_CMD = 256, COMMAND_END = 280,
       BODY = 2048, LINK_OFFSET = 16384, IMAGE_SIZE = LINK_OFFSET + 384 };

static void build_image(uint8_t *p, size_t entry) {
    const uint64_t vm = UINT64_C(0x100000000);
    memset(p, 0, IMAGE_SIZE);
    put32(p, UINT32_C(0xfeedfacf));
    put32(p + 4, 0x0100000c);
    put32(p + 12, 2);
    put32(p + 16, 3);
    put32(p + 20, COMMAND_END - TEXT);
    put32(p + 24, 0x200085);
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
    put64(p + SECTION + 32, vm + entry);
    put64(p + SECTION + 40, 4);
    put32(p + SECTION + 48, (uint32_t)entry);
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
    put32(p + MAIN_CMD, UINT32_C(0x80000028));
    put32(p + MAIN_CMD + 4, 24);
    put64(p + MAIN_CMD + 8, entry);
    put32(p + entry, UINT32_C(0xd65f03c0));
    for (size_t i = LINK_OFFSET; i < IMAGE_SIZE; i++) p[i] = (uint8_t)i;
}

static void check_embedded_plist(void) {
    static const char plist[] = "<plist version=\"1.0\"><dict/></plist>";
    enum { PLIST_OFFSET = 4096, SECTION_SIZE = 80 };
    static uint8_t image[IMAGE_SIZE];
    build_image(image, BODY);
    /* Insert a second section into the existing text command. */
    memmove(image + LINKEDIT + SECTION_SIZE, image + LINKEDIT, COMMAND_END - LINKEDIT);
    uint8_t *section = image + LINKEDIT;
    memset(section, 0, SECTION_SIZE);
    memcpy(section, "__info_plist", 12);
    memcpy(section + 16, "__TEXT", 6);
    put64(section + 32, UINT64_C(0x100000000) + PLIST_OFFSET);
    put64(section + 40, sizeof(plist) - 1);
    put32(section + 48, PLIST_OFFSET);
    put32(image + TEXT + 4, 152 + SECTION_SIZE);
    put32(image + TEXT + 64, 2);
    put32(image + 20, COMMAND_END + SECTION_SIZE - TEXT);
    memcpy(image + PLIST_OFFSET, plist, sizeof(plist) - 1);

    CsOptions o = options();
    CsInfo info;
    uint8_t *p = NULL;
    size_t n = 0;
    CHECK(cs_sign_macho(bytes(image, sizeof(image)), &o, &p, &n) == CS_OK);
    if (!p) return;
    CsBytes signed_image = bytes(p, n);
    CsStatus status = cs_verify_macho(signed_image, (CsBytes){0}, &info);
    CHECK(status == CS_OK);
    if (status == CS_OK && info.signature_offset < n) {
        size_t off = info.signature_offset;
        o.info_plist = string_bytes(plist);
        check_directory(bytes(p, off), bytes(p + off, n - off), &o, &info);
    }
    free(p);
}

static void check_image(void) {
    static uint8_t image[IMAGE_SIZE], saved[IMAGE_SIZE];
    build_image(image, BODY);
    memcpy(saved, image, IMAGE_SIZE);
    CsBytes input = bytes(image, IMAGE_SIZE), none = {0};
    CsOptions o = options();
    CsInfo info;
    uint8_t *p = NULL;
    size_t n = 0;
    CHECK(cs_verify_macho(input, none, &info) == CS_UNSIGNED);
    CsStatus result = cs_sign_macho(input, &o, &p, &n);
    if (result != CS_OK) fprintf(stderr, "sign: %s\n", cs_status_string(result));
    CHECK(result == CS_OK && p && n > IMAGE_SIZE);
    CHECK(!memcmp(saved, image, IMAGE_SIZE));
    if (p && n > IMAGE_SIZE) {
        CHECK(le32(p + 16) == 4 && le32(p + 20) == COMMAND_END - TEXT + 16);
        CHECK(le32(p + COMMAND_END) == 0x1d && le32(p + COMMAND_END + 4) == 16);
        CHECK(!memcmp(image + TEXT, p + TEXT, LINKEDIT - TEXT));
        CHECK(!memcmp(image + LINKEDIT + 24, p + LINKEDIT + 24, 8));
        CHECK(!memcmp(image + MAIN_CMD, p + MAIN_CMD, 24));
        CHECK(!memcmp(image + BODY, p + BODY, IMAGE_SIZE - BODY));
        CHECK(le32(p + LINKEDIT + 48) == n - LINK_OFFSET);
        result = cs_verify_macho(bytes(p, n), none, &info);
        CHECK(result == CS_OK);
        if (result == CS_OK) {
            size_t off = le32(p + COMMAND_END + 8);
            CHECK(off == info.signature_offset && off >= IMAGE_SIZE && !(off & 15));
            CHECK(le32(p + COMMAND_END + 12) == n - off && info.signature_size == n - off);
            if (off < n) check_directory(bytes(p, off), bytes(p + off, n - off), &o, &info);
        }
        p[BODY] ^= 1;
        CHECK(cs_verify_macho(bytes(p, n), none, &info) == CS_PAGE_MISMATCH);
        p[BODY] ^= 1;
        CHECK(cs_verify_macho(bytes(p, n - 1), none, &info) != CS_OK);
        uint8_t *again = NULL;
        size_t size = 0;
        o.page_size = 4096;
        o.version = 0x20500;
        CHECK(cs_sign_macho(bytes(p, n), &o, &again, &size) == CS_OK && again);
        if (again && size > IMAGE_SIZE) {
            CHECK(le32(again + 16) == 4);
            CHECK(le32(again + COMMAND_END + 8) == le32(p + COMMAND_END + 8));
            CHECK(cs_verify_macho(bytes(again, size), none, &info) == CS_OK &&
                  info.page_size == 4096 && info.version == 0x20500);
        }
        free(again);
    }
    free(p);
    p = NULL;
    build_image(image, COMMAND_END + 8);
    CHECK(cs_sign_macho(input, &o, &p, &n) == CS_NO_HEADER_SPACE && !p && !n);
    build_image(image, BODY);
    put64(image + SECTION + 32, UINT64_MAX - 1);
    CHECK(cs_sign_macho(input, &o, &p, &n) == CS_BAD_MACHO && !p && !n);
    put32(image + SECTION + 64, 1);
    CHECK(cs_sign_macho(input, &o, &p, &n) == CS_BAD_MACHO && !p && !n);
    build_image(image, BODY);
    put32(image + MAIN_CMD, 0x2c);
    put32(image + MAIN_CMD + 16, 1);
    CHECK(cs_sign_macho(input, &o, &p, &n) == CS_UNSUPPORTED && !p && !n);
    build_image(image, BODY);
    put32(image + TEXT + 4, 0);
    CHECK(cs_sign_macho(input, &o, &p, &n) != CS_OK && !p && !n);
    CHECK(cs_sign_macho(bytes(image, 16), &o, &p, &n) != CS_OK && !p && !n);
}

static uint8_t *read_file(const char *path, size_t *n) {
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    uint8_t *data = NULL;
    long end = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
    if (end > 0 && fseek(file, 0, SEEK_SET) == 0) {
        *n = (size_t)end;
        data = malloc(*n);
        if (data && fread(data, 1, *n, file) != *n) {
            free(data);
            data = NULL;
        }
    }
    fclose(file);
    return data;
}

static bool bench_number(const char *arg, uint32_t *out) {
    uint32_t value = 0;
    for (; *arg; ++arg) {
        unsigned digit = (unsigned char)*arg - (unsigned)'0';
        if (digit > 9 || value > (UINT32_MAX - digit) / 10) return false;
        value = value * 10 + digit;
    }
    *out = value;
    return value != 0;
}

static double bench_ms(struct timespec start, struct timespec end) {
    return (double)(end.tv_sec - start.tv_sec) * 1000.0 +
           (double)(end.tv_nsec - start.tv_nsec) / 1000000.0;
}

static int run_bench(int argc, char **argv) {
    enum { mib = 1024 * 1024 };
    bool macho = !strcmp(argv[1], "--bench-macho");
    uint32_t amount, page = 16384, reps = 1;
    if (argc < 3 || argc > 5 || !bench_number(argv[2], &amount) || amount > UINT32_MAX / mib ||
        (argc >= 4 && !bench_number(argv[3], &page)) || (page != 4096 && page != 16384) ||
        (argc == 5 && !bench_number(argv[4], &reps))) {
        fprintf(stderr, "usage: %s MiB [4096|16384] [repetitions]\n", argv[1]);
        return 2;
    }

    size_t n = (size_t)amount * mib;
    uint8_t *data = malloc(n);
    if (!data) {
        fprintf(stderr, "cannot allocate benchmark image\n");
        return 1;
    }
    for (size_t i = 0; i < n; ++i)
        data[i] = (uint8_t)(i * 31 + (i >> 8) * 7 + (i >> 16) * 13 + (i >> 24));
    if (macho) {
        /* Enlarge the file-backed text segment of the test executable. */
        build_image(data, BODY);
        size_t linkedit = n - LINK_OFFSET;
        put64(data + TEXT + 32, linkedit);
        put64(data + TEXT + 48, linkedit);
        put64(data + LINKEDIT + 24, UINT64_C(0x100000000) + linkedit);
        put64(data + LINKEDIT + 40, linkedit);
        put64(data + LINKEDIT + 48, LINK_OFFSET);
    }
    CsBytes code = bytes(data, n);
    CsOptions o = options();
    o.page_size = page;
    o.info_plist = string_bytes("<plist version=\"1.0\"><dict><key>name</key>"
                                "<string>fixture</string></dict></plist>");
    o.requirements = bytes(empty_requirements, sizeof(empty_requirements));
    o.entitlements_der = bytes(der, sizeof(der));

    uint8_t expected[32] = {0};
    int result = 0;
    for (uint32_t i = 0; i < reps; ++i) {
        uint8_t *blob = NULL;
        size_t size = 0;
        CsInfo info;
        struct timespec start, built, end;
        if (timespec_get(&start, TIME_UTC) != TIME_UTC) {
            result = 1;
            break;
        }
        CsStatus status = macho ? cs_sign_macho(code, &o, &blob, &size)
                                : cs_build_superblob(code, &o, &blob, &size);
        if (timespec_get(&built, TIME_UTC) != TIME_UTC) {
            free(blob);
            result = 1;
            break;
        }
        if (status == CS_OK)
            status = macho ? cs_verify_macho(bytes(blob, size), o.info_plist, &info)
                           : cs_verify_superblob(code, bytes(blob, size), o.info_plist, &info);
        if (timespec_get(&end, TIME_UTC) != TIME_UTC ||
            bench_ms(start, built) < 0 || bench_ms(built, end) < 0) {
            free(blob);
            result = 1;
            break;
        }
        if (status != CS_OK) {
            fprintf(stderr, "%s\n", cs_status_string(status));
            free(blob);
            free(data);
            return 1;
        }
        uint8_t digest[32];
        size_t skip = macho ? info.signature_offset : 0;
        cs_sha256(bytes(blob + skip, size - skip), digest);
        free(blob);
        if (i && memcmp(expected, digest, sizeof(digest))) {
            fprintf(stderr, "inconsistent benchmark signature\n");
            free(data);
            return 1;
        }
        memcpy(expected, digest, sizeof(digest));
        printf("mib=%u page=%u rep=%u build_ms=%.6f verify_ms=%.6f total_ms=%.6f "
               "blob_size=%zu sha256=", amount, page, i + 1, bench_ms(start, built),
               bench_ms(built, end), bench_ms(start, end), size - skip);
        for (size_t j = 0; j < sizeof(digest); ++j) printf("%02x", (unsigned)digest[j]);
        putchar('\n');
    }
    free(data);
    if (result) fprintf(stderr, "benchmark clock unavailable or moved backwards\n");
    return result;
}

static int run_file(int argc, char **argv) {
    if (!strcmp(argv[1], "--bench") || !strcmp(argv[1], "--bench-macho"))
        return run_bench(argc, argv);
    bool verify = !strcmp(argv[1], "--verify");
    if (argc < 3 || argc > 5 || (verify && argc != 3)) return 2;
    CsOptions o = options();
    if (argc >= 4) {
        if (!strcmp(argv[3], "4096")) o.page_size = 4096;
        else if (!strcmp(argv[3], "16384")) o.page_size = 16384;
        else return 2;
    }
    if (argc == 5) {
        if (!strcmp(argv[4], "0x20400")) o.version = 0x20400;
        else if (!strcmp(argv[4], "0x20500")) o.version = 0x20500;
        else return 2;
    }
    if (!verify && !strcmp(argv[1], argv[2])) return 2;
    size_t n = 0;
    uint8_t *data = read_file(argv[verify ? 2 : 1], &n);
    if (!data) {
        fprintf(stderr, "cannot read fixture\n");
        return 1;
    }
    CsInfo info;
    CsStatus result = CS_OK;
    bool written = true;
    if (!verify) {
        uint8_t *out = NULL;
        size_t size = 0;
        result = cs_sign_macho(bytes(data, n), &o, &out, &size);
        free(data);
        data = out;
        n = size;
    }
    if (result == CS_OK)
        result = cs_verify_macho(bytes(data, n), (CsBytes){0}, &info);
    if (result == CS_OK) {
        printf("id=%s version=0x%x page_size=%u pages=%u special=%u offset=%zu size=%zu\n",
               info.identifier, info.version, info.page_size, info.page_count, info.special_count,
               info.signature_offset, info.signature_size);
        if (!verify) {
            FILE *file = fopen(argv[2], "wb");
            written = file && fwrite(data, 1, n, file) == n;
            if (file && fclose(file)) written = false;
            if (!written) fprintf(stderr, "cannot write fixture\n");
        }
    } else fprintf(stderr, "%s\n", cs_status_string(result));
    free(data);
    return result != CS_OK || !written;
}

int main(int argc, char **argv) {
    if (argc > 1) return run_file(argc, argv);
    check_vectors();
    check_linker_directory();
    check_blobs();
    check_page_boundaries();
    check_explicit_slots();
    check_image();
    check_embedded_plist();
    printf("%u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
