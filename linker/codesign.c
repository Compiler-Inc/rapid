#include "codesign.h"

#include <stdlib.h>
#include <string.h>

/* Use the system digest implementation on hosts that provide it. Keep
 * the standalone C path available for cross builds and output comparison. */
#if defined(__MACH__) && defined(__has_include) && !defined(RAPIDC_CS_PORTABLE)
#if __has_include(<CommonCrypto/CommonDigest.h>)
#include <CommonCrypto/CommonDigest.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/sysctl.h>
#define CS_SYSTEM_DIGEST 1
#endif
#if __has_include(<CoreFoundation/CoreFoundation.h>) && __has_include(<Security/CMSEncoder.h>) && __has_include(<Security/SecImportExport.h>) && __has_include(<Security/SecIdentity.h>)
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#include <dlfcn.h>
#define CS_HAS_CMS 1
#endif
#endif

/* SHA-256 */

static uint32_t cs_get_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static uint64_t cs_get_be64(const uint8_t *p) {
    return ((uint64_t)cs_get_be32(p) << 32) | cs_get_be32(p + 4);
}

static void cs_put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void cs_put_be64(uint8_t *p, uint64_t v) {
    cs_put_be32(p, (uint32_t)(v >> 32));
    cs_put_be32(p + 4, (uint32_t)v);
}

static uint32_t cs_rotr(uint32_t v, unsigned n) {
    return (v >> n) | (v << (32 - n));
}

static void cs_sha256_block(uint32_t h[8], const uint8_t block[64]) {
    static const uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5,
        0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
        0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
        0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
        0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
        0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
        0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5,
        0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
        0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
    };
    uint32_t w[64];
    for (unsigned i = 0; i < 16; ++i) w[i] = cs_get_be32(block + 4 * i);
    for (unsigned i = 16; i < 64; ++i) {
        uint32_t x = w[i - 15], y = w[i - 2];
        uint32_t s0 = cs_rotr(x, 7) ^ cs_rotr(x, 18) ^ (x >> 3);
        uint32_t s1 = cs_rotr(y, 17) ^ cs_rotr(y, 19) ^ (y >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    uint32_t e = h[4], f = h[5], g = h[6], z = h[7];
    for (unsigned i = 0; i < 64; ++i) {
        uint32_t s1 = cs_rotr(e, 6) ^ cs_rotr(e, 11) ^ cs_rotr(e, 25);
        uint32_t s0 = cs_rotr(a, 2) ^ cs_rotr(a, 13) ^ cs_rotr(a, 22);
        uint32_t t1 = z + s1 + ((e & f) ^ (~e & g)) + k[i] + w[i];
        uint32_t t2 = s0 + ((a & b) ^ (a & c) ^ (b & c));
        z = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += z;
}

void cs_sha256(CsBytes bytes, uint8_t digest[32]) {
    uint32_t h[8] = {
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19
    };
    if (!digest) return;
    if (!bytes.data && bytes.size) {
        memset(digest, 0, 32);
        return;
    }
#ifdef CS_SYSTEM_DIGEST
    /* The one-shot API has a 32-bit byte count. Never truncate a size_t. */
    if (bytes.size && bytes.size <= UINT32_MAX &&
        CC_SHA256(bytes.data, (CC_LONG)bytes.size, digest)) return;
#endif
    size_t i = 0;
    while (bytes.size - i >= 64) {
        cs_sha256_block(h, bytes.data + i);
        i += 64;
    }
    size_t rest = bytes.size - i;
    uint8_t last[64] = {0};
    if (rest) memcpy(last, bytes.data + i, rest);
    last[rest] = 0x80;
    if (rest >= 56) {
        cs_sha256_block(h, last);
        memset(last, 0, sizeof(last));
    }
    cs_put_be64(last + 56, (uint64_t)bytes.size * 8);
    cs_sha256_block(h, last);
    for (unsigned n = 0; n < 8; ++n) cs_put_be32(digest + 4 * n, h[n]);
}

/* ENTITLEMENTS */

/* Decode only the property list value types used by entitlements. All input
 * reads are bounded by the supplied length, including XML markup. */
typedef struct EntInput {
    const uint8_t *p, *end;
    CsStatus error;
} EntInput;

typedef struct EntBuffer {
    uint8_t *data;
    size_t size, capacity;
} EntBuffer;

static bool ent_append(EntInput *in, EntBuffer *b, const void *bytes, size_t n) {
    if (!n) return true;
    if (n > UINT32_MAX - b->size) {
        in->error = CS_OVERFLOW;
        return false;
    }
    size_t need = b->size + n;
    if (need > b->capacity) {
        size_t capacity = b->capacity ? b->capacity : 32;
        while (capacity < need) {
            if (capacity > UINT32_MAX / 2) { capacity = need; break; }
            capacity *= 2;
        }
        uint8_t *data = realloc(b->data, capacity);
        if (!data) { in->error = CS_NO_MEMORY; return false; }
        b->data = data;
        b->capacity = capacity;
    }
    memcpy(b->data + b->size, bytes, n);
    b->size = need;
    return true;
}

static bool ent_tlv(EntInput *in, EntBuffer *out, uint8_t tag, const void *value, size_t n) {
    uint8_t h[6] = {tag};
    size_t bytes = 2;
    if (n < 128) h[1] = (uint8_t)n;
    else {
        for (size_t v = n; v; v >>= 8) bytes++;
        if (bytes > sizeof(h)) { in->error = CS_OVERFLOW; return false; }
        h[1] = (uint8_t)(0x80 | (bytes - 2));
        for (size_t i = 2; i < bytes; i++) h[i] = (uint8_t)(n >> (8 * (bytes - i - 1)));
    }
    return ent_append(in, out, h, bytes) && ent_append(in, out, value, n);
}

static bool ent_xml_scalar(uint32_t c) {
    return c == 9 || c == 10 || c == 13 || (c >= 0x20 && c <= 0xd7ff) ||
           (c >= 0xe000 && c <= 0xfffd) || (c >= 0x10000 && c <= 0x10ffff);
}

static bool ent_utf8(const uint8_t *p, const uint8_t *end, bool xml) {
    while (p < end) {
        unsigned lead = *p++;
        if (lead < 128) {
            if (xml && !ent_xml_scalar(lead)) return false;
            continue;
        }
        if (lead < 0xc2 || lead > 0xf4) return false;
        unsigned n = lead < 0xe0 ? 1 : lead < 0xf0 ? 2 : 3;
        if ((size_t)(end - p) < n) return false;
        uint32_t c = lead & (0x3f >> n);
        for (unsigned i = 0; i < n; i++) {
            if ((*p & 0xc0) != 0x80) return false;
            c = (c << 6) | (*p++ & 0x3f);
        }
        if ((n == 2 && c < 0x800) || (n == 3 && c < 0x10000) ||
            (c >= 0xd800 && c <= 0xdfff) || c > 0x10ffff || (xml && !ent_xml_scalar(c)))
            return false;
    }
    return true;
}

static bool ent_peek(const EntInput *in, const char *s) {
    size_t n = strlen(s);
    return n <= (size_t)(in->end - in->p) && !memcmp(in->p, s, n);
}

static bool ent_take(EntInput *in, const char *s) {
    if (!ent_peek(in, s)) return false;
    in->p += strlen(s);
    return true;
}

static bool ent_space(uint8_t c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static bool ent_spaces(EntInput *in) {
    const uint8_t *start = in->p;
    while (in->p < in->end && ent_space(*in->p)) in->p++;
    return in->p != start;
}

static bool ent_comment(EntInput *in) {
    if (!ent_take(in, "<!--")) return false;
    while (in->p < in->end && !ent_peek(in, "--")) in->p++;
    return ent_take(in, "-->");
}

static bool ent_skip(EntInput *in) {
    for (;;) {
        ent_spaces(in);
        if (!ent_peek(in, "<!--")) return true;
        if (!ent_comment(in)) return false;
    }
}

static bool ent_quoted(EntInput *in, const char *expected) {
    if (in->p == in->end || (*in->p != '"' && *in->p != '\'')) return false;
    uint8_t quote = *in->p++;
    if (expected) {
        if (!ent_take(in, expected)) return false;
    } else {
        while (in->p < in->end && *in->p != quote) {
            if (*in->p == '<') return false;
            in->p++;
        }
    }
    return in->p < in->end && *in->p++ == quote;
}

static bool ent_attribute(EntInput *in, const char *key, const char *value) {
    if (!ent_take(in, key)) return false;
    ent_spaces(in);
    if (!ent_take(in, "=")) return false;
    ent_spaces(in);
    return ent_quoted(in, value);
}

/* External identifiers are inert. Reject internal subsets and custom
 * declarations so no file, network access or entity expansion is needed. */
static bool ent_prologue(EntInput *in) {
    ent_take(in, "\xef\xbb\xbf");
    ent_spaces(in);
    if (ent_take(in, "<?xml")) {
        if (!ent_spaces(in) || !ent_attribute(in, "version", "1.0")) return false;
        bool separated = ent_spaces(in);
        if (separated && ent_peek(in, "encoding")) {
            EntInput other = *in;
            if (!ent_attribute(in, "encoding", "UTF-8")) {
                *in = other;
                if (!ent_attribute(in, "encoding", "utf-8")) return false;
            }
            separated = ent_spaces(in);
        }
        if (separated && ent_peek(in, "standalone")) {
            EntInput other = *in;
            if (!ent_attribute(in, "standalone", "yes")) {
                *in = other;
                if (!ent_attribute(in, "standalone", "no")) return false;
            }
            ent_spaces(in);
        }
        if (!ent_take(in, "?>")) return false;
    }
    if (!ent_skip(in)) return false;
    if (ent_take(in, "<!DOCTYPE")) {
        if (!ent_spaces(in) || !ent_take(in, "plist")) return false;
        bool separated = ent_spaces(in);
        bool public_id = separated && ent_take(in, "PUBLIC");
        if (public_id && (!ent_spaces(in) || !ent_quoted(in, NULL))) return false;
        if (public_id || (separated && ent_take(in, "SYSTEM"))) {
            if (!ent_spaces(in) || !ent_quoted(in, NULL)) return false;
            ent_spaces(in);
        }
        if (!ent_take(in, ">") || !ent_skip(in) || !ent_peek(in, "<plist")) return false;
    }
    return true;
}

static bool ent_open(EntInput *in, const char *tag, bool *empty) {
    if (!ent_take(in, "<") || !ent_take(in, tag)) return false;
    ent_spaces(in);
    *empty = ent_take(in, "/>");
    return *empty || ent_take(in, ">");
}

static bool ent_close(EntInput *in, const char *tag) {
    if (!ent_take(in, "</") || !ent_take(in, tag)) return false;
    ent_spaces(in);
    return ent_take(in, ">");
}

static unsigned ent_digit(uint8_t c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return 16;
}

static bool ent_entity(EntInput *in, EntBuffer *text) {
    static const struct { const char *name; char c; } named[] = {
        {"lt;", '<'}, {"gt;", '>'}, {"amp;", '&'}, {"quot;", '"'}, {"apos;", '\''}
    };
    if (!ent_take(in, "#")) {
        for (size_t i = 0; i < sizeof(named) / sizeof(*named); i++)
            if (ent_take(in, named[i].name)) return ent_append(in, text, &named[i].c, 1);
        return false;
    }
    unsigned radix = ent_take(in, "x") ? 16 : 10;
    uint32_t scalar = 0;
    while (in->p < in->end && *in->p != ';') {
        unsigned d = ent_digit(*in->p++);
        if (d >= radix || scalar > (0x10ffffu - d) / radix) return false;
        scalar = scalar * radix + d;
    }
    if (!ent_take(in, ";") || !ent_xml_scalar(scalar)) return false;
    uint8_t bytes[4];
    unsigned n = scalar < 128 ? 1 : scalar < 0x800 ? 2 : scalar < 0x10000 ? 3 : 4;
    for (unsigned i = n; i > 1; i--) {
        bytes[i - 1] = (uint8_t)(0x80 | (scalar & 63));
        scalar >>= 6;
    }
    bytes[0] = (uint8_t)(scalar | (n == 1 ? 0 : n == 2 ? 0xc0 : n == 3 ? 0xe0 : 0xf0));
    return ent_append(in, text, bytes, n);
}

static bool ent_text(EntInput *in, const char *tag, EntBuffer *text) {
    bool empty;
    if (!ent_open(in, tag, &empty)) return false;
    if (empty) return true;
    bool cdata = false;
    while (in->p < in->end) {
        if (ent_take(in, "]]>")) {
            if (!cdata) return false;
            cdata = false;
        } else if (!cdata && *in->p == '<') {
            if (ent_take(in, "<![CDATA[")) cdata = true;
            else if (ent_peek(in, "<!--")) {
                if (!ent_comment(in)) return false;
            } else return ent_close(in, tag);
        } else if (!cdata && ent_take(in, "&")) {
            if (!ent_entity(in, text)) return false;
        } else if (ent_take(in, "\r")) {
            ent_take(in, "\n");
            if (!ent_append(in, text, "\n", 1)) return false;
        } else {
            const uint8_t *start = in->p++;
            while (in->p < in->end && *in->p != ']' && *in->p != '\r' &&
                   (cdata || (*in->p != '<' && *in->p != '&'))) in->p++;
            if (!ent_append(in, text, start, (size_t)(in->p - start))) return false;
        }
    }
    return false;
}

static bool ent_integer(EntInput *in, EntBuffer *out, const EntBuffer *text) {
    size_t i = 0, end = text->size;
    const uint8_t *s = text->data;
    while (i < end && ent_space(s[i])) i++;
    while (end > i && ent_space(s[end - 1])) end--;
    if (i == end) return false;
    bool negative = s[i] == '-';
    if (negative || s[i] == '+') i++;
    unsigned radix = 10;
    if (end - i >= 2 && s[i] == '0' && (s[i + 1] == 'x' || s[i + 1] == 'X')) {
        radix = 16;
        i += 2;
    }
    if (i == end) return false;
    uint64_t value = 0, limit = negative ? UINT64_C(1) << 63 : INT64_MAX;
    for (; i < end; i++) {
        unsigned digit = ent_digit(s[i]);
        if (digit >= radix || value > (limit - digit) / radix) return false;
        value = value * radix + digit;
    }
    if (negative) value = UINT64_C(0) - value;
    uint8_t bytes[8];
    for (i = 0; i < 8; i++) bytes[7 - i] = (uint8_t)(value >> (i * 8));
    i = 0;
    while (i < 7 && bytes[i] == ((bytes[i + 1] & 128) ? 255 : 0)) i++;
    return ent_tlv(in, out, 0x02, bytes + i, 8 - i);
}

/* Decode base64 in place, rejecting noncanonical padding and trailing bits. */
static bool ent_data(EntInput *in, EntBuffer *out, EntBuffer *text) {
    size_t n = 0;
    unsigned bits = 0, acc = 0, padding = 0;
    for (size_t i = 0; i < text->size; i++) {
        uint8_t c = text->data[i];
        unsigned x;
        if (ent_space(c)) continue;
        if (c == '=') {
            if (++padding > 2) return false;
            continue;
        }
        if (padding) return false;
        if (c >= 'A' && c <= 'Z') x = c - 'A';
        else if (c >= 'a' && c <= 'z') x = c - 'a' + 26;
        else if (c >= '0' && c <= '9') x = c - '0' + 52;
        else if (c == '+') x = 62;
        else if (c == '/') x = 63;
        else return false;
        acc = (acc << 6) | x;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            text->data[n++] = (uint8_t)(acc >> bits);
        }
    }
    if (bits != padding * 2 || (acc & ((1u << bits) - 1))) return false;
    return ent_tlv(in, out, 0x04, text->data, n);
}

typedef struct EntEntry {
    EntBuffer key, pair;
} EntEntry;

static int ent_compare(const void *a, const void *b) {
    const EntBuffer *x = &((const EntEntry *)a)->key;
    const EntBuffer *y = &((const EntEntry *)b)->key;
    size_t n = x->size < y->size ? x->size : y->size;
    int cmp = n ? memcmp(x->data, y->data, n) : 0;
    return cmp ? cmp : (x->size > y->size) - (x->size < y->size);
}

static bool ent_value(EntInput *in, EntBuffer *out, unsigned depth);

static bool ent_dictionary(EntInput *in, EntBuffer *body, unsigned depth) {
    EntEntry *entries = NULL;
    size_t count = 0, capacity = 0;
    bool ok = false;
    for (;;) {
        if (!ent_skip(in)) goto done;
        if (ent_peek(in, "</")) break;
        if (count == capacity) {
            if (capacity > SIZE_MAX / sizeof(*entries) / 2) {
                in->error = CS_OVERFLOW;
                goto done;
            }
            capacity = capacity ? capacity * 2 : 4;
            EntEntry *next = realloc(entries, capacity * sizeof(*entries));
            if (!next) { in->error = CS_NO_MEMORY; goto done; }
            entries = next;
        }
        EntEntry *entry = &entries[count++];
        *entry = (EntEntry){0};
        if (!ent_text(in, "key", &entry->key) ||
            !ent_tlv(in, &entry->pair, 0x0c, entry->key.data, entry->key.size) ||
            !ent_value(in, &entry->pair, depth + 1)) goto done;
    }
    if (!ent_close(in, "dict")) goto done;
    if (count > 1) qsort(entries, count, sizeof(*entries), ent_compare);
    for (size_t i = 0; i < count; i++) {
        if (i && !ent_compare(&entries[i - 1], &entries[i])) goto done;
        EntBuffer pair = entries[i].pair;
        if (!ent_tlv(in, body, 0x30, pair.data, pair.size)) goto done;
    }
    ok = true;
done:
    for (size_t i = 0; i < count; i++) {
        free(entries[i].key.data);
        free(entries[i].pair.data);
    }
    free(entries);
    return ok;
}

static bool ent_array(EntInput *in, EntBuffer *body, unsigned depth) {
    for (;;) {
        if (!ent_skip(in)) return false;
        if (ent_peek(in, "</")) return ent_close(in, "array");
        if (!ent_value(in, body, depth + 1)) return false;
    }
}

static bool ent_value(EntInput *in, EntBuffer *out, unsigned depth) {
    if (depth > 64 || !ent_skip(in)) return false;
    bool empty;
    if (ent_peek(in, "<true") || ent_peek(in, "<false")) {
        uint8_t value = ent_peek(in, "<true") ? 0xff : 0;
        const char *tag = value ? "true" : "false";
        if (!ent_open(in, tag, &empty) || (!empty && (!ent_skip(in) || !ent_close(in, tag))))
            return false;
        return ent_tlv(in, out, 0x01, &value, 1);
    }
    EntBuffer body = {0};
    bool ok;
    if (ent_peek(in, "<dict")) {
        ok = ent_open(in, "dict", &empty) && (empty || ent_dictionary(in, &body, depth)) &&
             ent_tlv(in, out, 0xb0, body.data, body.size);
    } else if (ent_peek(in, "<array")) {
        ok = ent_open(in, "array", &empty) && (empty || ent_array(in, &body, depth)) &&
             ent_tlv(in, out, 0x30, body.data, body.size);
    } else if (ent_peek(in, "<integer")) {
        ok = ent_text(in, "integer", &body) && ent_integer(in, out, &body);
    } else if (ent_peek(in, "<data")) {
        ok = ent_text(in, "data", &body) && ent_data(in, out, &body);
    } else {
        ok = ent_text(in, "string", &body) && ent_tlv(in, out, 0x0c, body.data, body.size);
    }
    free(body.data);
    return ok;
}

CsStatus cs_entitlements_der(CsBytes xml, uint8_t **out, size_t *size) {
    if (out) *out = NULL;
    if (size) *size = 0;
    if (!out || !size || !xml.data) return CS_INVALID_ARGUMENT;
    if (xml.size > UINT32_MAX) return CS_OVERFLOW;
    EntInput in = {xml.data, xml.data + xml.size, CS_BAD_ENTITLEMENTS};
    if (!ent_utf8(in.p, in.end, true) || !ent_prologue(&in)) return in.error;
    bool plist = ent_take(&in, "<plist");
    if (plist) {
        if (ent_spaces(&in) && ent_peek(&in, "version")) {
            if (!ent_attribute(&in, "version", "1.0")) return in.error;
            ent_spaces(&in);
        }
        if (!ent_take(&in, ">") || !ent_skip(&in)) return in.error;
    }
    if (!ent_peek(&in, "<dict")) return in.error;
    static const uint8_t version[] = {0x02, 0x01, 0x01};
    EntBuffer body = {0}, result = {0};
    bool ok = ent_append(&in, &body, version, sizeof(version)) && ent_value(&in, &body, 0) &&
              ent_skip(&in) && (!plist || (ent_close(&in, "plist") && ent_skip(&in))) &&
              in.p == in.end && ent_tlv(&in, &result, 0x70, body.data, body.size);
    free(body.data);
    if (!ok) {
        free(result.data);
        return in.error;
    }
    *out = result.data;
    *size = result.size;
    return CS_OK;
}

/* DER validation */

/* Consume exactly one definite-length value. The shortest representation
 * is required, and long-form lengths must fit in a native size. */
static bool der_take(CsBytes *input, uint8_t tag, CsBytes *body) {
    if (input->size < 2 || input->data[0] != tag) return false;
    size_t pos = 2, length = input->data[1];
    if (length & 0x80) {
        size_t count = length & 0x7f;
        if (!count || count > sizeof(size_t) || count > input->size - pos ||
            !input->data[pos]) return false;
        length = 0;
        for (size_t i = 0; i < count; i++) length = (length << 8) | input->data[pos++];
        if (length < 128) return false;
    }
    if (length > input->size - pos) return false;
    *body = (CsBytes){input->data + pos, length};
    input->data += pos + length;
    input->size -= pos + length;
    return true;
}

static bool der_utf8(CsBytes bytes) {
    return ent_utf8(bytes.data, bytes.data + bytes.size, false);
}

static bool der_value(CsBytes *input, unsigned depth) {
    if (!input->size || depth > 64) return false;
    uint8_t tag = input->data[0];
    CsBytes body;
    if (!der_take(input, tag, &body)) return false;
    switch (tag) {
    case 0x01:
        return body.size == 1 && (body.data[0] == 0 || body.data[0] == 0xff);
    case 0x02:
        if (!body.size || body.size > 8) return false;
        if (body.size == 1) return true;
        return body.data[0] != ((body.data[1] & 0x80) ? 0xff : 0);
    case 0x04:
        return true;
    case 0x0c:
        return der_utf8(body);
    case 0x30:
        while (body.size)
            if (!der_value(&body, depth + 1)) return false;
        return true;
    case 0xb0: {
        CsBytes previous = {0};
        while (body.size) {
            CsBytes pair, key;
            if (!der_take(&body, 0x30, &pair) || !der_take(&pair, 0x0c, &key) ||
                !der_utf8(key)) return false;
            if (previous.data) {
                size_t n = previous.size < key.size ? previous.size : key.size;
                int order = memcmp(previous.data, key.data, n);
                if (order > 0 || (!order && previous.size >= key.size)) return false;
            }
            if (!der_value(&pair, depth + 1) || pair.size) return false;
            previous = key;
        }
        return true;
    }
    default:
        return false;
    }
}

static bool cs_der_valid(CsBytes der) {
    CsBytes root, version;
    return der.data && der_take(&der, 0x70, &root) && !der.size &&
           der_take(&root, 0x02, &version) && version.size == 1 && version.data[0] == 1 &&
           root.size && root.data[0] == 0xb0 && der_value(&root, 0) && !root.size;
}

/* MACH-O */

typedef struct CsImage {
    size_t commands_end, header_limit, linkedit_command, linkedit_offset;
    size_t signature_command, signature_offset, signature_size;
    uint64_t exec_base, exec_limit, exec_flags;
    CsBytes info_plist;
} CsImage;

/* IMAGE HELPERS */

/* Load commands and segment/section records are little-endian, even though
 * the appended signature is big-endian. Input buffers may be unaligned. */
static uint32_t image_u32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t image_u64(const uint8_t *p) {
    return image_u32(p) | (uint64_t)image_u32(p + 4) << 32;
}

static void image_write32(uint8_t *p, uint32_t n) {
    for (unsigned i = 0; i < 4; i++) p[i] = (uint8_t)(n >> (8 * i));
}

static void image_write64(uint8_t *p, uint64_t n) {
    image_write32(p, (uint32_t)n);
    image_write32(p + 4, (uint32_t)(n >> 32));
}

typedef struct image_scan {
    CsBytes file;
    CsImage layout;
    size_t file_end, metadata_start, metadata_end;
    uint64_t entry, vm_end;
    bool has_text, has_entry, encrypted;
} image_scan;

/* Track the occupied extent independently of command order. No relocation,
 * symbol, string, or dyld table may extend into a replaced signature. */
static bool image_extent(image_scan *scan, uint64_t off, uint64_t count, size_t stride,
                         bool linkedit) {
    if (!count) return true;
    if (off < scan->layout.commands_end || off > scan->file.size ||
        count > (scan->file.size - off) / stride) return false;
    size_t end = (size_t)(off + count * stride);
    if (linkedit && off < scan->metadata_start) scan->metadata_start = (size_t)off;
    if (end > scan->metadata_end) scan->metadata_end = end;
    if (off < scan->layout.header_limit) scan->layout.header_limit = (size_t)off;
    return true;
}

static bool image_table(image_scan *scan, const uint8_t *pair, size_t stride) {
    return image_extent(scan, image_u32(pair), image_u32(pair + 4), stride, true);
}

static bool image_segment(image_scan *scan, size_t pos, size_t length) {
    const uint8_t *seg = scan->file.data + pos;
    CsImage *layout = &scan->layout;
    if (length < 72 || (length - 72) % 80 ||
        image_u32(seg + 64) != (length - 72) / 80 || layout->linkedit_command) return false;
    const char *name = (const char *)(seg + 8);
    bool text = !strncmp(name, "__TEXT", 16);
    bool linkedit = !strncmp(name, "__LINKEDIT", 16);
    uint64_t vm = image_u64(seg + 24), vmsize = image_u64(seg + 32);
    uint64_t off = image_u64(seg + 40), size = image_u64(seg + 48);
    if (off > scan->file.size || size > scan->file.size - off ||
        vm > UINT64_MAX - vmsize || size > vmsize) return false;
    if (size || linkedit) {
        if (off < scan->file_end || ((!text || off) && off < layout->commands_end))
            return false;
        scan->file_end = (size_t)(off + size);
        if (off && off < layout->header_limit) layout->header_limit = (size_t)off;
    }
    if (linkedit) {
        if (length != 72 || scan->file_end != scan->file.size || vm < scan->vm_end)
            return false;
        layout->linkedit_command = pos;
        layout->linkedit_offset = (size_t)off;
    }
    if (vm + vmsize > scan->vm_end) scan->vm_end = vm + vmsize;
    if (text) {
        if (scan->has_text || !size || (!off && size < layout->commands_end)) return false;
        scan->has_text = true;
        layout->exec_base = off;
        layout->exec_limit = size;
        if (off + size < layout->header_limit) layout->header_limit = (size_t)(off + size);
    }

    for (size_t i = 72; i < length; i += 80) {
        const uint8_t *section = seg + i;
        uint64_t address = image_u64(section + 32), bytes = image_u64(section + 40);
        uint32_t start = image_u32(section + 48);
        uint32_t kind = image_u32(section + 64) & 0xff;
        bool zerofill = kind == 1 || kind == 0x0c || kind == 0x12;
        if (!image_table(scan, section + 56, 8) || bytes > vmsize ||
            (bytes && (address < vm || address - vm > vmsize - bytes))) return false;
        if (!bytes || zerofill) continue;
        if (start < layout->commands_end || start < off || start - off > size ||
            bytes > size - (start - off)) return false;
        if (start < layout->header_limit) layout->header_limit = start;
        if (text && !strncmp((const char *)section, "__info_plist", 16)) {
            if (layout->info_plist.data) return false;
            layout->info_plist = (CsBytes){scan->file.data + start, (size_t)bytes};
        }
    }
    return true;
}

static bool image_command(image_scan *scan, size_t pos, size_t n) {
    const uint8_t *lc = scan->file.data + pos;
    CsImage *layout = &scan->layout;
    switch (image_u32(lc) & UINT32_C(0x7fffffff)) {
    case 0x19: /* LC_SEGMENT_64 */
        return image_segment(scan, pos, n);
    case 0x1d: /* LC_CODE_SIGNATURE */
        if (layout->signature_command || n != 16) return false;
        layout->signature_command = pos;
        layout->signature_offset = image_u32(lc + 8);
        layout->signature_size = image_u32(lc + 12);
        return layout->signature_size && layout->signature_offset <= scan->file.size &&
               layout->signature_size == scan->file.size - layout->signature_offset;
    case 0x02: /* LC_SYMTAB */
        return n == 24 && image_table(scan, lc + 8, 16) && image_table(scan, lc + 16, 1);
    case 0x0b: { /* LC_DYSYMTAB */
        static const size_t strides[] = {8, 56, 4, 4, 8, 8};
        if (n != 80) return false;
        for (size_t i = 0; i < 6; i++)
            if (!image_table(scan, lc + 32 + i * 8, strides[i])) return false;
        return true;
    }
    case 0x16: /* LC_TWOLEVEL_HINTS */
        return n == 16 && image_table(scan, lc + 8, 4);
    case 0x22: /* LC_DYLD_INFO, LC_DYLD_INFO_ONLY */
        if (n != 48) return false;
        for (size_t i = 8; i < n; i += 8)
            if (!image_table(scan, lc + i, 1)) return false;
        return true;
    case 0x03: /* LC_SYMSEG */
    case 0x1e: /* LC_SEGMENT_SPLIT_INFO */
    case 0x26: /* LC_FUNCTION_STARTS */
    case 0x29: /* LC_DATA_IN_CODE */
    case 0x2b: /* LC_DYLIB_CODE_SIGN_DRS */
    case 0x2e: /* LC_LINKER_OPTIMIZATION_HINT */
    case 0x33: /* LC_DYLD_EXPORTS_TRIE */
    case 0x34: /* LC_DYLD_CHAINED_FIXUPS */
    case 0x36: /* LC_ATOM_INFO */
    case 0x37: /* LC_FUNCTION_VARIANTS */
    case 0x38: /* LC_FUNCTION_VARIANT_FIXUPS */
        return n == 16 && image_table(scan, lc + 8, 1);
    case 0x28: /* LC_MAIN */
        if (n != 24 || scan->has_entry) return false;
        scan->has_entry = true;
        scan->entry = image_u64(lc + 8);
        return true;
    case 0x31: /* LC_NOTE */
        return n == 40 && image_extent(scan, image_u64(lc + 24), image_u64(lc + 32), 1, false);
    case 0x21: /* LC_ENCRYPTION_INFO */
    case 0x2c: /* LC_ENCRYPTION_INFO_64 */
        if (n != 24) return false;
        if (image_u32(lc + 16)) scan->encrypted = true;
        return image_extent(scan, image_u32(lc + 8), image_u32(lc + 12), 1, false);
    case 0x32: /* LC_BUILD_VERSION */
        return n >= 24 && image_u32(lc + 20) == (n - 24) / 8;
    default:
        return true;
    }
}

static CsStatus image_parse(CsBytes image, CsImage *out) {
    if (!out) return CS_INVALID_ARGUMENT;
    *out = (CsImage){0};
    if (!image.data) return CS_INVALID_ARGUMENT;
    if (image.size < 32) return CS_BAD_MACHO;
    uint32_t magic = image_u32(image.data);
    if (magic != UINT32_C(0xfeedfacf)) {
        if (magic == UINT32_C(0xfeedface) || magic == UINT32_C(0xcffaedfe) ||
            magic == UINT32_C(0xbebafeca) || magic == UINT32_C(0xbfbafeca))
            return CS_UNSUPPORTED;
        return CS_BAD_MACHO;
    }
    uint32_t filetype = image_u32(image.data + 12);
    if (image_u32(image.data + 4) != UINT32_C(0x0100000c) ||
        (filetype != 2 && filetype != 6 && filetype != 8)) return CS_UNSUPPORTED;

    size_t count = image_u32(image.data + 16), bytes = image_u32(image.data + 20);
    if (bytes > image.size - 32 || count > bytes / 8) return CS_BAD_MACHO;
    image_scan scan = {.file = image, .metadata_start = image.size};
    CsImage *layout = &scan.layout;
    layout->commands_end = 32 + bytes;
    layout->header_limit = image.size;
    layout->exec_flags = filetype == 2 ? 1 : 0;
    size_t pos = 32;
    for (size_t i = 0; i < count; i++) {
        if (layout->commands_end - pos < 8) return CS_BAD_MACHO;
        size_t n = image_u32(image.data + pos + 4);
        if (n < 8 || (n & 7) || n > layout->commands_end - pos ||
            !image_command(&scan, pos, n)) return CS_BAD_MACHO;
        pos += n;
    }
    if (scan.encrypted) return CS_UNSUPPORTED;
    if (pos != layout->commands_end || !scan.has_text || !layout->linkedit_command ||
        scan.metadata_start < layout->linkedit_offset) return CS_BAD_MACHO;
    if (layout->signature_command &&
        (layout->signature_offset < layout->linkedit_offset ||
         layout->signature_offset < scan.metadata_end)) return CS_BAD_MACHO;
    if (scan.has_entry) {
        if (scan.entry >= layout->exec_limit ||
            scan.entry + layout->exec_base < layout->commands_end) return CS_BAD_MACHO;
        size_t entry = (size_t)(scan.entry + layout->exec_base);
        if (entry < layout->header_limit) layout->header_limit = entry;
    }
    *out = *layout;
    return CS_OK;
}

/* The caller has already copied everything preceding the new signature.
 * Inserting a command consumes only confirmed zero padding in that copy. */
static CsStatus image_patch(uint8_t *bytes, const CsImage *in,
                            size_t signature_offset, size_t signature_size) {
    if (!bytes || !in || !signature_size) return CS_INVALID_ARGUMENT;
    if (signature_offset > UINT32_MAX || signature_size > UINT32_MAX ||
        signature_offset > SIZE_MAX - signature_size) return CS_OVERFLOW;
    if (signature_offset < in->linkedit_offset ||
        signature_offset < in->commands_end) return CS_BAD_MACHO;
    uint8_t *segment = bytes + in->linkedit_command;
    uint64_t filesize = signature_offset - in->linkedit_offset + (uint64_t)signature_size;
    /* The segment follows arm64 virtual memory granularity, independent
     * of the signing page size chosen for the code directory. */
    uint64_t vmsize = (filesize + UINT64_C(16383)) & ~UINT64_C(16383);
    if (image_u64(segment + 24) > UINT64_MAX - vmsize) return CS_OVERFLOW;

    size_t command = in->signature_command;
    if (!command) {
        if (signature_offset - in->linkedit_offset < image_u64(segment + 48))
            return CS_BAD_MACHO;
        command = in->commands_end;
        if (command > in->header_limit || in->header_limit - command < 16 ||
            signature_offset - command < 16) return CS_NO_HEADER_SPACE;
        for (size_t i = 0; i < 16; i++)
            if (bytes[command + i]) return CS_NO_HEADER_SPACE;
        uint32_t count = image_u32(bytes + 16), length = image_u32(bytes + 20);
        if (length > UINT32_MAX - 16 || count == UINT32_MAX) return CS_OVERFLOW;
        image_write32(bytes + 16, count + 1);
        image_write32(bytes + 20, length + 16);
        image_write32(bytes + command, 0x1d);
        image_write32(bytes + command + 4, 16);
    } else if (signature_offset < in->signature_offset) {
        return CS_BAD_MACHO;
    }
    image_write32(bytes + command + 8, (uint32_t)signature_offset);
    image_write32(bytes + command + 12, (uint32_t)signature_size);
    image_write64(segment + 48, filesize);
    image_write64(segment + 32, vmsize);
    return CS_OK;
}

/* SUPERBLOB */

#define CS_SUPER_MAGIC        UINT32_C(0xfade0cc0)
#define CS_DIRECTORY_MAGIC    UINT32_C(0xfade0c02)
#define CS_REQUIREMENTS_MAGIC UINT32_C(0xfade0c01)
#define CS_REQUIREMENT_MAGIC  UINT32_C(0xfade0c00)
#define CS_XML_MAGIC          UINT32_C(0xfade7171)
#define CS_DER_MAGIC          UINT32_C(0xfade7172)
#define CS_WRAPPER_MAGIC      UINT32_C(0xfade0b01)

enum {
    CS_DIRECTORY = 0, CS_INFO = 1, CS_REQUIREMENTS = 2, CS_RESOURCES = 3,
    CS_XML = 5, CS_DER = 7, CS_WRAPPER = 0x10000,
    CS_ADHOC = 2, CS_LINKER_SIGNED = 0x20000,
    CS_EXEC_VERSION = 0x20400, CS_RUNTIME_VERSION = 0x20500, CS_HASH_SIZE = 32
};

const char *cs_status_string(CsStatus status) {
    switch (status) {
    case CS_OK: return "success";
    case CS_INVALID_ARGUMENT: return "invalid argument";
    case CS_NO_MEMORY: return "allocation failed";
    case CS_OVERFLOW: return "code signature size overflow";
    case CS_BAD_MACHO: return "malformed Mach-O image";
    case CS_UNSUPPORTED: return "unsupported image or signature format";
    case CS_NO_HEADER_SPACE: return "no room for LC_CODE_SIGNATURE";
    case CS_UNSIGNED: return "missing LC_CODE_SIGNATURE";
    case CS_BAD_SIGNATURE: return "malformed code signature";
    case CS_BAD_ENTITLEMENTS: return "invalid entitlements";
    case CS_BAD_REQUIREMENTS: return "invalid requirements set";
    case CS_PAGE_MISMATCH: return "code page digest mismatch";
    case CS_SLOT_MISMATCH: return "special slot digest mismatch";
    }
    return "unknown code signature status";
}

static bool cs_valid(CsBytes bytes) {
    return bytes.data || !bytes.size;
}

static bool cs_equal(CsBytes a, CsBytes b) {
    return a.size == b.size && (!a.size || !memcmp(a.data, b.data, a.size));
}

static bool cs_zero(const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; ++i) if (p[i]) return false;
    return true;
}

static CsBytes cs_payload(CsBytes blob) {
    return blob.size >= 8 ? (CsBytes){blob.data + 8, blob.size - 8} : (CsBytes){0};
}

/* A requirements set is itself an indexed collection of framed blobs.
 * Check framing and uniqueness here. Evaluating expressions is a policy task. */
static bool cs_requirements_valid(CsBytes bytes) {
    if (bytes.size < 12 || cs_get_be32(bytes.data) != CS_REQUIREMENTS_MAGIC ||
        cs_get_be32(bytes.data + 4) != bytes.size) return false;
    uint32_t count = cs_get_be32(bytes.data + 8);
    if (count > 5 || count > (bytes.size - 12) / 8) return false;
    size_t floor = 12 + 8 * count;
    unsigned seen = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *index = bytes.data + 12 + 8 * i;
        uint32_t type = cs_get_be32(index);
        size_t off = cs_get_be32(index + 4);
        if (!type || type > 5 || (seen & (1u << type)) || off < floor ||
            off > bytes.size - 12 || !cs_zero(bytes.data + floor, off - floor))
            return false;
        seen |= 1u << type;
        const uint8_t *blob = bytes.data + off;
        uint32_t n = cs_get_be32(blob + 4);
        if (cs_get_be32(blob) != CS_REQUIREMENT_MAGIC || n < 12 ||
            n > bytes.size - off || (cs_get_be32(blob + 8) == 1 && n < 16)) return false;
        floor = off + n;
    }
    return floor == bytes.size;
}

static size_t cs_header_size(uint32_t version) {
    if (version == CS_EXEC_VERSION) return 88;
    if (version == CS_RUNTIME_VERSION) return 96;
    return 0;
}

static void cs_index(uint8_t *blob, size_t index, uint32_t type, size_t offset) {
    cs_put_be32(blob + 12 + 8 * index, type);
    cs_put_be32(blob + 16 + 8 * index, (uint32_t)offset);
}

static void cs_frame(uint8_t *blob, uint32_t magic, size_t length) {
    cs_put_be32(blob, magic);
    cs_put_be32(blob + 4, (uint32_t)length);
}

static size_t cs_page_count(size_t size, uint32_t page) {
    return size / page + (size % page != 0);
}

/* A job either fills a new directory or compares an existing one. */
typedef struct CsPages {
    CsBytes code;
    uint32_t page;
    uint8_t *output;
    const uint8_t *expected;
    const uint8_t *pre_done;
    const uint8_t *pre_digests;
    size_t pre_count;
} CsPages;

static bool cs_page_range(const CsPages *job, size_t first, size_t end) {
    for (size_t i = first; i < end; ++i) {
        uint8_t digest[CS_HASH_SIZE];
        uint8_t *to = job->output ? job->output + i * CS_HASH_SIZE : digest;
        if (job->pre_done && i < job->pre_count && job->pre_done[i]) {
            memcpy(to, job->pre_digests + i * CS_HASH_SIZE, CS_HASH_SIZE);
        } else {
            size_t pos = i * job->page;
            size_t n = job->code.size - pos;
            if (n > job->page) n = job->page;
            cs_sha256((CsBytes){job->code.data + pos, n}, to);
        }
        if (job->expected && memcmp(to, job->expected + i * CS_HASH_SIZE, CS_HASH_SIZE))
            return false;
    }
    return true;
}

#ifdef CS_SYSTEM_DIGEST
enum { CS_PARALLEL_MIN = 1 * 1024 * 1024, CS_BATCH_BYTES = 256 * 1024, CS_MAX_WORKERS = 16 };

static size_t cs_worker_count(size_t count, size_t batch) {
    static atomic_size_t cached = 0;
    size_t n = atomic_load_explicit(&cached, memory_order_relaxed);
    if (!n) {
        int ncpu = 0;
        size_t sz = sizeof(ncpu);
        if (sysctlbyname("hw.perflevel0.logicalcpu", &ncpu, &sz, NULL, 0) != 0 || ncpu <= 0) {
            sz = sizeof(ncpu);
            if (sysctlbyname("hw.ncpu", &ncpu, &sz, NULL, 0) != 0 || ncpu <= 0) ncpu = 4;
        }
        if (ncpu > CS_MAX_WORKERS) ncpu = CS_MAX_WORKERS;
        n = (size_t)ncpu;
        atomic_store_explicit(&cached, n, memory_order_relaxed);
    }
    size_t batches = (count + batch - 1) / batch;
    return batches < n ? (batches ? batches : 1) : n;
}

typedef struct CsQueue {
    const CsPages *job;
    size_t count, batch;
    atomic_size_t next;
    atomic_bool mismatch;
} CsQueue;

/* Each batch owns its entire output range. Relaxed atomics allocate work
 * and allow early cancellation. Joining publishes all directory writes. */
static void *cs_worker(void *context) {
    CsQueue *q = context;
    while (!atomic_load_explicit(&q->mismatch, memory_order_relaxed)) {
        size_t first = atomic_fetch_add_explicit(&q->next, q->batch, memory_order_relaxed);
        if (first >= q->count) break;
        size_t end = first + q->batch;
        if (end > q->count) end = q->count;
        if (!cs_page_range(q->job, first, end)) {
            atomic_store_explicit(&q->mismatch, true, memory_order_relaxed);
            break;
        }
    }
    return NULL;
}

static bool cs_parallel_pages(const CsPages *job, size_t count) {
    size_t batch = CS_BATCH_BYTES / job->page;
    size_t workers = cs_worker_count(count, batch);
    if (workers <= 1) return cs_page_range(job, 0, count);
    CsQueue queue = {.job = job, .count = count, .batch = batch};
    atomic_init(&queue.next, 0);
    atomic_init(&queue.mismatch, false);
    pthread_t threads[CS_MAX_WORKERS - 1];
    size_t started = 0;
    /* If creation fails partway, the caller and available workers still
     * drain the queue. No thread or borrowed pointer escapes this call. */
    for (; started < workers - 1; ++started)
        if (pthread_create(&threads[started], NULL, cs_worker, &queue)) break;
    cs_worker(&queue);
    for (size_t i = 0; i < started; ++i) pthread_join(threads[i], NULL);
    return !atomic_load_explicit(&queue.mismatch, memory_order_relaxed);
}
#endif

static bool cs_process_pages(const CsPages *job) {
    size_t count = cs_page_count(job->code.size, job->page);
#ifdef CS_SYSTEM_DIGEST
    if (job->code.size >= CS_PARALLEL_MIN) return cs_parallel_pages(job, count);
#endif
    return cs_page_range(job, 0, count);
}

static void cs_hash_pages_pre(uint8_t *blob, CsBytes code,
                              const uint8_t *pre_done, const uint8_t *pre_digests,
                              size_t pre_count) {
    uint8_t *cd = blob + cs_get_be32(blob + 16);
    uint8_t *hashes = cd + cs_get_be32(cd + 16);
    cs_process_pages(&(CsPages){
        .code = code, .page = 1u << cd[39], .output = hashes,
        .pre_done = pre_done, .pre_digests = pre_digests, .pre_count = pre_count
    });
}

static void cs_hash_pages(uint8_t *blob, CsBytes code) {
    cs_hash_pages_pre(blob, code, NULL, NULL, 0);
}

/* CMS / PKCS#7 */

typedef struct CsLayoutMeta {
    size_t cd_offset, cd_len, wrapper_offset, wrapper_cap;
} CsLayoutMeta;

static bool cs_der_outer_valid(CsBytes bytes) {
    if (!bytes.data || bytes.size < 4 || bytes.data[0] != 0x30) return false;
    if (bytes.data[1] == 0x80) {
        /* Indefinite-length BER ContentInfo as emitted by CMSEncoder. */
        return bytes.data[bytes.size - 2] == 0x00 && bytes.data[bytes.size - 1] == 0x00;
    }
    CsBytes seq;
    return der_take(&bytes, 0x30, &seq) && !bytes.size;
}

#ifdef CS_HAS_CMS
static bool cs_oid_is(CsBytes oid, const uint8_t *expected, size_t len) {
    return oid.size == len && !memcmp(oid.data, expected, len);
}

/* Extract the subject Organizational Unit (OID 2.5.4.11) from a DER X.509
 * certificate as an optional CodeDirectory team identifier. */
static size_t cs_extract_team_id(CsBytes cert_der, char *out, size_t cap) {
    static const uint8_t oid_ou[] = {0x55, 0x04, 0x0b};
    if (!out || cap < 2) return 0;
    out[0] = 0;
    CsBytes input = cert_der, cert, tbs, field, subject;
    if (!der_take(&input, 0x30, &cert) || input.size) return 0;
    if (!der_take(&cert, 0x30, &tbs)) return 0;
    if (tbs.size && tbs.data[0] == 0xa0) {
        if (!der_take(&tbs, 0xa0, &field)) return 0;
    }
    /* serialNumber, signature, issuer, validity */
    if (!der_take(&tbs, 0x02, &field) ||
        !der_take(&tbs, 0x30, &field) ||
        !der_take(&tbs, 0x30, &field) ||
        !der_take(&tbs, 0x30, &field) ||
        !der_take(&tbs, 0x30, &subject)) return 0;
    while (subject.size) {
        CsBytes rdn;
        if (!der_take(&subject, 0x31, &rdn)) return 0;
        while (rdn.size) {
            CsBytes atv, oid, val;
            if (!der_take(&rdn, 0x30, &atv) || !der_take(&atv, 0x06, &oid)) return 0;
            if (!atv.size) return 0;
            uint8_t tag = atv.data[0];
            if (!der_take(&atv, tag, &val) || atv.size) return 0;
            if (!cs_oid_is(oid, oid_ou, sizeof(oid_ou))) continue;
            if (!val.size || val.size >= cap || val.size > 64) continue;
            if (tag != 0x0c && tag != 0x13 && tag != 0x16) continue;
            bool ascii = true;
            for (size_t i = 0; i < val.size; ++i) {
                if (val.data[i] < 0x20 || val.data[i] >= 0x7f) { ascii = false; break; }
            }
            if (!ascii) continue;
            memcpy(out, val.data, val.size);
            out[val.size] = 0;
            return val.size;
        }
    }
    return 0;
}

/* Convert a SEC1 ECPrivateKey DER structure into the raw X9.63 private key
 * format (04 || X || Y || D) expected by SecKeyCreateWithData. */
static bool cs_sec1_to_x963(CsBytes sec1, uint8_t **out, size_t *out_len) {
    *out = NULL;
    *out_len = 0;
    CsBytes input = sec1, seq, ver, priv, opt, bits;
    if (!der_take(&input, 0x30, &seq) || input.size) return false;
    if (!der_take(&seq, 0x02, &ver) || ver.size != 1 || ver.data[0] != 1) return false;
    if (!der_take(&seq, 0x04, &priv) || !priv.size || priv.size > 66) return false;
    if (seq.size && seq.data[0] == 0xa0) {
        if (!der_take(&seq, 0xa0, &opt)) return false;
    }
    if (!seq.size || seq.data[0] != 0xa1 || !der_take(&seq, 0xa1, &opt) ||
        !der_take(&opt, 0x03, &bits) || opt.size || bits.size < 4 ||
        bits.data[0] != 0 || bits.data[1] != 0x04) return false;
    size_t pub_len = bits.size - 1;
    if ((pub_len - 1) & 1) return false;
    size_t coord = (pub_len - 1) / 2;
    if (priv.size > coord) return false;
    size_t total = pub_len + coord;
    uint8_t *buf = calloc(1, total);
    if (!buf) return false;
    memcpy(buf, bits.data + 1, pub_len);
    memcpy(buf + pub_len + (coord - priv.size), priv.data, priv.size);
    *out = buf;
    *out_len = total;
    return true;
}

static SecKeyRef cs_import_private_key(CsBytes key_der, CsStatus *err) {
    static const uint8_t oid_rsa[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x01};
    static const uint8_t oid_ec[] = {0x2a, 0x86, 0x48, 0xce, 0x3d, 0x02, 0x01};
    CsBytes input = key_der, seq, ver;
    if (!der_take(&input, 0x30, &seq) || input.size || !der_take(&seq, 0x02, &ver) || !seq.size) {
        *err = CS_BAD_SIGNATURE;
        return NULL;
    }
    bool is_rsa = false;
    CsBytes raw = {0};
    uint8_t *owned = NULL;
    if (seq.data[0] == 0x30) {
        /* PKCS#8 PrivateKeyInfo */
        CsBytes alg, oid, pk;
        if (!der_take(&seq, 0x30, &alg) || !der_take(&alg, 0x06, &oid) ||
            !der_take(&seq, 0x04, &pk)) {
            *err = CS_BAD_SIGNATURE;
            return NULL;
        }
        if (cs_oid_is(oid, oid_rsa, sizeof(oid_rsa))) {
            is_rsa = true;
            raw = pk;
        } else if (cs_oid_is(oid, oid_ec, sizeof(oid_ec))) {
            size_t len = 0;
            if (!cs_sec1_to_x963(pk, &owned, &len)) {
                *err = CS_UNSUPPORTED;
                return NULL;
            }
            raw = (CsBytes){owned, len};
        } else {
            *err = CS_UNSUPPORTED;
            return NULL;
        }
    } else if (seq.data[0] == 0x02) {
        /* PKCS#1 RSAPrivateKey */
        is_rsa = true;
        raw = key_der;
    } else if (seq.data[0] == 0x04) {
        /* SEC1 ECPrivateKey */
        size_t len = 0;
        if (!cs_sec1_to_x963(key_der, &owned, &len)) {
            *err = CS_UNSUPPORTED;
            return NULL;
        }
        raw = (CsBytes){owned, len};
    } else {
        *err = CS_UNSUPPORTED;
        return NULL;
    }
    CFDataRef data = CFDataCreate(NULL, raw.data, (CFIndex)raw.size);
    free(owned);
    if (!data) {
        *err = CS_NO_MEMORY;
        return NULL;
    }
    const void *keys[] = { kSecAttrKeyType, kSecAttrKeyClass };
    const void *vals[] = { is_rsa ? kSecAttrKeyTypeRSA : kSecAttrKeyTypeECSECPrimeRandom,
                           kSecAttrKeyClassPrivate };
    CFDictionaryRef attrs = CFDictionaryCreate(NULL, keys, vals, 2,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFErrorRef cf_err = NULL;
    SecKeyRef key = attrs ? SecKeyCreateWithData(data, attrs, &cf_err) : NULL;
    if (cf_err) CFRelease(cf_err);
    if (attrs) CFRelease(attrs);
    CFRelease(data);
    if (!key) *err = CS_BAD_SIGNATURE;
    return key;
}

typedef struct CsCmsCtx {
    SecIdentityRef identity;
    SecCertificateRef leaf_cert;
    CFDataRef leaf_der;
    CFMutableArrayRef chain;
    uint8_t leaf_sha1[20];
    char team_id[65];
} CsCmsCtx;

static void cs_cms_close(CsCmsCtx *ctx) {
    if (!ctx) return;
    if (ctx->chain) CFRelease(ctx->chain);
    if (ctx->leaf_der) CFRelease(ctx->leaf_der);
    if (ctx->leaf_cert) CFRelease(ctx->leaf_cert);
    if (ctx->identity) CFRelease(ctx->identity);
    *ctx = (CsCmsCtx){0};
}

static bool cs_cms_append_unique(CsCmsCtx *ctx, SecCertificateRef cert) {
    CFDataRef der = SecCertificateCopyData(cert);
    if (!der) return false;
    bool dup = CFEqual(der, ctx->leaf_der);
    if (!dup) {
        CFIndex n = CFArrayGetCount(ctx->chain);
        for (CFIndex i = 0; i < n; ++i) {
            SecCertificateRef existing = (SecCertificateRef)CFArrayGetValueAtIndex(ctx->chain, i);
            CFDataRef ed = SecCertificateCopyData(existing);
            if (ed) {
                if (CFEqual(der, ed)) dup = true;
                CFRelease(ed);
            }
            if (dup) break;
        }
    }
    CFRelease(der);
    if (!dup) CFArrayAppendValue(ctx->chain, cert);
    return true;
}

static CsStatus cs_cms_open(const CsSigner *signer, CsCmsCtx *ctx) {
    *ctx = (CsCmsCtx){0};
    if (!signer || !cs_valid(signer->p12) || !cs_valid(signer->cert_der) ||
        !cs_valid(signer->key_der) || (signer->chain_count && !signer->chain_der))
        return CS_INVALID_ARGUMENT;
    bool use_p12 = signer->p12.size > 0;
    bool use_der = signer->cert_der.size > 0 || signer->key_der.size > 0;
    if (use_p12 == use_der) return CS_INVALID_ARGUMENT;
    if (use_der && (!signer->cert_der.size || !signer->key_der.size)) return CS_INVALID_ARGUMENT;
    if (signer->p12.size > (size_t)PTRDIFF_MAX || signer->cert_der.size > (size_t)PTRDIFF_MAX ||
        signer->key_der.size > (size_t)PTRDIFF_MAX) return CS_OVERFLOW;

    ctx->chain = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    if (!ctx->chain) return CS_NO_MEMORY;

    if (use_p12) {
#if defined(__MAC_OS_X_VERSION_MAX_ALLOWED) && __MAC_OS_X_VERSION_MAX_ALLOWED >= 150000
        if (__builtin_available(macOS 15.0, *)) {
            CFDataRef p12_data = CFDataCreate(NULL, signer->p12.data, (CFIndex)signer->p12.size);
            CFStringRef pass = CFStringCreateWithCString(
                NULL, signer->p12_password ? signer->p12_password : "", kCFStringEncodingUTF8);
            if (!p12_data || !pass) {
                if (p12_data) CFRelease(p12_data);
                if (pass) CFRelease(pass);
                cs_cms_close(ctx);
                return CS_NO_MEMORY;
            }
            const void *keys[] = { kSecImportExportPassphrase, kSecImportToMemoryOnly };
            const void *vals[] = { pass, kCFBooleanTrue };
            CFDictionaryRef opts = CFDictionaryCreate(NULL, keys, vals, 2,
                &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
            CFArrayRef items = NULL;
            OSStatus st = opts ? SecPKCS12Import(p12_data, opts, &items) : errSecAllocate;
            if (opts) CFRelease(opts);
            CFRelease(pass);
            CFRelease(p12_data);
            if (st != errSecSuccess || !items || CFArrayGetCount(items) < 1) {
                if (items) CFRelease(items);
                cs_cms_close(ctx);
                return CS_BAD_SIGNATURE;
            }
            CFDictionaryRef first = (CFDictionaryRef)CFArrayGetValueAtIndex(items, 0);
            SecIdentityRef id = (SecIdentityRef)CFDictionaryGetValue(first, kSecImportItemIdentity);
            if (!id) {
                CFRelease(items);
                cs_cms_close(ctx);
                return CS_BAD_SIGNATURE;
            }
            ctx->identity = (SecIdentityRef)CFRetain(id);
            if (SecIdentityCopyCertificate(ctx->identity, &ctx->leaf_cert) != errSecSuccess ||
                !ctx->leaf_cert) {
                CFRelease(items);
                cs_cms_close(ctx);
                return CS_BAD_SIGNATURE;
            }
            ctx->leaf_der = SecCertificateCopyData(ctx->leaf_cert);
            if (!ctx->leaf_der) {
                CFRelease(items);
                cs_cms_close(ctx);
                return CS_NO_MEMORY;
            }
            CFArrayRef imported_chain =
                (CFArrayRef)CFDictionaryGetValue(first, kSecImportItemCertChain);
            if (imported_chain) {
                CFIndex count = CFArrayGetCount(imported_chain);
                for (CFIndex i = 0; i < count; ++i) {
                    SecCertificateRef c = (SecCertificateRef)CFArrayGetValueAtIndex(imported_chain, i);
                    if (c) cs_cms_append_unique(ctx, c);
                }
            }
            CFRelease(items);
        } else {
            cs_cms_close(ctx);
            return CS_UNSUPPORTED;
        }
#else
        cs_cms_close(ctx);
        return CS_UNSUPPORTED;
#endif
    } else {
        ctx->leaf_der = CFDataCreate(NULL, signer->cert_der.data, (CFIndex)signer->cert_der.size);
        if (!ctx->leaf_der) {
            cs_cms_close(ctx);
            return CS_NO_MEMORY;
        }
        ctx->leaf_cert = SecCertificateCreateWithData(NULL, ctx->leaf_der);
        if (!ctx->leaf_cert) {
            cs_cms_close(ctx);
            return CS_BAD_SIGNATURE;
        }
        CsStatus key_err = CS_BAD_SIGNATURE;
        SecKeyRef priv = cs_import_private_key(signer->key_der, &key_err);
        if (!priv) {
            cs_cms_close(ctx);
            return key_err;
        }
        typedef SecIdentityRef (*SecIdentityCreateFn)(CFAllocatorRef, SecCertificateRef, SecKeyRef);
        SecIdentityCreateFn create_identity = NULL;
        void *sym = dlsym(RTLD_DEFAULT, "SecIdentityCreate");
        memcpy(&create_identity, &sym, sizeof(create_identity));
        ctx->identity = create_identity ? create_identity(NULL, ctx->leaf_cert, priv) : NULL;
        CFRelease(priv);
        if (!ctx->identity) {
            cs_cms_close(ctx);
            return CS_BAD_SIGNATURE;
        }
    }

    for (size_t i = 0; i < signer->chain_count; ++i) {
        CsBytes cb = signer->chain_der[i];
        if (!cb.data || !cb.size || cb.size > (size_t)PTRDIFF_MAX) {
            cs_cms_close(ctx);
            return CS_INVALID_ARGUMENT;
        }
        CFDataRef cd = CFDataCreate(NULL, cb.data, (CFIndex)cb.size);
        SecCertificateRef cert = cd ? SecCertificateCreateWithData(NULL, cd) : NULL;
        if (cd) CFRelease(cd);
        if (!cert) {
            cs_cms_close(ctx);
            return CS_BAD_SIGNATURE;
        }
        bool ok = cs_cms_append_unique(ctx, cert);
        CFRelease(cert);
        if (!ok) {
            cs_cms_close(ctx);
            return CS_NO_MEMORY;
        }
    }

    const uint8_t *leaf_ptr = CFDataGetBytePtr(ctx->leaf_der);
    size_t leaf_len = (size_t)CFDataGetLength(ctx->leaf_der);
    if (leaf_len <= UINT32_MAX) {
        CC_SHA1(leaf_ptr, (CC_LONG)leaf_len, ctx->leaf_sha1);
    } else {
        cs_cms_close(ctx);
        return CS_OVERFLOW;
    }
    cs_extract_team_id((CsBytes){leaf_ptr, leaf_len}, ctx->team_id, sizeof(ctx->team_id));
    return CS_OK;
}

static CsStatus cs_cms_sign_dir(const CsCmsCtx *ctx, CsBytes directory,
                                uint8_t **out, size_t *size) {
    if (out) *out = NULL;
    if (size) *size = 0;
    if (!ctx || !ctx->identity || !out || !size || !cs_valid(directory))
        return CS_INVALID_ARGUMENT;
    CMSEncoderRef enc = NULL;
    OSStatus st = CMSEncoderCreate(&enc);
    if (st == errSecSuccess)
        st = CMSEncoderSetSignerAlgorithm(enc, kCMSEncoderDigestAlgorithmSHA256);
    if (st == errSecSuccess)
        st = CMSEncoderSetHasDetachedContent(enc, true);
    if (st == errSecSuccess)
        st = CMSEncoderAddSigners(enc, ctx->identity);
    if (st == errSecSuccess)
        st = CMSEncoderSetCertificateChainMode(enc, kCMSCertificateChainWithRoot);
    if (st == errSecSuccess && ctx->chain && CFArrayGetCount(ctx->chain) > 0)
        st = CMSEncoderAddSupportingCerts(enc, ctx->chain);
    if (st == errSecSuccess)
        st = CMSEncoderAddSignedAttributes(enc, kCMSAttrSigningTime);
    if (st == errSecSuccess && directory.size)
        st = CMSEncoderUpdateContent(enc, directory.data, directory.size);
    CFDataRef cms = NULL;
    if (st == errSecSuccess)
        st = CMSEncoderCopyEncodedContent(enc, &cms);
    if (enc) CFRelease(enc);
    if (st != errSecSuccess || !cms) {
        if (cms) CFRelease(cms);
        return CS_BAD_SIGNATURE;
    }
    size_t cms_len = (size_t)CFDataGetLength(cms);
    if (cms_len > UINT32_MAX - 8) {
        CFRelease(cms);
        return CS_OVERFLOW;
    }
    uint8_t *wrapped = malloc(8 + cms_len);
    if (!wrapped) {
        CFRelease(cms);
        return CS_NO_MEMORY;
    }
    cs_frame(wrapped, CS_WRAPPER_MAGIC, 8 + cms_len);
    memcpy(wrapped + 8, CFDataGetBytePtr(cms), cms_len);
    CFRelease(cms);
    *out = wrapped;
    *size = 8 + cms_len;
    return CS_OK;
}

/* Build a minimal designated requirement binding the identifier and leaf
 * certificate SHA-1 digest:
 *   designated => identifier "<id>" and certificate leaf = H"<sha1>" */
static CsStatus cs_build_designated_req(const char *identifier, const uint8_t leaf_sha1[20],
                                        uint8_t **out, size_t *size) {
    size_t id_len = strlen(identifier);
    if (id_len > UINT32_MAX - 64) return CS_OVERFLOW;
    size_t id_pad = (id_len + 3) & ~(size_t)3;
    size_t req_len = 12 + 4 + 8 + id_pad + 12 + 20;
    size_t total = 20 + req_len;
    uint8_t *buf = calloc(1, total);
    if (!buf) return CS_NO_MEMORY;
    cs_frame(buf, CS_REQUIREMENTS_MAGIC, total);
    cs_put_be32(buf + 8, 1);
    cs_put_be32(buf + 12, 3); /* designated requirement */
    cs_put_be32(buf + 16, 20);
    uint8_t *req = buf + 20;
    cs_frame(req, CS_REQUIREMENT_MAGIC, req_len);
    cs_put_be32(req + 8, 1); /* expression */
    size_t p = 12;
    cs_put_be32(req + p, 6); p += 4; /* opAnd */
    cs_put_be32(req + p, 2); p += 4; /* opIdent */
    cs_put_be32(req + p, (uint32_t)id_len); p += 4;
    memcpy(req + p, identifier, id_len);
    p += id_pad;
    cs_put_be32(req + p, 4); p += 4; /* opAnchorHash */
    cs_put_be32(req + p, 0); p += 4; /* slot 0 = leaf */
    cs_put_be32(req + p, 20); p += 4;
    memcpy(req + p, leaf_sha1, 20);
    *out = buf;
    *size = total;
    return CS_OK;
}
#else
typedef struct CsCmsCtx {
    char team_id[1];
} CsCmsCtx;

static void cs_cms_close(CsCmsCtx *ctx) { (void)ctx; }
static CsStatus cs_cms_open(const CsSigner *signer, CsCmsCtx *ctx) {
    (void)ctx;
    if (!signer) return CS_INVALID_ARGUMENT;
    return CS_UNSUPPORTED;
}
static CsStatus cs_cms_sign_dir(const CsCmsCtx *ctx, CsBytes directory,
                                uint8_t **out, size_t *size) {
    (void)ctx; (void)directory;
    if (out) *out = NULL;
    if (size) *size = 0;
    return CS_UNSUPPORTED;
}
#endif

CsStatus cs_build_cms_wrapper(CsBytes directory, const CsSigner *signer,
                              uint8_t **out, size_t *size) {
    if (out) *out = NULL;
    if (size) *size = 0;
    if (!out || !size || !signer || !cs_valid(directory)) return CS_INVALID_ARGUMENT;
    CsCmsCtx ctx;
    CsStatus status = cs_cms_open(signer, &ctx);
    if (status != CS_OK) return status;
    status = cs_cms_sign_dir(&ctx, directory, out, size);
    cs_cms_close(&ctx);
    return status;
}

/* Write all fields except the page digests (and CMS bytes when cms_ctx is
 * supplied). This determines the final size before load commands that occupy
 * the first code page are updated. */
static CsStatus cs_layout_ex(size_t code_size, const CsOptions *options, const CsImage *image,
                             const CsCmsCtx *cms_ctx, size_t wrapper_cap,
                             uint8_t **out, size_t *size, CsLayoutMeta *meta) {
    static const uint8_t empty_set[] = {
        0xfa, 0xde, 0x0c, 0x01, 0, 0, 0, 12, 0, 0, 0, 0
    };
    if (!options || !options->identifier || !options->identifier[0] ||
        !cs_valid(options->requirements) || !cs_valid(options->info_plist) ||
        !cs_valid(options->resources) ||
        !cs_valid(options->entitlements_xml) || !cs_valid(options->entitlements_der))
        return CS_INVALID_ARGUMENT;
    uint32_t page = options->page_size ? options->page_size : 16384;
    uint32_t version = options->version ? options->version : CS_EXEC_VERSION;
    size_t header = cs_header_size(version);
    if (!header || (page != 4096 && page != 16384)) return CS_UNSUPPORTED;
    CsBytes info = options->info_plist;
    if (image && image->info_plist.data) {
        if (info.data && !cs_equal(info, image->info_plist)) return CS_SLOT_MISMATCH;
        info = image->info_plist;
    }
    CsBytes req = options->requirements, res = options->resources;
    CsBytes xml = options->entitlements_xml, der = options->entitlements_der;
    size_t id_size = strlen(options->identifier) + 1;
    size_t team_size = (cms_ctx && cms_ctx->team_id[0]) ? strlen(cms_ctx->team_id) + 1 : 0;
    size_t wrap_size = cms_ctx ? wrapper_cap : 8;
    if (wrap_size < 8) return CS_INVALID_ARGUMENT;
    if (code_size > UINT32_MAX || id_size > UINT32_MAX || team_size > UINT32_MAX ||
        req.size > UINT32_MAX || xml.size > UINT32_MAX - 8 || der.size > UINT32_MAX - 8 ||
        wrap_size > UINT32_MAX)
        return CS_OVERFLOW;
    uint8_t *gen_req = NULL;
    if (!req.size) {
#ifdef CS_HAS_CMS
        if (cms_ctx) {
            size_t rlen = 0;
            CsStatus rs = cs_build_designated_req(options->identifier, cms_ctx->leaf_sha1,
                                                  &gen_req, &rlen);
            if (rs != CS_OK) return rs;
            req = (CsBytes){gen_req, rlen};
        } else {
            req = (CsBytes){empty_set, sizeof(empty_set)};
        }
#else
        req = (CsBytes){empty_set, sizeof(empty_set)};
#endif
    }
    if (!cs_requirements_valid(req)) {
        free(gen_req);
        return CS_BAD_REQUIREMENTS;
    }
    uint8_t *generated = NULL;
    if (xml.size) {
        size_t length = 0;
        CsStatus status = cs_entitlements_der(xml, &generated, &length);
        if (status != CS_OK) { free(gen_req); return status; }
        CsBytes encoded = {generated, length};
        if (der.size && !cs_equal(der, encoded)) {
            free(generated);
            free(gen_req);
            return CS_BAD_ENTITLEMENTS;
        }
        der = encoded;
    } else if (der.size && !cs_der_valid(der)) {
        free(gen_req);
        return CS_BAD_ENTITLEMENTS;
    }
    size_t pages = cs_page_count(code_size, page);
    size_t slots = der.size ? CS_DER : (res.size ? CS_RESOURCES : CS_REQUIREMENTS);
    size_t count = 3 + (xml.size != 0) + (der.size != 0);
    size_t start = 12 + 8 * count;
    uint64_t cd_len = (uint64_t)header + id_size + team_size + CS_HASH_SIZE * (slots + pages);
    uint64_t total = start + cd_len + req.size + (xml.size ? 8 + xml.size : 0) +
                     (der.size ? UINT64_C(8) + der.size : 0) + wrap_size;
    if (total > UINT32_MAX) {
        free(generated);
        free(gen_req);
        return CS_OVERFLOW;
    }
    uint8_t *blob = calloc(1, (size_t)total);
    if (!blob) {
        free(generated);
        free(gen_req);
        return CS_NO_MEMORY;
    }
    cs_frame(blob, CS_SUPER_MAGIC, (size_t)total);
    cs_put_be32(blob + 8, (uint32_t)count);
    cs_index(blob, 0, CS_DIRECTORY, start);
    uint8_t *cd = blob + start;
    size_t hash_offset = header + id_size + team_size + CS_HASH_SIZE * slots;
    cs_frame(cd, CS_DIRECTORY_MAGIC, (size_t)cd_len);
    cs_put_be32(cd + 8, version);
    cs_put_be32(cd + 12, cms_ctx ? 0u : (uint32_t)CS_ADHOC);
    cs_put_be32(cd + 16, (uint32_t)hash_offset);
    cs_put_be32(cd + 20, (uint32_t)header);
    cs_put_be32(cd + 24, (uint32_t)slots);
    cs_put_be32(cd + 28, (uint32_t)pages);
    cs_put_be32(cd + 32, (uint32_t)code_size);
    cd[36] = CS_HASH_SIZE;
    cd[37] = 2; /* SHA-256 */
    cd[39] = page == 4096 ? 12 : 14;
    if (team_size) {
        cs_put_be32(cd + 48, (uint32_t)(header + id_size));
    }
    if (image) {
        cs_put_be64(cd + 64, image->exec_base);
        cs_put_be64(cd + 72, image->exec_limit);
        cs_put_be64(cd + 80, image->exec_flags);
    }
    memcpy(cd + header, options->identifier, id_size);
    if (team_size) memcpy(cd + header + id_size, cms_ctx->team_id, team_size);

    /* Special hashes count backwards from the first code hash. External
     * Info.plist and CodeResources are hashed without a blob header. */
    uint8_t *hashes = cd + hash_offset;
    if (info.data) cs_sha256(info, hashes - CS_INFO * CS_HASH_SIZE);
    size_t pos = start + (size_t)cd_len, index = 1;
    cs_index(blob, index++, CS_REQUIREMENTS, pos);
    memcpy(blob + pos, req.data, req.size);
    cs_sha256(req, hashes - CS_REQUIREMENTS * CS_HASH_SIZE);
    pos += req.size;
    if (res.data && res.size) cs_sha256(res, hashes - CS_RESOURCES * CS_HASH_SIZE);
    for (unsigned i = 0; i < 2; ++i) {
        CsBytes value = i ? der : xml;
        if (!value.size) continue;
        uint32_t slot = i ? CS_DER : CS_XML;
        cs_index(blob, index++, slot, pos);
        cs_frame(blob + pos, i ? CS_DER_MAGIC : CS_XML_MAGIC, 8 + value.size);
        memcpy(blob + pos + 8, value.data, value.size);
        cs_sha256((CsBytes){blob + pos, 8 + value.size}, hashes - slot * CS_HASH_SIZE);
        pos += 8 + value.size;
    }
    cs_index(blob, index, CS_WRAPPER, pos);
    cs_frame(blob + pos, CS_WRAPPER_MAGIC, wrap_size);
    if (meta) *meta = (CsLayoutMeta){start, (size_t)cd_len, pos, wrap_size};
    free(generated);
    free(gen_req);
    *out = blob;
    *size = (size_t)total;
    return CS_OK;
}

CsStatus cs_build_superblob(CsBytes code, const CsOptions *options, uint8_t **out, size_t *size) {
    if (out) *out = NULL;
    if (size) *size = 0;
    if (!out || !size || !options || !cs_valid(code)) return CS_INVALID_ARGUMENT;
    if (!options->signer) {
        CsStatus status = cs_layout_ex(code.size, options, NULL, NULL, 8, out, size, NULL);
        if (status == CS_OK) cs_hash_pages(*out, code);
        return status;
    }
    CsCmsCtx ctx;
    CsStatus status = cs_cms_open(options->signer, &ctx);
    if (status != CS_OK) return status;
    uint8_t *blob = NULL;
    size_t length = 0;
    CsLayoutMeta meta = {0};
    status = cs_layout_ex(code.size, options, NULL, &ctx, 8, &blob, &length, &meta);
    if (status != CS_OK) {
        cs_cms_close(&ctx);
        return status;
    }
    cs_hash_pages(blob, code);
    uint8_t *wrapper = NULL;
    size_t wrapper_len = 0;
    status = cs_cms_sign_dir(&ctx, (CsBytes){blob + meta.cd_offset, meta.cd_len},
                             &wrapper, &wrapper_len);
    cs_cms_close(&ctx);
    if (status != CS_OK) {
        free(blob);
        return status;
    }
    if (wrapper_len > UINT32_MAX - meta.wrapper_offset) {
        free(wrapper);
        free(blob);
        return CS_OVERFLOW;
    }
    size_t total = meta.wrapper_offset + wrapper_len;
    uint8_t *final_blob = realloc(blob, total);
    if (!final_blob) {
        free(wrapper);
        free(blob);
        return CS_NO_MEMORY;
    }
    memcpy(final_blob + meta.wrapper_offset, wrapper, wrapper_len);
    free(wrapper);
    cs_frame(final_blob, CS_SUPER_MAGIC, total);
    *out = final_blob;
    *size = total;
    return CS_OK;
}

CsStatus cs_sign_macho(CsBytes image, const CsOptions *options, uint8_t **out, size_t *size) {
    if (out) *out = NULL;
    if (size) *size = 0;
    if (!out || !size || !options) return CS_INVALID_ARGUMENT;
    CsImage in;
    CsStatus status = image_parse(image, &in);
    if (status != CS_OK) return status;
    size_t prefix = in.signature_command ? in.signature_offset : image.size;
    if (prefix > UINT32_MAX - 15) return CS_OVERFLOW;
    size_t offset = (prefix + 15) & ~(size_t)15;
    if (!options->signer) {
        uint8_t *blob = NULL;
        size_t length = 0;
        status = cs_layout_ex(offset, options, &in, NULL, 8, &blob, &length, NULL);
        if (status != CS_OK) return status;
        if (length > UINT32_MAX - 15 || length + 15 > SIZE_MAX - offset) {
            free(blob);
            return CS_OVERFLOW;
        }
        size_t reserved = (length + 15) & ~(size_t)15;
        uint8_t *result = malloc(offset + reserved);
        if (!result) {
            free(blob);
            return CS_NO_MEMORY;
        }
        memcpy(result, image.data, prefix);
        if (offset > prefix) memset(result + prefix, 0, offset - prefix);
        status = image_patch(result, &in, offset, reserved);
        if (status == CS_OK) {
            cs_hash_pages(blob, (CsBytes){result, offset});
            memcpy(result + offset, blob, length);
            if (reserved > length) memset(result + offset + length, 0, reserved - length);
            *out = result;
            *size = offset + reserved;
        } else {
            free(result);
        }
        free(blob);
        return status;
    }

    CsCmsCtx ctx;
    status = cs_cms_open(options->signer, &ctx);
    if (status != CS_OK) return status;
    /* Probe CMS wrapper length so LC_CODE_SIGNATURE can be sized once before
     * hashing page 0 and signing the finalized CodeDirectory. */
    static const uint8_t probe_msg[16] = {0};
    uint8_t *probe = NULL;
    size_t probe_len = 0;
    status = cs_cms_sign_dir(&ctx, (CsBytes){probe_msg, sizeof(probe_msg)}, &probe, &probe_len);
    free(probe);
    if (status != CS_OK) {
        cs_cms_close(&ctx);
        return status;
    }
    if (probe_len > UINT32_MAX - 128) {
        cs_cms_close(&ctx);
        return CS_OVERFLOW;
    }
    size_t wrapper_cap = probe_len + 128;
    for (int attempt = 0; attempt < 3; ++attempt) {
        uint8_t *blob = NULL;
        size_t length = 0;
        CsLayoutMeta meta = {0};
        status = cs_layout_ex(offset, options, &in, &ctx, wrapper_cap, &blob, &length, &meta);
        if (status != CS_OK) {
            cs_cms_close(&ctx);
            return status;
        }
        if (length > UINT32_MAX - 15 || length + 15 > SIZE_MAX - offset) {
            free(blob);
            cs_cms_close(&ctx);
            return CS_OVERFLOW;
        }
        size_t reserved = (length + 15) & ~(size_t)15;
        uint8_t *result = malloc(offset + reserved);
        if (!result) {
            free(blob);
            cs_cms_close(&ctx);
            return CS_NO_MEMORY;
        }
        memcpy(result, image.data, prefix);
        if (offset > prefix) memset(result + prefix, 0, offset - prefix);
        status = image_patch(result, &in, offset, reserved);
        if (status != CS_OK) {
            free(result);
            free(blob);
            cs_cms_close(&ctx);
            return status;
        }
        cs_hash_pages(blob, (CsBytes){result, offset});
        uint8_t *wrapper = NULL;
        size_t wrapper_len = 0;
        status = cs_cms_sign_dir(&ctx, (CsBytes){blob + meta.cd_offset, meta.cd_len},
                                 &wrapper, &wrapper_len);
        if (status != CS_OK) {
            free(result);
            free(blob);
            cs_cms_close(&ctx);
            return status;
        }
        if (wrapper_len <= meta.wrapper_cap) {
            size_t final_len = meta.wrapper_offset + wrapper_len;
            memcpy(blob + meta.wrapper_offset, wrapper, wrapper_len);
            free(wrapper);
            cs_frame(blob, CS_SUPER_MAGIC, final_len);
            memcpy(result + offset, blob, final_len);
            if (reserved > final_len) memset(result + offset + final_len, 0, reserved - final_len);
            free(blob);
            cs_cms_close(&ctx);
            *out = result;
            *size = offset + reserved;
            return CS_OK;
        }
        free(wrapper);
        free(result);
        free(blob);
        if (wrapper_len > UINT32_MAX - 128) {
            cs_cms_close(&ctx);
            return CS_OVERFLOW;
        }
        wrapper_cap = wrapper_len + 128;
    }
    cs_cms_close(&ctx);
    return CS_OVERFLOW;
}

CsStatus cs_sign_macho_inplace_prehashed(uint8_t *buf, size_t image_size, size_t capacity,
                                         const CsOptions *options,
                                         const uint8_t *pre_done, const uint8_t *pre_digests,
                                         size_t pre_count, size_t *size) {
    if (size) *size = 0;
    if (!buf || !size || !options) return CS_INVALID_ARGUMENT;
    if (options->signer) return CS_NO_MEMORY;
    CsImage in;
    CsStatus status = image_parse((CsBytes){buf, image_size}, &in);
    if (status != CS_OK) return status;
    size_t prefix = in.signature_command ? in.signature_offset : image_size;
    if (prefix > UINT32_MAX - 15) return CS_OVERFLOW;
    size_t offset = (prefix + 15) & ~(size_t)15;
    uint8_t *blob = NULL;
    size_t length = 0;
    status = cs_layout_ex(offset, options, &in, NULL, 8, &blob, &length, NULL);
    if (status != CS_OK) return status;
    if (length > UINT32_MAX - 15 || length + 15 > SIZE_MAX - offset) {
        free(blob);
        return CS_OVERFLOW;
    }
    size_t reserved = (length + 15) & ~(size_t)15;
    if (offset + reserved > capacity) {
        free(blob);
        return CS_NO_MEMORY;
    }
    if (offset > prefix) memset(buf + prefix, 0, offset - prefix);
    status = image_patch(buf, &in, offset, reserved);
    if (status == CS_OK) {
        cs_hash_pages_pre(blob, (CsBytes){buf, offset}, pre_done, pre_digests, pre_count);
        memcpy(buf + offset, blob, length);
        if (reserved > length) memset(buf + offset + length, 0, reserved - length);
        *size = offset + reserved;
    }
    free(blob);
    return status;
}

CsStatus cs_sign_macho_inplace(uint8_t *buf, size_t image_size, size_t capacity,
                               const CsOptions *options, size_t *size) {
    return cs_sign_macho_inplace_prehashed(buf, image_size, capacity, options, NULL, NULL, 0, size);
}

/* The index is separate from the CodeDirectory. Check every offset and
 * reject aliases, unclaimed bytes, and slots with the wrong framing. */
static CsStatus cs_unpack(CsBytes blob, CsBytes slots[CS_DER + 1], CsBytes *cms_out) {
    if (cms_out) *cms_out = (CsBytes){0};
    if (blob.size < 12 || cs_get_be32(blob.data) != CS_SUPER_MAGIC) return CS_BAD_SIGNATURE;
    size_t length = cs_get_be32(blob.data + 4), count = cs_get_be32(blob.data + 8);
    if (length < 12 || length > blob.size || !count || count > (length - 12) / 8 ||
        !cs_zero(blob.data + length, blob.size - length)) return CS_BAD_SIGNATURE;
    if (count > 5) return CS_UNSUPPORTED;
    size_t end = 12 + 8 * count;
    bool wrapper = false;
    for (size_t i = 0; i < count; ++i) {
        const uint8_t *entry = blob.data + 12 + i * 8;
        uint32_t slot = cs_get_be32(entry);
        size_t off = cs_get_be32(entry + 4);
        if (off < end || off > length - 8 || !cs_zero(blob.data + end, off - end))
            return CS_BAD_SIGNATURE;
        const uint8_t *p = blob.data + off;
        size_t n = cs_get_be32(p + 4);
        if (n < 8 || n > length - off) return CS_BAD_SIGNATURE;
        end = off + n;
        uint32_t magic;
        switch (slot) {
        case CS_DIRECTORY: magic = CS_DIRECTORY_MAGIC; break;
        case CS_REQUIREMENTS: magic = CS_REQUIREMENTS_MAGIC; break;
        case CS_XML: magic = CS_XML_MAGIC; break;
        case CS_DER: magic = CS_DER_MAGIC; break;
        case CS_WRAPPER:
            if (wrapper || cs_get_be32(p) != CS_WRAPPER_MAGIC) return CS_BAD_SIGNATURE;
            if (n > 8) {
                CsBytes cms = {p + 8, n - 8};
                if (!cs_der_outer_valid(cms)) return CS_BAD_SIGNATURE;
                if (cms_out) *cms_out = cms;
            }
            wrapper = true;
            continue;
        default: return CS_UNSUPPORTED;
        }
        if (slots[slot].data || cs_get_be32(p) != magic || n == 8) return CS_BAD_SIGNATURE;
        slots[slot] = (CsBytes){p, n};
    }
    if (end != length || !slots[CS_DIRECTORY].data) return CS_BAD_SIGNATURE;
    return CS_OK;
}

static CsStatus cs_check_values(const CsBytes slots[CS_DER + 1]) {
    if (slots[CS_REQUIREMENTS].size && !cs_requirements_valid(slots[CS_REQUIREMENTS]))
        return CS_BAD_REQUIREMENTS;
    CsBytes der = cs_payload(slots[CS_DER]);
    if (der.size && !cs_der_valid(der)) return CS_BAD_ENTITLEMENTS;
    CsBytes xml = cs_payload(slots[CS_XML]);
    if (xml.size) {
        uint8_t *encoded = NULL;
        size_t length = 0;
        CsStatus status = cs_entitlements_der(xml, &encoded, &length);
        if (status != CS_OK) return status;
        bool matches = !der.size || cs_equal(der, (CsBytes){encoded, length});
        free(encoded);
        if (!matches) return CS_BAD_ENTITLEMENTS;
    }
    return CS_OK;
}

static CsStatus cs_check_directory(CsBytes code, const CsBytes slots[CS_DER + 1],
                                   const CsImage *image, CsBytes cms, CsInfo *result) {
    const CsBytes dir = slots[CS_DIRECTORY];
    const uint8_t *cd = dir.data;
    if (dir.size < 88) return CS_BAD_SIGNATURE;
    uint32_t version = cs_get_be32(cd + 8), flags = cs_get_be32(cd + 12);
    size_t header = cs_header_size(version);
    if (!header || (!(flags & CS_ADHOC) && !cms.size) || cd[36] != CS_HASH_SIZE ||
        cd[37] != 2 || (cd[39] != 12 && cd[39] != 14)) return CS_UNSUPPORTED;
    if (dir.size < header) return CS_BAD_SIGNATURE;
    /* Only linear SHA-256 page tables and unencrypted inputs are supported. */
    if (!cs_zero(cd + 40, 8) || !cs_zero(cd + 52, 12) ||
        (version == CS_RUNTIME_VERSION && cs_get_be32(cd + 92)))
        return CS_UNSUPPORTED;
    uint32_t page = 1u << cd[39], pages = cs_get_be32(cd + 28), special = cs_get_be32(cd + 24);
    size_t hashes = cs_get_be32(cd + 16), id = cs_get_be32(cd + 20);
    size_t team = cs_get_be32(cd + 48);
    if (cs_get_be32(cd + 32) != code.size || pages != cs_page_count(code.size, page) ||
        special > CS_DER || hashes > dir.size || hashes < special * CS_HASH_SIZE ||
        (uint64_t)pages * CS_HASH_SIZE != dir.size - hashes) return CS_BAD_SIGNATURE;
    size_t names_end = hashes - special * CS_HASH_SIZE;
    if (id < header || id >= names_end || !cd[id] ||
        !memchr(cd + id, 0, names_end - id)) return CS_BAD_SIGNATURE;
    if (team && (team < header || team >= names_end || !cd[team] ||
        !memchr(cd + team, 0, names_end - team))) return CS_BAD_SIGNATURE;
    if (image) {
        uint64_t limit = cs_get_be64(cd + 72);
        /* Linker-produced directories can record only the used text bytes,
         * excluding the trailing virtual page padding. */
        if (cs_get_be64(cd + 64) != image->exec_base ||
            (flags & CS_LINKER_SIGNED ? limit > image->exec_limit : limit != image->exec_limit) ||
            (cs_get_be64(cd + 80) & 1) != image->exec_flags) return CS_BAD_SIGNATURE;
    }
    const uint8_t *table = cd + hashes;
    for (size_t i = 1; i <= CS_DER; ++i) {
        uint8_t expected[CS_HASH_SIZE] = {0};
        if (i > special) {
            if (slots[i].data) return CS_SLOT_MISMATCH;
            continue;
        }
        if (i == CS_RESOURCES && !slots[i].data) continue;
        if (slots[i].data) cs_sha256(slots[i], expected);
        if (memcmp(expected, table - CS_HASH_SIZE * i, CS_HASH_SIZE)) return CS_SLOT_MISMATCH;
    }
    if (!cs_process_pages(&(CsPages){.code = code, .page = page, .expected = table}))
        return CS_PAGE_MISMATCH;
    CsStatus status = cs_check_values(slots);
    if (status != CS_OK) return status;
    result->identifier = (const char *)cd + id;
    result->version = version;
    result->flags = flags;
    result->page_size = page;
    result->page_count = pages;
    result->special_count = special;
    result->requirements = slots[CS_REQUIREMENTS];
    result->entitlements_xml = cs_payload(slots[CS_XML]);
    result->entitlements_der = cs_payload(slots[CS_DER]);
    result->cms = cms;
    cs_sha256(dir, result->directory_hash);
    return CS_OK;
}

static CsStatus cs_verify(CsBytes code, CsBytes blob, CsBytes info_plist,
                          const CsImage *image, CsInfo *info) {
    if (!cs_valid(code) || !cs_valid(blob) || !cs_valid(info_plist)) return CS_INVALID_ARGUMENT;
    CsBytes slots[CS_DER + 1] = {{0}};
    CsBytes cms = {0};
    CsStatus status = cs_unpack(blob, slots, &cms);
    if (status != CS_OK) return status;
    if (image && image->info_plist.data) {
        if (info_plist.data && !cs_equal(info_plist, image->info_plist)) return CS_SLOT_MISMATCH;
        info_plist = image->info_plist;
    }
    slots[CS_INFO] = info_plist;
    CsInfo result = {.signature_offset = code.size, .signature_size = blob.size};
    status = cs_check_directory(code, slots, image, cms, &result);
    if (status == CS_OK && info) *info = result;
    return status;
}

CsStatus cs_verify_superblob(CsBytes code, CsBytes blob, CsBytes info_plist, CsInfo *info) {
    if (info) *info = (CsInfo){0};
    return cs_verify(code, blob, info_plist, NULL, info);
}

CsStatus cs_verify_macho(CsBytes image, CsBytes info_plist, CsInfo *info) {
    if (info) *info = (CsInfo){0};
    CsImage in;
    CsStatus status = image_parse(image, &in);
    if (status != CS_OK) return status;
    if (!in.signature_command) return CS_UNSIGNED;
    CsBytes code = {image.data, in.signature_offset};
    CsBytes blob = {image.data + in.signature_offset, in.signature_size};
    return cs_verify(code, blob, info_plist, &in, info);
}
