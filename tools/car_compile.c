#define _POSIX_C_SOURCE 200809L
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#include <compression.h>
#include <objc/message.h>
#include <objc/runtime.h>
extern void *objc_autoreleasePoolPush(void);
extern void objc_autoreleasePoolPop(void *);
#endif

#include "car_compile.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __APPLE__
#include <sys/sysctl.h>
#endif

/* ── CoreUI / BOM constants ───────────────────────────────────────────────── */

#define CAR_KEY_ELEMENT        1
#define CAR_KEY_PART           2
#define CAR_KEY_DIRECTION      4
#define CAR_KEY_APPEARANCE     7
#define CAR_KEY_DIM2           9
#define CAR_KEY_LOCALIZATION   13
#define CAR_KEY_SCALE          12
#define CAR_KEY_IDIOM          15
#define CAR_KEY_SUBTYPE        16
#define CAR_KEY_IDENTIFIER     17
#define CAR_KEY_SIZE_CLASS_H   20
#define CAR_KEY_SIZE_CLASS_V   21
#define CAR_KEY_GRAPHICS       22
#define CAR_KEY_MEMORY         23
#define CAR_KEY_DISPLAY_GAMUT  24
#define CAR_KEY_DEPLOY_TARGET  25
#define CAR_KEY_GLYPH_WEIGHT   26
#define CAR_KEY_GLYPH_SIZE     27

#define CAR_ELEMENT_STANDARD   85
#define CAR_PART_SYMBOL_VECTOR 59
#define CAR_PART_IMAGE         181
#define CAR_PART_COLOR         217
#define CAR_PART_MULTISIZED    218
#define CAR_PART_ICON_IMAGE    220
#define CAR_PART_ICON_STACK    245
#define CAR_PART_ICON_GROUP    246
#define CAR_PART_GRADIENT      247

#define CAR_LAYOUT_DATA        1000
#define CAR_LAYOUT_VECTOR      9
#define CAR_LAYOUT_IMAGE       12
#define CAR_LAYOUT_COLOR       1009
#define CAR_LAYOUT_MULTISIZED  1010
#define CAR_LAYOUT_SYMBOL_VEC  1017
#define CAR_LAYOUT_ICON_STACK  1019
#define CAR_LAYOUT_ICON_GROUP  1020
#define CAR_LAYOUT_GRADIENT    1021

#define CAR_CSI_FLAG_VECTOR      0x04u
#define CAR_CSI_FLAG_TEMPLATE    0x08u
#define CAR_CSI_FLAG_AUTO_INTENT 0x10u

#define CAR_APPEARANCE_ANY     0
#define CAR_APPEARANCE_DARK    1
#define CAR_APPEARANCE_HC_ANY  2
#define CAR_APPEARANCE_HC_DARK 3
#define CAR_APPEARANCE_LIGHT   4
#define CAR_APPEARANCE_HC_LGT  5
#define CAR_APPEARANCE_TINTED  10

#define CAR_CS_SRGB            1
#define CAR_CS_GRAY            2
#define CAR_CS_P3              3
#define CAR_CS_EXT_SRGB        4
#define CAR_CS_EXT_LINEAR_SRGB 5
#define CAR_CS_EXT_GRAY        6

#define CAR_MAX_BTREE_KEYS     256
#define CAR_MAX_DEPTH          32

/* ── Small growable byte buffer ───────────────────────────────────────────── */

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
    bool oom;
} ByteBuf;

static bool bb_reserve(ByteBuf *b, size_t need) {
    if (b->oom) return false;
    if (need <= b->cap) return true;
    size_t cap = b->cap ? b->cap : 256;
    while (cap < need) {
        if (cap > SIZE_MAX / 2) { b->oom = true; return false; }
        cap *= 2;
    }
    uint8_t *p = realloc(b->data, cap);
    if (!p) { b->oom = true; return false; }
    b->data = p;
    b->cap = cap;
    return true;
}

static bool bb_append(ByteBuf *b, const void *src, size_t n) {
    if (!n) return !b->oom;
    if (b->len > SIZE_MAX - n || !bb_reserve(b, b->len + n)) return false;
    memcpy(b->data + b->len, src, n);
    b->len += n;
    return true;
}

static bool bb_zeros(ByteBuf *b, size_t n) {
    if (!n) return !b->oom;
    if (b->len > SIZE_MAX - n || !bb_reserve(b, b->len + n)) return false;
    memset(b->data + b->len, 0, n);
    b->len += n;
    return true;
}

static void bb_u16le(ByteBuf *b, uint16_t v) {
    uint8_t t[2] = {(uint8_t)v, (uint8_t)(v >> 8)};
    bb_append(b, t, 2);
}

static void bb_u32le(ByteBuf *b, uint32_t v) {
    uint8_t t[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
    bb_append(b, t, 4);
}

static void bb_u32be(ByteBuf *b, uint32_t v) {
    uint8_t t[4] = {(uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v};
    bb_append(b, t, 4);
}

static void bb_u16be(ByteBuf *b, uint16_t v) {
    uint8_t t[2] = {(uint8_t)(v >> 8), (uint8_t)v};
    bb_append(b, t, 2);
}

static void bb_f32le(ByteBuf *b, float f) {
    uint32_t v;
    memcpy(&v, &f, 4);
    bb_u32le(b, v);
}

static void bb_f64le(ByteBuf *b, double d) {
    uint64_t v;
    memcpy(&v, &d, 8);
    uint8_t t[8];
    for (int i = 0; i < 8; ++i) t[i] = (uint8_t)(v >> (i * 8));
    bb_append(b, t, 8);
}

static void bb_free(ByteBuf *b) {
    free(b->data);
    b->data = NULL;
    b->len = b->cap = 0;
    b->oom = false;
}

static void set_msg(char *buf, size_t size, const char *fmt, ...) {
    if (!buf || !size) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, size, fmt, ap);
    va_end(ap);
}

static bool has_suffix_ci(const char *s, const char *suffix) {
    size_t sl = strlen(s), xl = strlen(suffix);
    return sl >= xl && strcasecmp(s + sl - xl, suffix) == 0;
}

static uint8_t *read_file_bytes(const char *path, size_t *out_len) {
    *out_len = 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) { close(fd); return NULL; }
    size_t sz = (size_t)st.st_size;
    uint8_t *buf = malloc(sz ? sz + 1 : 1);
    if (!buf) { close(fd); return NULL; }
    size_t off = 0;
    while (off < sz) {
        ssize_t n = read(fd, buf + off, sz - off);
        if (n < 0) { if (errno == EINTR) continue; free(buf); close(fd); return NULL; }
        if (n == 0) break;
        off += (size_t)n;
    }
    close(fd);
    buf[off] = '\0';
    *out_len = off;
    return buf;
}

/* ── Minimal JSON DOM for Contents.json ───────────────────────────────────── */

typedef enum { J_NULL, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ } JKind;

typedef struct JVal {
    JKind kind;
    union {
        bool b;
        double n;
        char *s;
        struct { struct JVal *items; size_t len; } arr;
        struct { char **keys; struct JVal *vals; size_t len; } obj;
    } u;
} JVal;

typedef struct {
    const char *p;
    const char *end;
    bool err;
    uint32_t depth;
} JParser;

static void jval_free(JVal *v) {
    if (!v) return;
    switch (v->kind) {
        case J_STR: free(v->u.s); break;
        case J_ARR:
            for (size_t i = 0; i < v->u.arr.len; ++i) jval_free(&v->u.arr.items[i]);
            free(v->u.arr.items);
            break;
        case J_OBJ:
            for (size_t i = 0; i < v->u.obj.len; ++i) {
                free(v->u.obj.keys[i]);
                jval_free(&v->u.obj.vals[i]);
            }
            free(v->u.obj.keys);
            free(v->u.obj.vals);
            break;
        default: break;
    }
    memset(v, 0, sizeof(*v));
}

static void jskip_ws(JParser *jp) {
    while (jp->p < jp->end) {
        unsigned char ch = (unsigned char)*jp->p;
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') jp->p++;
        else break;
    }
}

static bool jparse_hex4(JParser *jp, uint32_t *out) {
    if (jp->end - jp->p < 4) return false;
    uint32_t val = 0;
    for (int i = 0; i < 4; ++i) {
        unsigned char c = (unsigned char)jp->p[i];
        uint32_t d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = 10 + (c - 'a');
        else if (c >= 'A' && c <= 'F') d = 10 + (c - 'A');
        else return false;
        val = (val << 4) | d;
    }
    jp->p += 4;
    *out = val;
    return true;
}

static char *jparse_str_raw(JParser *jp) {
    if (jp->p >= jp->end || *jp->p != '"') { jp->err = true; return NULL; }
    jp->p++;
    ByteBuf b = {0};
    while (jp->p < jp->end && *jp->p != '"') {
        unsigned char ch = (unsigned char)*jp->p++;
        if (ch == '\\') {
            if (jp->p >= jp->end) { jp->err = true; bb_free(&b); return NULL; }
            unsigned char e = (unsigned char)*jp->p++;
            switch (e) {
                case '"': case '\\': case '/': bb_append(&b, &e, 1); break;
                case 'b': { char c = '\b'; bb_append(&b, &c, 1); break; }
                case 'f': { char c = '\f'; bb_append(&b, &c, 1); break; }
                case 'n': { char c = '\n'; bb_append(&b, &c, 1); break; }
                case 'r': { char c = '\r'; bb_append(&b, &c, 1); break; }
                case 't': { char c = '\t'; bb_append(&b, &c, 1); break; }
                case 'u': {
                    uint32_t cp = 0;
                    if (!jparse_hex4(jp, &cp)) { jp->err = true; bb_free(&b); return NULL; }
                    if (cp >= 0xd800 && cp <= 0xdbff && jp->end - jp->p >= 2 &&
                        jp->p[0] == '\\' && jp->p[1] == 'u') {
                        const char *saved = jp->p;
                        jp->p += 2;
                        uint32_t low = 0;
                        if (jparse_hex4(jp, &low) && low >= 0xdc00 && low <= 0xdfff)
                            cp = 0x10000 + ((cp - 0xd800) << 10) + (low - 0xdc00);
                        else
                            jp->p = saved;
                    }
                    uint8_t utf8[4];
                    size_t n = 0;
                    if (cp < 0x80) { utf8[0] = (uint8_t)cp; n = 1; }
                    else if (cp < 0x800) {
                        utf8[0] = (uint8_t)(0xc0 | (cp >> 6));
                        utf8[1] = (uint8_t)(0x80 | (cp & 0x3f));
                        n = 2;
                    } else if (cp < 0x10000) {
                        utf8[0] = (uint8_t)(0xe0 | (cp >> 12));
                        utf8[1] = (uint8_t)(0x80 | ((cp >> 6) & 0x3f));
                        utf8[2] = (uint8_t)(0x80 | (cp & 0x3f));
                        n = 3;
                    } else {
                        utf8[0] = (uint8_t)(0xf0 | (cp >> 18));
                        utf8[1] = (uint8_t)(0x80 | ((cp >> 12) & 0x3f));
                        utf8[2] = (uint8_t)(0x80 | ((cp >> 6) & 0x3f));
                        utf8[3] = (uint8_t)(0x80 | (cp & 0x3f));
                        n = 4;
                    }
                    bb_append(&b, utf8, n);
                    break;
                }
                default: jp->err = true; bb_free(&b); return NULL;
            }
        } else {
            bb_append(&b, &ch, 1);
        }
    }
    if (jp->p >= jp->end || *jp->p != '"') { jp->err = true; bb_free(&b); return NULL; }
    jp->p++;
    char nul = '\0';
    bb_append(&b, &nul, 1);
    if (b.oom) { jp->err = true; bb_free(&b); return NULL; }
    return (char *)b.data;
}

static bool jparse_val(JParser *jp, JVal *out) {
    memset(out, 0, sizeof(*out));
    if (++jp->depth > 64) { jp->err = true; return false; }
    jskip_ws(jp);
    if (jp->p >= jp->end) { jp->err = true; return false; }
    char c = *jp->p;
    bool ok = true;
    if (c == '"') {
        out->kind = J_STR;
        out->u.s = jparse_str_raw(jp);
        ok = (out->u.s != NULL);
    } else if (c == '{') {
        out->kind = J_OBJ;
        jp->p++;
        jskip_ws(jp);
        size_t cap = 0;
        if (jp->p < jp->end && *jp->p == '}') { jp->p++; }
        else {
            for (;;) {
                jskip_ws(jp);
                char *key = jparse_str_raw(jp);
                if (!key) { ok = false; break; }
                jskip_ws(jp);
                if (jp->p >= jp->end || *jp->p != ':') { free(key); ok = false; break; }
                jp->p++;
                JVal val;
                if (!jparse_val(jp, &val)) { free(key); ok = false; break; }
                if (out->u.obj.len == cap) {
                    size_t nc = cap ? cap * 2 : 8;
                    char **nk = realloc(out->u.obj.keys, nc * sizeof(*nk));
                    JVal *nv = realloc(out->u.obj.vals, nc * sizeof(*nv));
                    if (!nk || !nv) {
                        if (nk) out->u.obj.keys = nk;
                        if (nv) out->u.obj.vals = nv;
                        free(key); jval_free(&val); ok = false; break;
                    }
                    out->u.obj.keys = nk;
                    out->u.obj.vals = nv;
                    cap = nc;
                }
                out->u.obj.keys[out->u.obj.len] = key;
                out->u.obj.vals[out->u.obj.len] = val;
                out->u.obj.len++;
                jskip_ws(jp);
                if (jp->p < jp->end && *jp->p == ',') { jp->p++; continue; }
                if (jp->p < jp->end && *jp->p == '}') { jp->p++; break; }
                ok = false; break;
            }
        }
    } else if (c == '[') {
        out->kind = J_ARR;
        jp->p++;
        jskip_ws(jp);
        size_t cap = 0;
        if (jp->p < jp->end && *jp->p == ']') { jp->p++; }
        else {
            for (;;) {
                JVal item;
                if (!jparse_val(jp, &item)) { ok = false; break; }
                if (out->u.arr.len == cap) {
                    size_t nc = cap ? cap * 2 : 8;
                    JVal *ni = realloc(out->u.arr.items, nc * sizeof(*ni));
                    if (!ni) { jval_free(&item); ok = false; break; }
                    out->u.arr.items = ni;
                    cap = nc;
                }
                out->u.arr.items[out->u.arr.len++] = item;
                jskip_ws(jp);
                if (jp->p < jp->end && *jp->p == ',') { jp->p++; continue; }
                if (jp->p < jp->end && *jp->p == ']') { jp->p++; break; }
                ok = false; break;
            }
        }
    } else if (c == 't' && jp->end - jp->p >= 4 && !memcmp(jp->p, "true", 4)) {
        out->kind = J_BOOL; out->u.b = true; jp->p += 4;
    } else if (c == 'f' && jp->end - jp->p >= 5 && !memcmp(jp->p, "false", 5)) {
        out->kind = J_BOOL; out->u.b = false; jp->p += 5;
    } else if (c == 'n' && jp->end - jp->p >= 4 && !memcmp(jp->p, "null", 4)) {
        out->kind = J_NULL; jp->p += 4;
    } else if (c == '-' || (c >= '0' && c <= '9')) {
        char *endp = NULL;
        out->kind = J_NUM;
        out->u.n = strtod(jp->p, &endp);
        if (!endp || endp == jp->p) ok = false;
        else jp->p = endp;
    } else {
        ok = false;
    }
    jp->depth--;
    if (!ok) { jp->err = true; jval_free(out); }
    return ok;
}

static bool jparse_file(const char *path, JVal *out) {
    size_t len = 0;
    uint8_t *bytes = read_file_bytes(path, &len);
    if (!bytes) return false;
    JParser jp = {(const char *)bytes, (const char *)bytes + len, false, 0};
    bool ok = jparse_val(&jp, out);
    free(bytes);
    return ok;
}

static const JVal *jget(const JVal *obj, const char *key) {
    if (!obj || obj->kind != J_OBJ) return NULL;
    for (size_t i = 0; i < obj->u.obj.len; ++i)
        if (!strcmp(obj->u.obj.keys[i], key)) return &obj->u.obj.vals[i];
    return NULL;
}

static const char *jstr(const JVal *obj, const char *key) {
    const JVal *v = jget(obj, key);
    return (v && v->kind == J_STR) ? v->u.s : NULL;
}

static bool jbool(const JVal *obj, const char *key, bool def) {
    const JVal *v = jget(obj, key);
    return (v && v->kind == J_BOOL) ? v->u.b : def;
}

static double jnum(const JVal *v, double def) {
    if (!v) return def;
    if (v->kind == J_NUM) return v->u.n;
    if (v->kind == J_STR && v->u.s[0]) {
        const char *s = v->u.s;
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
            char *endp = NULL;
            unsigned long x = strtoul(s + 2, &endp, 16);
            if (endp && *endp == '\0') return (double)x / 255.0;
        }
        char *endp = NULL;
        double d = strtod(s, &endp);
        if (endp && *endp == '\0') return d;
    }
    return def;
}

/* ── Asset representation ─────────────────────────────────────────────────── */

typedef struct {
    char *name;
    uint16_t id;
} CarLocale;

typedef struct {
    char *name;
    uint16_t id;
    uint16_t part;
    uint16_t appearances_mask;
    uint16_t scales_mask;
    uint16_t idioms_mask;
    uint16_t gamuts_mask;
    uint16_t directions_mask;
    bool has_p3_gamut;
} CarFacet;

typedef struct {
    uint16_t appearance;
    uint16_t localization;
    uint16_t scale;
    uint16_t idiom;
    uint16_t gamut;
    uint16_t subtype;
    uint16_t direction;
    uint16_t size_class_h;
    uint16_t size_class_v;
    uint16_t memory;
    uint16_t graphics;
    uint16_t dim2;
    uint16_t deploy_target;
    uint16_t glyph_weight;
    uint16_t glyph_size;
    uint16_t identifier;
    uint16_t element;
    uint16_t part;
    ByteBuf csi;
} CarRendition;

typedef struct {
    bool present;
    uint32_t top, left, bottom, right;
} CarInsets;

typedef struct {
    uint8_t mode; /* 0=none, 1=3h, 2=3v, 3=9part */
    bool center_stretch;
    CarInsets caps;
} CarResizeSpec;

typedef struct {
    size_t facet_idx;
    uint16_t facet_id;
    char *asset_name;
    char *filename;
    char *file_path;
    bool is_svg, is_pdf, is_jpg, is_heic, is_png;
    bool preserve_vector;
    bool entry_compress;
    uint32_t base_flags;
    uint16_t loc_id, appearance, scale, idiom, gamut;
    uint16_t subtype, direction, size_class_h, size_class_v, memory, graphics;
    CarResizeSpec resize;
    CarInsets align_insets;
    /* Worker outputs (private per job slot). */
    CarRendition out_rends[4];
    size_t out_count;
    uint16_t out_scales_mask, out_idioms_mask, out_gamuts_mask;
    uint16_t out_appearances_mask, out_directions_mask;
    bool ok;
    bool is_fallback;
    char err[256];
} CarImageJob;

typedef struct {
    CarFacet *facets;
    size_t facet_count, facet_cap;
    CarLocale *locales;
    size_t locale_count, locale_cap;
    CarRendition *rends;
    size_t rend_count, rend_cap;
    CarImageJob *jobs;
    size_t job_count, job_cap;
    uint16_t appearances_seen; /* bitmask of CAR_APPEARANCE_* */
    bool has_p3_gamut;
    bool has_direction;
    bool has_size_class;
    bool has_hw_class;
    bool has_dim2;
    bool has_glyph;
    uint16_t next_id;
    CarCompileOptions opts;
    CarCompileStats stats;
    char fallback[256];
    char error[256];
} CarBuilder;

static void car_builder_free(CarBuilder *cb) {
    for (size_t i = 0; i < cb->facet_count; ++i) free(cb->facets[i].name);
    free(cb->facets);
    for (size_t i = 0; i < cb->locale_count; ++i) free(cb->locales[i].name);
    free(cb->locales);
    for (size_t i = 0; i < cb->rend_count; ++i) bb_free(&cb->rends[i].csi);
    free(cb->rends);
    for (size_t i = 0; i < cb->job_count; ++i) {
        free(cb->jobs[i].asset_name);
        free(cb->jobs[i].filename);
        free(cb->jobs[i].file_path);
        for (size_t r = 0; r < cb->jobs[i].out_count; ++r) bb_free(&cb->jobs[i].out_rends[r].csi);
    }
    free(cb->jobs);
}

static bool car_fallback(CarBuilder *cb, const char *fmt, ...) {
    if (!cb->fallback[0]) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(cb->fallback, sizeof(cb->fallback), fmt, ap);
        va_end(ap);
    }
    cb->stats.fallback_count++;
    return false;
}

static bool car_error(CarBuilder *cb, const char *fmt, ...) {
    if (!cb->error[0]) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(cb->error, sizeof(cb->error), fmt, ap);
        va_end(ap);
    }
    return false;
}

/* Deterministic 16-bit identifier for a facet name with collision avoidance. */
static uint16_t car_intern_facet(CarBuilder *cb, const char *raw_name, uint16_t part, CarFacet **out) {
    char nfc_buf[PATH_MAX];
    const char *name = raw_name;
#ifdef __APPLE__
    CFStringRef raw_cf = CFStringCreateWithCString(kCFAllocatorDefault, raw_name, kCFStringEncodingUTF8);
    if (raw_cf) {
        CFMutableStringRef mut = CFStringCreateMutableCopy(kCFAllocatorDefault, 0, raw_cf);
        CFRelease(raw_cf);
        if (mut) {
            CFStringNormalize(mut, kCFStringNormalizationFormD);
            if (CFStringGetCString(mut, nfc_buf, (CFIndex)sizeof(nfc_buf), kCFStringEncodingUTF8))
                name = nfc_buf;
            CFRelease(mut);
        }
    }
#endif
    for (size_t i = 0; i < cb->facet_count; ++i) {
        if (!strcmp(cb->facets[i].name, name)) {
            if (out) *out = &cb->facets[i];
            return cb->facets[i].id;
        }
    }
    uint32_t h = 2166136261u;
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p) {
        h ^= *p;
        h *= 16777619u;
    }
    uint16_t id = (uint16_t)((h ^ (h >> 16)) & 0xffffu);
    if (id == 0) id = 1;
    for (;;) {
        bool used = false;
        for (size_t i = 0; i < cb->facet_count; ++i) {
            if (cb->facets[i].id == id) { used = true; break; }
        }
        if (!used) break;
        id = (uint16_t)(id + 1u);
        if (id == 0) id = 1;
    }
    if (cb->facet_count == cb->facet_cap) {
        size_t nc = cb->facet_cap ? cb->facet_cap * 2 : 32;
        CarFacet *nf = realloc(cb->facets, nc * sizeof(*nf));
        if (!nf) { car_error(cb, "out of memory allocating facets"); return 0; }
        cb->facets = nf;
        cb->facet_cap = nc;
    }
    char *dup = strdup(name);
    if (!dup) { car_error(cb, "out of memory copying facet name"); return 0; }
    CarFacet *f = &cb->facets[cb->facet_count++];
    *f = (CarFacet){.name = dup, .id = id, .part = part};
    if (out) *out = f;
    return id;
}

static uint16_t car_intern_locale(CarBuilder *cb, const char *locale) {
    if (!locale || !locale[0]) return 0;
    for (size_t i = 0; i < cb->locale_count; ++i)
        if (!strcmp(cb->locales[i].name, locale)) return cb->locales[i].id;
    uint32_t h = 2166136261u;
    for (const unsigned char *p = (const unsigned char *)locale; *p; ++p) {
        h ^= *p;
        h *= 16777619u;
    }
    uint16_t id = (uint16_t)((h ^ (h >> 16)) & 0xffffu);
    if (id == 0) id = 1;
    for (;;) {
        bool used = false;
        for (size_t i = 0; i < cb->locale_count; ++i)
            if (cb->locales[i].id == id) { used = true; break; }
        if (!used) break;
        id = (uint16_t)(id + 1u);
        if (id == 0) id = 1;
    }
    if (cb->locale_count == cb->locale_cap) {
        size_t nc = cb->locale_cap ? cb->locale_cap * 2 : 8;
        CarLocale *nl = realloc(cb->locales, nc * sizeof(*nl));
        if (!nl) { car_error(cb, "out of memory allocating locales"); return 0; }
        cb->locales = nl;
        cb->locale_cap = nc;
    }
    char *dup = strdup(locale);
    if (!dup) { car_error(cb, "out of memory copying locale"); return 0; }
    cb->locales[cb->locale_count++] = (CarLocale){.name = dup, .id = id};
    return id;
}

static bool car_push_rendition(CarBuilder *cb, CarRendition r) {
    if (cb->rend_count == cb->rend_cap) {
        size_t nc = cb->rend_cap ? cb->rend_cap * 2 : 64;
        CarRendition *nr = realloc(cb->rends, nc * sizeof(*nr));
        if (!nr) { bb_free(&r.csi); return car_error(cb, "out of memory allocating renditions"); }
        cb->rends = nr;
        cb->rend_cap = nc;
    }
    cb->rends[cb->rend_count++] = r;
    cb->appearances_seen |= (uint16_t)(1u << r.appearance);
    if (r.gamut != 0) cb->has_p3_gamut = true;
    if (r.direction != 0) cb->has_direction = true;
    if (r.size_class_h != 0 || r.size_class_v != 0) cb->has_size_class = true;
    if (r.memory != 0 || r.graphics != 0) cb->has_hw_class = true;
    if (r.dim2 != 0) cb->has_dim2 = true;
    if (r.glyph_weight != 0 || r.glyph_size != 0 || r.deploy_target != 0) cb->has_glyph = true;
    cb->stats.renditions++;
    return true;
}

/* ── Attribute parsing helpers ────────────────────────────────────────────── */

static bool parse_idiom(const char *idiom, uint16_t *out) {
    if (!idiom || !strcasecmp(idiom, "universal")) { *out = 0; return true; }
    if (!strcasecmp(idiom, "iphone")) { *out = 1; return true; }
    if (!strcasecmp(idiom, "ipad")) { *out = 2; return true; }
    if (!strcasecmp(idiom, "tv")) { *out = 3; return true; }
    if (!strcasecmp(idiom, "car")) { *out = 4; return true; }
    if (!strcasecmp(idiom, "watch")) { *out = 5; return true; }
    if (!strcasecmp(idiom, "mac")) { *out = 0; return true; }
    return false;
}

static bool parse_appearances(const JVal *arr, uint16_t *out) {
    if (!arr) { *out = CAR_APPEARANCE_ANY; return true; }
    if (arr->kind != J_ARR) return false;
    bool dark = false, light = false, high_contrast = false;
    for (size_t i = 0; i < arr->u.arr.len; ++i) {
        const JVal *entry = &arr->u.arr.items[i];
        const char *ap = jstr(entry, "appearance");
        const char *val = jstr(entry, "value");
        if (!ap || !val) return false;
        if (!strcmp(ap, "luminosity")) {
            if (!strcmp(val, "dark")) dark = true;
            else if (!strcmp(val, "light")) light = true;
            else return false;
        } else if (!strcmp(ap, "contrast")) {
            if (!strcmp(val, "high")) high_contrast = true;
            else return false;
        } else {
            return false;
        }
    }
    if (dark && high_contrast) *out = CAR_APPEARANCE_HC_DARK;
    else if (light && high_contrast) *out = CAR_APPEARANCE_HC_LGT;
    else if (high_contrast) *out = CAR_APPEARANCE_HC_ANY;
    else if (dark) *out = CAR_APPEARANCE_DARK;
    else if (light) *out = CAR_APPEARANCE_LIGHT;
    else *out = CAR_APPEARANCE_ANY;
    return true;
}

static bool parse_scale(const char *s, uint16_t *out) {
    if (!s || !s[0]) { *out = 0; return true; }
    if (!strcmp(s, "1x")) { *out = 1; return true; }
    if (!strcmp(s, "2x")) { *out = 2; return true; }
    if (!strcmp(s, "3x")) { *out = 3; return true; }
    return false;
}

static bool parse_gamut(const char *s, uint16_t *out) {
    if (!s || !strcasecmp(s, "srgb")) { *out = 0; return true; }
    if (!strcasecmp(s, "display-p3") || !strcasecmp(s, "p3")) { *out = 1; return true; }
    return false;
}

static uint16_t parse_direction(const char *s) {
    if (!s) return 0;
    if (!strcasecmp(s, "right-to-left")) return 4;
    if (!strcasecmp(s, "left-to-right")) return 5;
    return 0;
}

static uint16_t parse_size_class(const char *s) {
    if (!s) return 0;
    if (!strcasecmp(s, "compact")) return 1;
    if (!strcasecmp(s, "regular")) return 2;
    return 0;
}

static uint16_t parse_memory_class(const char *s) {
    if (!s) return 0;
    if (!strcasecmp(s, "1GB")) return 1;
    if (!strcasecmp(s, "2GB")) return 2;
    if (!strcasecmp(s, "3GB")) return 3;
    if (!strcasecmp(s, "4GB")) return 6;
    if (!strcasecmp(s, "6GB")) return 7;
    if (!strcasecmp(s, "8GB")) return 8;
    if (!strcasecmp(s, "12GB")) return 9;
    if (!strcasecmp(s, "16GB")) return 10;
    return 0;
}

static uint16_t parse_graphics_class(const char *s) {
    if (!s) return 0;
    if (!strcasecmp(s, "metal1v2")) return 1;
    if (!strcasecmp(s, "metal2v2")) return 2;
    if (!strcasecmp(s, "metal5v1") || !strncasecmp(s, "apple", 5)) return 3;
    if (!strncasecmp(s, "metal", 5)) return 2;
    return 0;
}

static uint16_t parse_subtype(const char *s) {
    if (!s || !s[0]) return 0;
    char *endp = NULL;
    unsigned long v = strtoul(s, &endp, 10);
    if (endp && endp != s && v <= 65535ul) return (uint16_t)v;
    return 0;
}

static double parse_color_comp(const JVal *v, bool *ok) {
    if (!v) { *ok = false; return 0.0; }
    if (v->kind == J_NUM) return v->u.n;
    if (v->kind != J_STR || !v->u.s[0]) { *ok = false; return 0.0; }
    const char *s = v->u.s;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        char *endp = NULL;
        unsigned long x = strtoul(s + 2, &endp, 16);
        if (!endp || *endp != '\0') { *ok = false; return 0.0; }
        return (double)x / 255.0;
    }
    bool has_dot = strchr(s, '.') != NULL || strchr(s, 'e') != NULL || strchr(s, 'E') != NULL;
    char *endp = NULL;
    double d = strtod(s, &endp);
    if (!endp || *endp != '\0') { *ok = false; return 0.0; }
    if (!has_dot && d > 1.0 && d <= 255.0) return d / 255.0;
    return d;
}

/* ── CSI header writer ────────────────────────────────────────────────────── */

static void write_csi_header(ByteBuf *out, uint32_t flags, uint32_t width, uint32_t height,
                             uint32_t scale100, const char pixel_fmt[4], uint32_t cs_flags,
                             uint32_t layout, const char *name,
                             uint32_t tlv_len, uint32_t payload_len) {
    bb_append(out, "ISTC", 4);
    bb_u32le(out, 1); /* version */
    bb_u32le(out, flags);
    bb_u32le(out, width);
    bb_u32le(out, height);
    bb_u32le(out, scale100);
    bb_append(out, pixel_fmt, 4);
    bb_u32le(out, cs_flags);
    bb_u32le(out, 0); /* modtime */
    bb_u32le(out, layout);
    char nbuf[128];
    memset(nbuf, 0, sizeof(nbuf));
    if (name) {
        size_t nl = strlen(name);
        if (nl >= sizeof(nbuf)) nl = sizeof(nbuf) - 1;
        memcpy(nbuf, name, nl);
    }
    bb_append(out, nbuf, sizeof(nbuf));
    bb_u32le(out, tlv_len);
    bb_u32le(out, 1); /* bitmap_count */
    bb_u32le(out, 0);
    bb_u32le(out, payload_len);
}

/* ── Image dimension + decode helpers ─────────────────────────────────────── */

static bool jpeg_dimensions(const uint8_t *buf, size_t len, uint32_t *w, uint32_t *h) {
    if (len < 4 || buf[0] != 0xff || buf[1] != 0xd8) return false;
    size_t i = 2;
    while (i + 3 < len) {
        if (buf[i] != 0xff) { i++; continue; }
        while (i < len && buf[i] == 0xff) i++;
        if (i >= len) break;
        uint8_t marker = buf[i++];
        if (marker == 0xd9 || marker == 0xda) break;
        if (marker == 0x01 || (marker >= 0xd0 && marker <= 0xd7)) continue;
        if (i + 2 > len) break;
        uint16_t seg = (uint16_t)((buf[i] << 8) | buf[i + 1]);
        if (seg < 2 || i + seg > len) break;
        if ((marker >= 0xc0 && marker <= 0xc3) || (marker >= 0xc5 && marker <= 0xc7) ||
            (marker >= 0xc9 && marker <= 0xcb) || (marker >= 0xcd && marker <= 0xcf)) {
            if (seg >= 7) {
                *h = (uint32_t)((buf[i + 3] << 8) | buf[i + 4]);
                *w = (uint32_t)((buf[i + 5] << 8) | buf[i + 6]);
                return (*w > 0 && *h > 0);
            }
        }
        i += seg;
    }
    return false;
}

#ifdef __APPLE__
static bool decode_image_bgra(const uint8_t *bytes, size_t len,
                              uint32_t *out_w, uint32_t *out_h,
                              bool *out_opaque, bool *out_p3,
                              uint8_t **out_bgra, size_t *out_size) {
    *out_bgra = NULL;
    *out_size = 0;
    *out_opaque = false;
    *out_p3 = false;
    CFDataRef data = CFDataCreateWithBytesNoCopy(kCFAllocatorDefault, bytes, (CFIndex)len,
                                                 kCFAllocatorNull);
    if (!data) return false;
    CGImageSourceRef src = CGImageSourceCreateWithData(data, NULL);
    CFRelease(data);
    if (!src) return false;
    CGImageRef img = CGImageSourceCreateImageAtIndex(src, 0, NULL);
    CFRelease(src);
    if (!img) return false;

    size_t w = CGImageGetWidth(img);
    size_t h = CGImageGetHeight(img);
    if (w == 0 || h == 0 || w > 16384 || h > 16384) {
        CGImageRelease(img);
        return false;
    }
    CGColorSpaceRef src_cs = CGImageGetColorSpace(img);
    bool is_p3 = false;
    if (src_cs) {
        CFStringRef cs_name = CGColorSpaceGetName(src_cs);
        if (cs_name && CFStringCompare(cs_name, kCGColorSpaceDisplayP3, 0) == kCFCompareEqualTo)
            is_p3 = true;
    }
    size_t bpr = w * 4;
    size_t total = bpr * h;
    uint8_t *pixels = calloc(total, 1);
    if (!pixels) { CGImageRelease(img); return false; }

    CGColorSpaceRef dst_cs = CGColorSpaceCreateWithName(
        is_p3 ? kCGColorSpaceDisplayP3 : kCGColorSpaceSRGB);
    if (!dst_cs) dst_cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(
        pixels, w, h, 8, bpr, dst_cs,
        kCGBitmapByteOrder32Little | kCGImageAlphaPremultipliedFirst);
    CGColorSpaceRelease(dst_cs);
    if (!ctx) { free(pixels); CGImageRelease(img); return false; }
    CGContextDrawImage(ctx, CGRectMake(0, 0, (CGFloat)w, (CGFloat)h), img);
    CGContextRelease(ctx);
    CGImageRelease(img);

    bool opaque = true;
    for (size_t i = 3; i < total; i += 4) {
        if (pixels[i] != 255) { opaque = false; break; }
    }
    *out_w = (uint32_t)w;
    *out_h = (uint32_t)h;
    *out_opaque = opaque;
    *out_p3 = is_p3;
    *out_bgra = pixels;
    *out_size = total;
    return true;
}

static bool probe_image_meta(const uint8_t *bytes, size_t len, uint32_t *w, uint32_t *h,
                             uint32_t *out_exif_orient) {
    if (out_exif_orient) *out_exif_orient = 1;
    CFDataRef data = CFDataCreateWithBytesNoCopy(kCFAllocatorDefault, bytes, (CFIndex)len,
                                                 kCFAllocatorNull);
    if (!data) return false;
    CGImageSourceRef src = CGImageSourceCreateWithData(data, NULL);
    CFRelease(data);
    if (!src) return false;
    CFDictionaryRef props = CGImageSourceCopyPropertiesAtIndex(src, 0, NULL);
    CFRelease(src);
    if (!props) return false;
    CFNumberRef nw = CFDictionaryGetValue(props, kCGImagePropertyPixelWidth);
    CFNumberRef nh = CFDictionaryGetValue(props, kCGImagePropertyPixelHeight);
    CFNumberRef no = CFDictionaryGetValue(props, kCGImagePropertyOrientation);
    int iw = 0, ih = 0, io = 1;
    bool ok = nw && nh &&
              CFNumberGetValue(nw, kCFNumberIntType, &iw) &&
              CFNumberGetValue(nh, kCFNumberIntType, &ih) &&
              iw > 0 && ih > 0;
    if (no) CFNumberGetValue(no, kCFNumberIntType, &io);
    CFRelease(props);
    if (ok) {
        *w = (uint32_t)iw;
        *h = (uint32_t)ih;
        if (out_exif_orient && io >= 1 && io <= 8) *out_exif_orient = (uint32_t)io;
    }
    return ok;
}

static bool rasterize_pdf_bgra(const uint8_t *bytes, size_t len, uint32_t scale,
                               uint32_t *out_w, uint32_t *out_h,
                               bool *out_opaque, uint8_t **out_bgra, size_t *out_size) {
    *out_bgra = NULL;
    *out_size = 0;
    *out_opaque = false;
    CFDataRef data = CFDataCreateWithBytesNoCopy(kCFAllocatorDefault, bytes, (CFIndex)len,
                                                 kCFAllocatorNull);
    if (!data) return false;
    CGDataProviderRef prov = CGDataProviderCreateWithCFData(data);
    CFRelease(data);
    if (!prov) return false;
    CGPDFDocumentRef doc = CGPDFDocumentCreateWithProvider(prov);
    CGDataProviderRelease(prov);
    if (!doc) return false;
    CGPDFPageRef page = CGPDFDocumentGetPage(doc, 1);
    if (!page) { CGPDFDocumentRelease(doc); return false; }

    CGRect box = CGPDFPageGetBoxRect(page, kCGPDFCropBox);
    if (box.size.width <= 0 || box.size.height <= 0)
        box = CGPDFPageGetBoxRect(page, kCGPDFMediaBox);
    size_t w = (size_t)ceil(box.size.width * (double)scale);
    size_t h = (size_t)ceil(box.size.height * (double)scale);
    if (w == 0 || h == 0 || w > 8192 || h > 8192) {
        CGPDFDocumentRelease(doc);
        return false;
    }
    size_t bpr = w * 4;
    size_t total = bpr * h;
    uint8_t *pixels = calloc(total, 1);
    if (!pixels) { CGPDFDocumentRelease(doc); return false; }

    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    if (!cs) cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(
        pixels, w, h, 8, bpr, cs,
        kCGBitmapByteOrder32Little | kCGImageAlphaPremultipliedFirst);
    CGColorSpaceRelease(cs);
    if (!ctx) { free(pixels); CGPDFDocumentRelease(doc); return false; }
    CGContextScaleCTM(ctx, (CGFloat)scale, (CGFloat)scale);
    CGContextTranslateCTM(ctx, -box.origin.x, -box.origin.y);
    CGContextDrawPDFPage(ctx, page);
    CGContextRelease(ctx);
    CGPDFDocumentRelease(doc);

    bool opaque = true;
    for (size_t i = 3; i < total; i += 4) {
        if (pixels[i] != 255) { opaque = false; break; }
    }
    *out_w = (uint32_t)w;
    *out_h = (uint32_t)h;
    *out_opaque = opaque;
    *out_bgra = pixels;
    *out_size = total;
    return true;
}

typedef struct {
    uint32_t w, h;
    bool opaque;
    uint8_t *bgra;
    size_t size;
} RasterBuffer;

static bool rasterize_svg_multi(const uint8_t *bytes, size_t len,
                                const uint32_t *scales, size_t nscales,
                                RasterBuffer *outs) {
    memset(outs, 0, nscales * sizeof(*outs));
    void *pool = objc_autoreleasePoolPush();
    Class cls_data = objc_getClass("NSData");
    Class cls_image = objc_getClass("NSImage");
    Class cls_gc = objc_getClass("NSGraphicsContext");
    if (!cls_data || !cls_image || !cls_gc) {
        objc_autoreleasePoolPop(pool);
        return false;
    }
    id (*msg_data)(id, SEL, const void *, size_t) = (id (*)(id, SEL, const void *, size_t))objc_msgSend;
    id (*msg_alloc)(id, SEL) = (id (*)(id, SEL))objc_msgSend;
    id (*msg_init_data)(id, SEL, id) = (id (*)(id, SEL, id))objc_msgSend;
    CGSize (*msg_size)(id, SEL) = (CGSize (*)(id, SEL))objc_msgSend;
    id (*msg_gc_ctx)(id, SEL, CGContextRef, BOOL) = (id (*)(id, SEL, CGContextRef, BOOL))objc_msgSend;
    void (*msg_void)(id, SEL) = (void (*)(id, SEL))objc_msgSend;
    void (*msg_set_gc)(id, SEL, id) = (void (*)(id, SEL, id))objc_msgSend;
    void (*msg_draw)(id, SEL, CGRect) = (void (*)(id, SEL, CGRect))objc_msgSend;

    id data = msg_data((id)cls_data, sel_registerName("dataWithBytes:length:"), bytes, len);
    id img = data ? msg_init_data(msg_alloc((id)cls_image, sel_registerName("alloc")),
                                  sel_registerName("initWithData:"), data) : nil;
    if (!img) { objc_autoreleasePoolPop(pool); return false; }
    CGSize sz = msg_size(img, sel_registerName("size"));
    if (sz.width <= 0 || sz.height <= 0) { objc_autoreleasePoolPop(pool); return false; }

    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    if (!cs) cs = CGColorSpaceCreateDeviceRGB();
    bool ok = true;
    for (size_t i = 0; i < nscales; ++i) {
        size_t w = (size_t)ceil(sz.width * (double)scales[i]);
        size_t h = (size_t)ceil(sz.height * (double)scales[i]);
        if (w == 0 || h == 0 || w > 8192 || h > 8192) { ok = false; break; }
        size_t bpr = w * 4;
        size_t total = bpr * h;
        uint8_t *pixels = calloc(total, 1);
        if (!pixels) { ok = false; break; }
        CGContextRef ctx = CGBitmapContextCreate(
            pixels, w, h, 8, bpr, cs,
            kCGBitmapByteOrder32Little | kCGImageAlphaPremultipliedFirst);
        if (!ctx) { free(pixels); ok = false; break; }
        id gc = msg_gc_ctx((id)cls_gc, sel_registerName("graphicsContextWithCGContext:flipped:"), ctx, NO);
        msg_void((id)cls_gc, sel_registerName("saveGraphicsState"));
        msg_set_gc((id)cls_gc, sel_registerName("setCurrentContext:"), gc);
        msg_draw(img, sel_registerName("drawInRect:"), CGRectMake(0, 0, (CGFloat)w, (CGFloat)h));
        msg_void((id)cls_gc, sel_registerName("restoreGraphicsState"));
        CGContextRelease(ctx);
        bool opaque = true;
        for (size_t p = 3; p < total; p += 4) {
            if (pixels[p] != 255) { opaque = false; break; }
        }
        outs[i] = (RasterBuffer){.w = (uint32_t)w, .h = (uint32_t)h, .opaque = opaque,
                                 .bgra = pixels, .size = total};
    }
    CGColorSpaceRelease(cs);
    objc_autoreleasePoolPop(pool);
    if (!ok) {
        for (size_t i = 0; i < nscales; ++i) { free(outs[i].bgra); outs[i].bgra = NULL; }
    }
    return ok;
}

static bool rasterize_svg_bgra(const uint8_t *bytes, size_t len, uint32_t scale,
                               uint32_t *out_w, uint32_t *out_h,
                               bool *out_opaque, uint8_t **out_bgra, size_t *out_size) {
    RasterBuffer rb;
    if (!rasterize_svg_multi(bytes, len, &scale, 1, &rb)) {
        *out_bgra = NULL; *out_size = 0; *out_opaque = false;
        return false;
    }
    *out_w = rb.w; *out_h = rb.h; *out_opaque = rb.opaque;
    *out_bgra = rb.bgra; *out_size = rb.size;
    return true;
}
#endif

/* ── Asset set compilers ──────────────────────────────────────────────────── */

static bool resolve_system_color(const char *ref, double out_rgba[4]) {
    if (!ref) return false;
#ifdef __APPLE__
    void *pool = objc_autoreleasePoolPush();
    Class cls_color = objc_getClass("NSColor");
    if (cls_color) {
        SEL sel = sel_registerName(ref);
        if (((BOOL (*)(id, SEL, SEL))objc_msgSend)((id)cls_color, sel_registerName("respondsToSelector:"), sel)) {
            id col = ((id (*)(id, SEL))objc_msgSend)((id)cls_color, sel);
            Class cls_cs = objc_getClass("NSColorSpace");
            if (col && cls_cs) {
                id srgb = ((id (*)(id, SEL))objc_msgSend)((id)cls_cs, sel_registerName("sRGBColorSpace"));
                id conv = srgb ? ((id (*)(id, SEL, id))objc_msgSend)(col, sel_registerName("colorUsingColorSpace:"), srgb) : nil;
                if (conv) {
                    CGFloat r = 0, g = 0, b = 0, a = 1;
                    ((void (*)(id, SEL, CGFloat *, CGFloat *, CGFloat *, CGFloat *))objc_msgSend)(
                        conv, sel_registerName("getRed:green:blue:alpha:"), &r, &g, &b, &a);
                    out_rgba[0] = (double)r;
                    out_rgba[1] = (double)g;
                    out_rgba[2] = (double)b;
                    out_rgba[3] = (double)a;
                    objc_autoreleasePoolPop(pool);
                    return true;
                }
            }
        }
    }
    objc_autoreleasePoolPop(pool);
#endif
    static const struct { const char *name; double rgba[4]; } kSys[] = {
        {"systemBlueColor", {0.0, 0.478431, 1.0, 1.0}},
        {"systemRedColor", {1.0, 0.231373, 0.188235, 1.0}},
        {"systemGreenColor", {0.203922, 0.780392, 0.349020, 1.0}},
        {"systemOrangeColor", {1.0, 0.584314, 0.0, 1.0}},
        {"systemYellowColor", {1.0, 0.800000, 0.0, 1.0}},
        {"systemPinkColor", {1.0, 0.176471, 0.333333, 1.0}},
        {"systemPurpleColor", {0.686275, 0.321569, 0.870588, 1.0}},
        {"systemTealColor", {0.188235, 0.690196, 0.780392, 1.0}},
        {"systemIndigoColor", {0.345098, 0.337255, 0.839216, 1.0}},
        {"systemBrownColor", {0.635294, 0.517647, 0.368627, 1.0}},
        {"systemMintColor", {0.0, 0.780392, 0.745098, 1.0}},
        {"systemCyanColor", {0.196078, 0.678431, 0.901961, 1.0}},
        {"systemGrayColor", {0.556863, 0.556863, 0.576471, 1.0}},
        {"labelColor", {0.0, 0.0, 0.0, 1.0}},
        {"secondaryLabelColor", {0.235294, 0.235294, 0.262745, 0.6}},
        {"tertiaryLabelColor", {0.235294, 0.235294, 0.262745, 0.3}},
        {"systemBackgroundColor", {1.0, 1.0, 1.0, 1.0}},
        {"secondarySystemBackgroundColor", {0.949020, 0.949020, 0.968627, 1.0}},
        {"whiteColor", {1.0, 1.0, 1.0, 1.0}},
        {"blackColor", {0.0, 0.0, 0.0, 1.0}},
        {"clearColor", {0.0, 0.0, 0.0, 0.0}},
    };
    for (size_t i = 0; i < sizeof(kSys) / sizeof(kSys[0]); ++i) {
        if (!strcmp(ref, kSys[i].name)) {
            memcpy(out_rgba, kSys[i].rgba, sizeof(kSys[i].rgba));
            return true;
        }
    }
    return false;
}

static bool compile_colorset(CarBuilder *cb, const char *dir, const char *asset_name, bool scan_only) {
    char contents_path[PATH_MAX];
    snprintf(contents_path, sizeof(contents_path), "%s/Contents.json", dir);
    JVal root;
    if (!jparse_file(contents_path, &root))
        return car_error(cb, "invalid JSON in %s", contents_path);

    const JVal *colors = jget(&root, "colors");
    if (!colors || colors->kind != J_ARR || colors->u.arr.len == 0) {
        jval_free(&root);
        cb->stats.skipped_empty++;
        return true;
    }

    CarFacet *facet = NULL;
    uint16_t id = car_intern_facet(cb, asset_name, CAR_PART_COLOR, &facet);
    if (!id) { jval_free(&root); return false; }

    for (size_t i = 0; i < colors->u.arr.len; ++i) {
        const JVal *entry = &colors->u.arr.items[i];
        uint16_t idiom = 0, appearance = 0;
        uint16_t loc_id = car_intern_locale(cb, jstr(entry, "locale"));
        uint16_t subtype = parse_subtype(jstr(entry, "subtype"));
        if (!parse_idiom(jstr(entry, "idiom"), &idiom)) {
            jval_free(&root);
            return car_fallback(cb, "colorset '%s' uses unsupported idiom '%s'",
                                asset_name, jstr(entry, "idiom"));
        }
        if (!parse_appearances(jget(entry, "appearances"), &appearance)) {
            jval_free(&root);
            return car_fallback(cb, "colorset '%s' uses unsupported appearance", asset_name);
        }
        const JVal *color = jget(entry, "color");
        if (!color) continue; /* Empty appearance placeholder slot (e.g. {"idiom":"universal"}). */
        if (color->kind != J_OBJ) {
            jval_free(&root);
            return car_error(cb, "colorset '%s' has invalid color object", asset_name);
        }
        const char *ref_name = jstr(color, "reference");
        uint32_t cs_id = CAR_CS_SRGB;
        bool is_gray = false;
        double sys_rgba[4] = {0, 0, 0, 1};
        if (ref_name) {
            if (!resolve_system_color(ref_name, sys_rgba)) {
                jval_free(&root);
                return car_fallback(cb, "colorset '%s' unknown system color reference '%s'",
                                    asset_name, ref_name);
            }
            cs_id = 0x101u;
        } else {
            const char *cs_str = jstr(color, "color-space");
            if (!cs_str || !strcmp(cs_str, "srgb")) cs_id = CAR_CS_SRGB;
            else if (!strcmp(cs_str, "display-p3")) cs_id = CAR_CS_P3;
            else if (!strcmp(cs_str, "extended-srgb")) cs_id = CAR_CS_EXT_SRGB;
            else if (!strcmp(cs_str, "extended-linear-srgb")) cs_id = CAR_CS_EXT_LINEAR_SRGB;
            else if (!strcmp(cs_str, "gray-gamma-22")) { cs_id = CAR_CS_GRAY; is_gray = true; }
            else if (!strcmp(cs_str, "extended-gray")) { cs_id = CAR_CS_EXT_GRAY; is_gray = true; }
            else {
                jval_free(&root);
                return car_fallback(cb, "colorset '%s' uses unsupported color-space '%s'",
                                    asset_name, cs_str);
            }
            const JVal *comps = jget(color, "components");
            if (!comps || comps->kind != J_OBJ) {
                jval_free(&root);
                return car_error(cb, "colorset '%s' missing components", asset_name);
            }
        }
        if (scan_only) {
            cb->stats.renditions++;
            continue;
        }
        bool ok = true;
        ByteBuf payload = {0};
        bb_append(&payload, "RLOC", 4);
        bb_u32le(&payload, 1);
        bb_u32le(&payload, cs_id);
        if (ref_name) {
            bb_u32le(&payload, 4);
            for (int k = 0; k < 4; ++k) bb_f64le(&payload, sys_rgba[k]);
            /* Trailing system color reference name block expected by CoreUI. */
            bb_append(&payload, "RLOC", 4);
            bb_u32le(&payload, 1);
            bb_u32le(&payload, (uint32_t)strlen(ref_name));
            bb_append(&payload, ref_name, strlen(ref_name));
        } else {
            const JVal *comps = jget(color, "components");
            if (is_gray) {
                double w = parse_color_comp(jget(comps, "white"), &ok);
                double a = jget(comps, "alpha") ? parse_color_comp(jget(comps, "alpha"), &ok) : 1.0;
                bb_u32le(&payload, 2);
                bb_f64le(&payload, w);
                bb_f64le(&payload, a);
            } else {
                double r = parse_color_comp(jget(comps, "red"), &ok);
                double g = parse_color_comp(jget(comps, "green"), &ok);
                double b = parse_color_comp(jget(comps, "blue"), &ok);
                double a = jget(comps, "alpha") ? parse_color_comp(jget(comps, "alpha"), &ok) : 1.0;
                bb_u32le(&payload, 4);
                bb_f64le(&payload, r);
                bb_f64le(&payload, g);
                bb_f64le(&payload, b);
                bb_f64le(&payload, a);
            }
        }
        if (!ok || payload.oom) {
            bb_free(&payload);
            jval_free(&root);
            return car_error(cb, "colorset '%s' has invalid color components", asset_name);
        }

        ByteBuf tlv = {0};
        bb_u32le(&tlv, 1004); bb_u32le(&tlv, 8); bb_u32le(&tlv, 0); bb_f32le(&tlv, 0.0f);
        bb_u32le(&tlv, 1006); bb_u32le(&tlv, 4); bb_u32le(&tlv, 1);

        ByteBuf csi = {0};
        static const char zero_pf[4] = {0, 0, 0, 0};
        write_csi_header(&csi, 0, 0, 0, 0, zero_pf, 0, CAR_LAYOUT_COLOR,
                         asset_name, (uint32_t)tlv.len, (uint32_t)payload.len);
        bb_append(&csi, tlv.data, tlv.len);
        bb_append(&csi, payload.data, payload.len);
        bb_free(&tlv);
        bb_free(&payload);
        if (csi.oom) {
            bb_free(&csi);
            jval_free(&root);
            return car_error(cb, "out of memory building color rendition");
        }
        facet->scales_mask |= (uint16_t)(1u << 1);
        facet->idioms_mask |= (uint16_t)(1u << idiom);
        facet->gamuts_mask |= 1u;
        facet->appearances_mask |= (uint16_t)(1u << appearance);
        CarRendition rend = {
            .appearance = appearance,
            .localization = loc_id,
            .scale = 1,
            .idiom = idiom,
            .gamut = 0,
            .subtype = subtype,
            .identifier = id,
            .element = CAR_ELEMENT_STANDARD,
            .part = CAR_PART_COLOR,
            .csi = csi,
        };
        if (!car_push_rendition(cb, rend)) { jval_free(&root); return false; }
    }
    jval_free(&root);
    cb->stats.colorsets++;
    return true;
}

static uint32_t append_image_tlvs_spec(ByteBuf *tlv, uint32_t w, uint32_t h,
                                       CarResizeSpec res, CarInsets align,
                                       uint32_t bytes_per_row, uint32_t exif_orient) {
    /* TLV 1001: metrics (1, 3, or 9 slices in CoreUI bottom-left coordinate space) */
    uint32_t layout = CAR_LAYOUT_IMAGE;
    uint32_t cap_t = res.caps.top, cap_l = res.caps.left;
    uint32_t cap_b = res.caps.bottom, cap_r = res.caps.right;
    bool has_9part = (res.mode == 3), has_3h = (res.mode == 1), has_3v = (res.mode == 2);

    if (has_9part && cap_l + cap_r < w && cap_t + cap_b < h) {
        uint32_t mid_w = w - cap_l - cap_r;
        uint32_t mid_h = h - cap_t - cap_b;
        uint32_t rects[9][4] = {
            {0,     cap_b + mid_h, cap_l, cap_t}, /* top-left */
            {cap_l, cap_b + mid_h, mid_w, cap_t}, /* top-center */
            {cap_l + mid_w, cap_b + mid_h, cap_r, cap_t}, /* top-right */
            {0,     cap_b, cap_l, mid_h}, /* mid-left */
            {cap_l, cap_b, mid_w, mid_h}, /* center */
            {cap_l + mid_w, cap_b, cap_r, mid_h}, /* mid-right */
            {0,     0, cap_l, cap_b}, /* bottom-left */
            {cap_l, 0, mid_w, cap_b}, /* bottom-center */
            {cap_l + mid_w, 0, cap_r, cap_b}, /* bottom-right */
        };
        bb_u32le(tlv, 1001); bb_u32le(tlv, 4 + 9 * 16);
        bb_u32le(tlv, 9);
        for (int i = 0; i < 9; ++i)
            for (int j = 0; j < 4; ++j) bb_u32le(tlv, rects[i][j]);
        layout = 3; /* kCoreThemeNinePartImage */
    } else if (has_3h && cap_l + cap_r < w) {
        uint32_t mid_w = w - cap_l - cap_r;
        uint32_t rects[3][4] = {
            {0, 0, cap_l, h}, {cap_l, 0, mid_w, h}, {cap_l + mid_w, 0, cap_r, h}
        };
        bb_u32le(tlv, 1001); bb_u32le(tlv, 4 + 3 * 16);
        bb_u32le(tlv, 3);
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 4; ++j) bb_u32le(tlv, rects[i][j]);
        layout = 1; /* kCoreThemeThreePartHorizontal */
    } else if (has_3v && cap_t + cap_b < h) {
        uint32_t mid_h = h - cap_t - cap_b;
        uint32_t rects[3][4] = {
            {0, cap_b + mid_h, w, cap_t}, {0, cap_b, w, mid_h}, {0, 0, w, cap_b}
        };
        bb_u32le(tlv, 1001); bb_u32le(tlv, 4 + 3 * 16);
        bb_u32le(tlv, 3);
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 4; ++j) bb_u32le(tlv, rects[i][j]);
        layout = 2; /* kCoreThemeThreePartVertical */
    } else {
        bb_u32le(tlv, 1001); bb_u32le(tlv, 20);
        bb_u32le(tlv, 1); bb_u32le(tlv, 0); bb_u32le(tlv, 0);
        bb_u32le(tlv, w); bb_u32le(tlv, h);
    }

    /* TLV 1003: metrics box (including optional alignment-insets) */
    uint32_t ai_t = align.top, ai_l = align.left, ai_b = align.bottom, ai_r = align.right;
    uint32_t cw = (ai_l + ai_r < w) ? (w - ai_l - ai_r) : w;
    uint32_t ch = (ai_t + ai_b < h) ? (h - ai_t - ai_b) : h;
    bb_u32le(tlv, 1003); bb_u32le(tlv, 28);
    bb_u32le(tlv, 1);
    bb_u32le(tlv, ai_l); bb_u32le(tlv, ai_t);
    bb_u32le(tlv, ai_r); bb_u32le(tlv, ai_b);
    bb_u32le(tlv, cw); bb_u32le(tlv, ch);

    /* TLV 1004: blendMode + opacity */
    bb_u32le(tlv, 1004); bb_u32le(tlv, 8);
    bb_u32le(tlv, 0); bb_f32le(tlv, 1.0f);

    /* TLV 1006: exif orientation */
    bb_u32le(tlv, 1006); bb_u32le(tlv, 4);
    bb_u32le(tlv, exif_orient ? exif_orient : 1u);

    if (bytes_per_row > 0) {
        bb_u32le(tlv, 1007); bb_u32le(tlv, 4);
        bb_u32le(tlv, bytes_per_row);
    }
    return layout;
}

static uint32_t append_image_tlvs(ByteBuf *tlv, uint32_t w, uint32_t h,
                                  const JVal *resizing, const JVal *align_insets,
                                  uint32_t bytes_per_row, uint32_t exif_orient) {
    CarResizeSpec rs = {0};
    if (resizing && resizing->kind == J_OBJ) {
        const char *mode = jstr(resizing, "mode");
        const JVal *caps = jget(resizing, "cap-insets");
        if (caps) {
            rs.caps.present = true;
            rs.caps.top = (uint32_t)lround(jnum(jget(caps, "top"), 0.0));
            rs.caps.left = (uint32_t)lround(jnum(jget(caps, "left"), 0.0));
            rs.caps.bottom = (uint32_t)lround(jnum(jget(caps, "bottom"), 0.0));
            rs.caps.right = (uint32_t)lround(jnum(jget(caps, "right"), 0.0));
        }
        if (mode && !strcmp(mode, "9-part")) rs.mode = 3;
        else if (mode && !strcmp(mode, "3-part-horizontal")) rs.mode = 1;
        else if (mode && !strcmp(mode, "3-part-vertical")) rs.mode = 2;
    }
    CarInsets ai = {0};
    if (align_insets && align_insets->kind == J_OBJ) {
        ai.present = true;
        ai.top = (uint32_t)lround(jnum(jget(align_insets, "top"), 0.0));
        ai.left = (uint32_t)lround(jnum(jget(align_insets, "left"), 0.0));
        ai.bottom = (uint32_t)lround(jnum(jget(align_insets, "bottom"), 0.0));
        ai.right = (uint32_t)lround(jnum(jget(align_insets, "right"), 0.0));
    }
    return append_image_tlvs_spec(tlv, w, h, rs, ai, bytes_per_row, exif_orient);
}

static void build_dwar_payload(ByteBuf *payload, const uint8_t *bytes, size_t len,
                               bool compress) {
#ifdef __APPLE__
    if (compress && len >= 32) {
        size_t cap = len + 64;
        uint8_t *comp = malloc(cap);
        if (comp) {
            size_t out_n = compression_encode_buffer(comp, cap, bytes, len, NULL,
                                                     COMPRESSION_LZFSE);
            if (out_n > 0 && out_n < len) {
                bb_append(payload, "DWAR", 4);
                bb_u32le(payload, 1); /* LZFSE compressed raw data */
                bb_u32le(payload, (uint32_t)out_n);
                bb_append(payload, comp, out_n);
                free(comp);
                return;
            }
            free(comp);
        }
    }
#else
    (void)compress;
#endif
    bb_append(payload, "DWAR", 4);
    bb_u32le(payload, 0); /* uncompressed raw data */
    bb_u32le(payload, (uint32_t)len);
    bb_append(payload, bytes, len);
}

static void build_bitmap_payload(ByteBuf *payload, const uint8_t *bgra,
                                 uint32_t w, uint32_t h, bool opaque,
                                 bool allow_ga8, bool compress_bitmaps,
                                 const char **out_pf, uint32_t *out_cs_id,
                                 uint32_t *out_bpr) {
    size_t npix = (size_t)w * (size_t)h;
    size_t bgra_size = npix * 4;
    const uint8_t *src_bytes = bgra;
    size_t src_size = bgra_size;
    uint8_t *ga8_buf = NULL;
    const char *pf = "BGRA";
    uint32_t bpr = w * 4;

    if (allow_ga8 && npix > 0) {
        bool all_gray = true;
        for (size_t i = 0; i < bgra_size; i += 4) {
            if (bgra[i] != bgra[i + 1] || bgra[i + 1] != bgra[i + 2]) {
                all_gray = false;
                break;
            }
        }
        if (all_gray) {
            ga8_buf = malloc(npix * 2);
            if (ga8_buf) {
                for (size_t i = 0; i < npix; ++i) {
                    ga8_buf[i * 2 + 0] = bgra[i * 4 + 0]; /* gray */
                    ga8_buf[i * 2 + 1] = bgra[i * 4 + 3]; /* alpha */
                }
                src_bytes = ga8_buf;
                src_size = npix * 2;
                pf = " 8AG";
                bpr = w * 2;
                if (out_cs_id) *out_cs_id = 2;
            }
        }
    }
    if (out_pf) *out_pf = pf;
    if (out_bpr) *out_bpr = bpr;

    uint32_t mlec_flags = opaque ? 2u : 0u;
#ifdef __APPLE__
    size_t best_len = SIZE_MAX;
    uint32_t best_ct = 0;
    uint32_t best_ver = 0;
    uint8_t *best_data = NULL;

    /* Candidate 1: LZFSE-compressed BGRA or GA8 (ct=4, ver=0) */
    if (compress_bitmaps && src_size >= 64) {
        size_t cap = src_size + 64;
        uint8_t *comp = malloc(cap);
        if (comp) {
            size_t out_n = compression_encode_buffer(comp, cap, src_bytes, src_size, NULL,
                                                     COMPRESSION_LZFSE);
            if (out_n > 0 && out_n < src_size) {
                best_data = comp;
                best_len = out_n;
                best_ct = 4;
                best_ver = mlec_flags;
            } else {
                free(comp);
            }
        }
    }

    /* Candidate 2: Lossless bit-packed palette-img (ct=8, 0xcafef00d) + LZFSE
     * when <= 256 unique BGRA colors exist. Uses a tiny 512-slot hash table. */
    if (compress_bitmaps && strcmp(pf, "BGRA") == 0 && npix >= 16 && npix <= 4194304) {
        uint32_t pal[256];
        int16_t htab[512];
        memset(htab, -1, sizeof(htab));
        uint16_t pcnt = 0;
        bool fits = true;
        uint8_t *idx = malloc(npix);
        if (idx) {
            uint32_t prev_c = 0;
            uint8_t prev_i = 0;
            bool has_prev = false;
            for (size_t i = 0; i < npix; ++i) {
                uint32_t c;
                memcpy(&c, bgra + i * 4, 4);
                if (has_prev && c == prev_c) {
                    idx[i] = prev_i;
                    continue;
                }
                uint32_t slot = ((c * 2654435761u) >> 23) & 511u;
                int found = -1;
                while (htab[slot] >= 0) {
                    int pi = htab[slot];
                    if (pal[pi] == c) { found = pi; break; }
                    slot = (slot + 1u) & 511u;
                }
                if (found < 0) {
                    if (pcnt == 256) { fits = false; break; }
                    found = (int)pcnt;
                    pal[pcnt++] = c;
                    htab[slot] = (int16_t)found;
                }
                idx[i] = prev_i = (uint8_t)found;
                prev_c = c;
                has_prev = true;
            }
            if (fits && pcnt > 0) {
                unsigned bits = pcnt <= 2 ? 1u : (pcnt <= 4 ? 2u : (pcnt <= 16 ? 4u : 8u));
                unsigned ppw = 16u / bits; /* CoreUI packs indices MSB-first per LE uint16_t word */
                size_t row_words = ((size_t)w + ppw - 1) / ppw;
                size_t row_bytes = row_words * 2;
                size_t raw_len = 10 + (size_t)pcnt * 4 + row_bytes * (size_t)h;
                uint8_t *raw = calloc(raw_len, 1);
                if (raw) {
                    uint32_t magic = 0xcafef00du, pver = 1u;
                    memcpy(raw + 0, &magic, 4);
                    memcpy(raw + 4, &pver, 4);
                    memcpy(raw + 8, &pcnt, 2);
                    for (uint16_t j = 0; j < pcnt; ++j) {
                        uint8_t cb[4];
                        memcpy(cb, &pal[j], 4); /* B,G,R,A */
                        raw[10 + j * 4 + 0] = cb[3]; /* A */
                        raw[10 + j * 4 + 1] = cb[2]; /* R */
                        raw[10 + j * 4 + 2] = cb[1]; /* G */
                        raw[10 + j * 4 + 3] = cb[0]; /* B */
                    }
                    uint8_t *dst = raw + 10 + (size_t)pcnt * 4;
                    for (uint32_t y = 0; y < h; ++y) {
                        const uint8_t *src_row = idx + (size_t)y * w;
                        uint8_t *dst_row = dst + (size_t)y * row_bytes;
                        for (uint32_t x = 0; x < w; x += ppw) {
                            uint16_t wd = 0;
                            for (unsigned k = 0; k < ppw; ++k) {
                                uint16_t v = (x + k < w) ? (uint16_t)src_row[x + k] : 0u;
                                wd = (uint16_t)((wd << bits) | v);
                            }
                            size_t wi = (x / ppw) * 2;
                            dst_row[wi + 0] = (uint8_t)(wd & 0xffu);
                            dst_row[wi + 1] = (uint8_t)(wd >> 8);
                        }
                    }
                    size_t cap = raw_len + 64;
                    uint8_t *comp = malloc(cap);
                    if (comp) {
                        size_t out_n = compression_encode_buffer(comp, cap, raw, raw_len, NULL,
                                                                 COMPRESSION_LZFSE);
                        if (out_n > 0 && out_n < best_len && out_n < src_size) {
                            free(best_data);
                            best_data = comp;
                            best_len = out_n;
                            best_ct = 8; /* palette-img */
                            best_ver = mlec_flags;
                        } else {
                            free(comp);
                        }
                    }
                    free(raw);
                }
            }
            free(idx);
        }
    }

    if (best_data) {
        bb_append(payload, "MLEC", 4);
        bb_u32le(payload, best_ver);
        bb_u32le(payload, best_ct);
        bb_u32le(payload, (uint32_t)best_len);
        bb_append(payload, best_data, best_len);
        free(best_data);
        free(ga8_buf);
        return;
    }
#else
    (void)compress_bitmaps;
#endif
    bb_append(payload, "MLEC", 4);
    bb_u32le(payload, mlec_flags);
    bb_u32le(payload, 0); /* uncompressed */
    bb_u32le(payload, (uint32_t)src_size);
    bb_append(payload, src_bytes, src_size);
    free(ga8_buf);
}

/* Trim uniform interior stretch columns/rows down to 1px losslessly to match actool. */
static void trim_stretch_center_spec(uint8_t **io_bgra, uint32_t *io_w, uint32_t *io_h,
                                     CarResizeSpec res) {
    if (res.mode == 0 || !res.center_stretch) return;
    uint32_t t = res.caps.top, l = res.caps.left, b = res.caps.bottom, r = res.caps.right;
    uint32_t w = *io_w, h = *io_h;
    uint8_t *src = *io_bgra;

    bool trim_x = (res.mode == 1 || res.mode == 3) && (l + r + 1 < w);
    bool trim_y = (res.mode == 2 || res.mode == 3) && (t + b + 1 < h);
    if (trim_x) {
        uint32_t x1 = l, x2 = w - r;
        for (uint32_t y = 0; trim_x && y < h; ++y) {
            const uint8_t *ref = src + ((size_t)y * w + x1) * 4;
            for (uint32_t x = x1 + 1; x < x2; ++x) {
                if (memcmp(ref, src + ((size_t)y * w + x) * 4, 4) != 0) { trim_x = false; break; }
            }
        }
    }
    if (trim_y) {
        uint32_t y1 = t, y2 = h - b;
        for (uint32_t y = y1 + 1; trim_y && y < y2; ++y) {
            if (memcmp(src + (size_t)y1 * w * 4, src + (size_t)y * w * 4, (size_t)w * 4) != 0) {
                trim_y = false;
                break;
            }
        }
    }
    if (!trim_x && !trim_y) return;
    uint32_t nw = trim_x ? (l + 1 + r) : w;
    uint32_t nh = trim_y ? (t + 1 + b) : h;
    uint8_t *dst = malloc((size_t)nw * nh * 4);
    if (!dst) return;
    for (uint32_t ny = 0; ny < nh; ++ny) {
        uint32_t sy = (!trim_y || ny <= t) ? ny : (h - b + (ny - t - 1));
        for (uint32_t nx = 0; nx < nw; ++nx) {
            uint32_t sx = (!trim_x || nx <= l) ? nx : (w - r + (nx - l - 1));
            memcpy(dst + ((size_t)ny * nw + nx) * 4,
                   src + ((size_t)sy * w + sx) * 4, 4);
        }
    }
    free(src);
    *io_bgra = dst;
    *io_w = nw;
    *io_h = nh;
}

static void car_execute_image_job(CarImageJob *job) {
    size_t flen = 0;
    uint8_t *fbytes = read_file_bytes(job->file_path, &flen);
    if (!fbytes) {
        snprintf(job->err, sizeof(job->err), "cannot read image %s", job->file_path);
        return;
    }

    if (job->is_svg || job->is_pdf) {
        if (job->preserve_vector) {
            ByteBuf payload = {0};
            build_dwar_payload(&payload, fbytes, flen, job->entry_compress);
            ByteBuf tlv = {0};
            bb_u32le(&tlv, 1004); bb_u32le(&tlv, 8); bb_u32le(&tlv, 0); bb_f32le(&tlv, 1.0f);
            bb_u32le(&tlv, 1006); bb_u32le(&tlv, 4); bb_u32le(&tlv, 1);
            ByteBuf csi = {0};
            const char *pf = job->is_svg ? " GVS" : " FDP";
            write_csi_header(&csi, CAR_CSI_FLAG_VECTOR | job->base_flags, 0, 0, 0, pf, 0,
                             CAR_LAYOUT_VECTOR, job->filename,
                             (uint32_t)tlv.len, (uint32_t)payload.len);
            bb_append(&csi, tlv.data, tlv.len);
            bb_append(&csi, payload.data, payload.len);
            bb_free(&tlv); bb_free(&payload);
            if (csi.oom) {
                bb_free(&csi); free(fbytes);
                snprintf(job->err, sizeof(job->err), "out of memory building vector rendition");
                return;
            }
            job->out_scales_mask |= 1u;
            job->out_idioms_mask |= (uint16_t)(1u << job->idiom);
            job->out_gamuts_mask |= (uint16_t)(1u << job->gamut);
            job->out_appearances_mask |= (uint16_t)(1u << job->appearance);
            job->out_directions_mask |= (uint16_t)(1u << job->direction);
            job->out_rends[job->out_count++] = (CarRendition){
                .appearance = job->appearance, .localization = job->loc_id,
                .scale = 0, .idiom = job->idiom, .gamut = job->gamut,
                .subtype = job->subtype, .direction = job->direction,
                .size_class_h = job->size_class_h, .size_class_v = job->size_class_v,
                .memory = job->memory, .graphics = job->graphics,
                .identifier = job->facet_id,
                .element = CAR_ELEMENT_STANDARD, .part = CAR_PART_IMAGE,
                .csi = csi,
            };
        }
#ifdef __APPLE__
        uint32_t scales[3] = {1, 2, 3};
        size_t nscales = job->scale ? 1 : 3;
        if (job->scale) scales[0] = job->scale;
        RasterBuffer rbufs[3] = {0};
        bool ok_all = true;
        if (job->is_svg) {
            ok_all = rasterize_svg_multi(fbytes, flen, scales, nscales, rbufs);
        } else {
            for (size_t si = 0; si < nscales; ++si) {
                if (!rasterize_pdf_bgra(fbytes, flen, scales[si], &rbufs[si].w, &rbufs[si].h,
                                        &rbufs[si].opaque, &rbufs[si].bgra, &rbufs[si].size)) {
                    ok_all = false;
                    break;
                }
            }
        }
        if (!ok_all) {
            for (size_t si = 0; si < nscales; ++si) free(rbufs[si].bgra);
            free(fbytes);
            job->is_fallback = true;
            snprintf(job->err, sizeof(job->err),
                     "failed to rasterize vector '%s' in imageset '%s'",
                     job->filename, job->asset_name);
            return;
        }
        for (size_t si = 0; si < nscales; ++si) {
            uint32_t w = rbufs[si].w, h = rbufs[si].h;
            bool opaque = rbufs[si].opaque;
            uint8_t *bgra = rbufs[si].bgra;
            ByteBuf payload = {0};
            const char *out_pf = "BGRA";
            uint32_t out_cs = 1, out_bpr = w * 4;
            build_bitmap_payload(&payload, bgra, w, h, opaque, !job->gamut,
                                 job->entry_compress, &out_pf, &out_cs, &out_bpr);
            free(bgra);
            rbufs[si].bgra = NULL;
            ByteBuf tlv = {0};
            uint32_t layout = append_image_tlvs_spec(&tlv, w, h, job->resize,
                                                     job->align_insets, out_bpr, 1);
            ByteBuf csi = {0};
            write_csi_header(&csi, job->base_flags, w, h, scales[si] * 100, out_pf, out_cs,
                             layout, job->filename,
                             (uint32_t)tlv.len, (uint32_t)payload.len);
            bb_append(&csi, tlv.data, tlv.len);
            bb_append(&csi, payload.data, payload.len);
            bb_free(&tlv); bb_free(&payload);
            if (csi.oom) {
                for (size_t ri = si + 1; ri < nscales; ++ri) free(rbufs[ri].bgra);
                bb_free(&csi); free(fbytes);
                snprintf(job->err, sizeof(job->err), "out of memory building rasterized vector");
                return;
            }
            job->out_scales_mask |= (uint16_t)(1u << scales[si]);
            job->out_idioms_mask |= (uint16_t)(1u << job->idiom);
            job->out_gamuts_mask |= (uint16_t)(1u << job->gamut);
            job->out_appearances_mask |= (uint16_t)(1u << job->appearance);
            job->out_directions_mask |= (uint16_t)(1u << job->direction);
            job->out_rends[job->out_count++] = (CarRendition){
                .appearance = job->appearance, .localization = job->loc_id,
                .scale = (uint16_t)scales[si], .idiom = job->idiom, .gamut = job->gamut,
                .subtype = job->subtype, .direction = job->direction,
                .size_class_h = job->size_class_h, .size_class_v = job->size_class_v,
                .memory = job->memory, .graphics = job->graphics,
                .identifier = job->facet_id,
                .element = CAR_ELEMENT_STANDARD, .part = CAR_PART_IMAGE,
                .csi = csi,
            };
        }
        free(fbytes);
        job->ok = true;
#else
        free(fbytes);
        job->is_fallback = true;
        snprintf(job->err, sizeof(job->err), "vector '%s' requires macOS rasterizer", job->filename);
#endif
    } else if (job->is_jpg || job->is_heic) {
        uint32_t w = 0, h = 0, exif_orient = 1;
        bool got_dim = false;
#ifdef __APPLE__
        got_dim = probe_image_meta(fbytes, flen, &w, &h, &exif_orient);
#endif
        if (!got_dim && job->is_jpg) got_dim = jpeg_dimensions(fbytes, flen, &w, &h);
        if (!got_dim) {
            free(fbytes);
            job->is_fallback = true;
            snprintf(job->err, sizeof(job->err), "cannot determine dimensions of '%s'", job->filename);
            return;
        }
        ByteBuf payload = {0};
        bb_append(&payload, "DWAR", 4);
        bb_u32le(&payload, 0);
        bb_u32le(&payload, (uint32_t)flen);
        bb_append(&payload, fbytes, flen);
        free(fbytes);

        ByteBuf tlv = {0};
        uint32_t layout = append_image_tlvs_spec(&tlv, w, h, job->resize,
                                                 job->align_insets, 0, exif_orient);
        ByteBuf csi = {0};
        const char *pf = job->is_jpg ? "GEPJ" : "FIEH";
        uint16_t eff_scale = job->scale ? job->scale : 1;
        write_csi_header(&csi, job->base_flags, 0, 0, (uint32_t)eff_scale * 100, pf,
                         job->gamut ? 3 : 0, layout, job->filename,
                         (uint32_t)tlv.len, (uint32_t)payload.len);
        bb_append(&csi, tlv.data, tlv.len);
        bb_append(&csi, payload.data, payload.len);
        bb_free(&tlv); bb_free(&payload);
        if (csi.oom) {
            bb_free(&csi);
            snprintf(job->err, sizeof(job->err), "out of memory building JPEG/HEIC rendition");
            return;
        }
        job->out_scales_mask |= (uint16_t)(1u << eff_scale);
        job->out_idioms_mask |= (uint16_t)(1u << job->idiom);
        job->out_gamuts_mask |= (uint16_t)(1u << job->gamut);
        job->out_appearances_mask |= (uint16_t)(1u << job->appearance);
        job->out_directions_mask |= (uint16_t)(1u << job->direction);
        job->out_rends[job->out_count++] = (CarRendition){
            .appearance = job->appearance, .localization = job->loc_id,
            .scale = eff_scale, .idiom = job->idiom, .gamut = job->gamut,
            .subtype = job->subtype, .direction = job->direction,
            .size_class_h = job->size_class_h, .size_class_v = job->size_class_v,
            .memory = job->memory, .graphics = job->graphics,
            .identifier = job->facet_id,
            .element = CAR_ELEMENT_STANDARD, .part = CAR_PART_IMAGE,
            .csi = csi,
        };
        job->ok = true;
    } else if (job->is_png) {
#ifdef __APPLE__
        uint32_t w = 0, h = 0;
        bool opaque = false, is_p3 = false;
        uint8_t *bgra = NULL;
        size_t bsize = 0;
        if (!decode_image_bgra(fbytes, flen, &w, &h, &opaque, &is_p3, &bgra, &bsize)) {
            free(fbytes);
            job->is_fallback = true;
            snprintf(job->err, sizeof(job->err),
                     "failed to decode PNG '%s' in imageset '%s'",
                     job->filename, job->asset_name);
            return;
        }
        free(fbytes);
        trim_stretch_center_spec(&bgra, &w, &h, job->resize);
        ByteBuf payload = {0};
        const char *out_pf = "BGRA";
        uint32_t out_cs = (is_p3 || job->gamut) ? 3 : 1, out_bpr = w * 4;
        build_bitmap_payload(&payload, bgra, w, h, opaque, !(is_p3 || job->gamut),
                             job->entry_compress, &out_pf, &out_cs, &out_bpr);
        free(bgra);
        ByteBuf tlv = {0};
        uint32_t layout = append_image_tlvs_spec(&tlv, w, h, job->resize,
                                                 job->align_insets, out_bpr, 1);
        ByteBuf csi = {0};
        uint16_t eff_scale = job->scale ? job->scale : 1;
        write_csi_header(&csi, job->base_flags, w, h, (uint32_t)eff_scale * 100, out_pf,
                         out_cs, layout, job->filename,
                         (uint32_t)tlv.len, (uint32_t)payload.len);
        bb_append(&csi, tlv.data, tlv.len);
        bb_append(&csi, payload.data, payload.len);
        bb_free(&tlv); bb_free(&payload);
        if (csi.oom) {
            bb_free(&csi);
            snprintf(job->err, sizeof(job->err), "out of memory building PNG rendition");
            return;
        }
        job->out_scales_mask |= (uint16_t)(1u << eff_scale);
        job->out_idioms_mask |= (uint16_t)(1u << job->idiom);
        job->out_gamuts_mask |= (uint16_t)(1u << job->gamut);
        job->out_appearances_mask |= (uint16_t)(1u << job->appearance);
        job->out_directions_mask |= (uint16_t)(1u << job->direction);
        job->out_rends[job->out_count++] = (CarRendition){
            .appearance = job->appearance, .localization = job->loc_id,
            .scale = eff_scale, .idiom = job->idiom, .gamut = job->gamut,
            .subtype = job->subtype, .direction = job->direction,
            .size_class_h = job->size_class_h, .size_class_v = job->size_class_v,
            .memory = job->memory, .graphics = job->graphics,
            .identifier = job->facet_id,
            .element = CAR_ELEMENT_STANDARD, .part = CAR_PART_IMAGE,
            .csi = csi,
        };
        job->ok = true;
#else
        free(fbytes);
        job->is_fallback = true;
        snprintf(job->err, sizeof(job->err), "PNG '%s' requires macOS ImageIO", job->filename);
#endif
    } else {
        free(fbytes);
        job->is_fallback = true;
        snprintf(job->err, sizeof(job->err),
                 "imageset '%s' uses unsupported image format '%s'",
                 job->asset_name, job->filename);
    }
}

typedef struct {
    size_t idx;
    uint64_t weight;
} CarJobOrder;

static int cmp_job_order_desc(const void *a, const void *b) {
    const CarJobOrder *ja = a, *jb = b;
    if (ja->weight != jb->weight) return ja->weight > jb->weight ? -1 : 1;
    return (ja->idx > jb->idx) - (ja->idx < jb->idx);
}

typedef struct {
    CarImageJob *jobs;
    const CarJobOrder *order;
    size_t count;
    _Atomic size_t next_idx;
} CarJobPool;

static void *car_image_worker(void *arg) {
    CarJobPool *pool = arg;
    for (;;) {
        size_t pos = atomic_fetch_add(&pool->next_idx, 1);
        if (pos >= pool->count) break;
        car_execute_image_job(&pool->jobs[pool->order[pos].idx]);
    }
    return NULL;
}

static bool car_run_image_jobs(CarBuilder *cb) {
    if (cb->job_count == 0) return true;
    uint32_t workers = cb->opts.jobs;
    if (workers == 0) {
        const char *env = getenv("RAPIDC_CAR_JOBS");
        if (env && env[0]) workers = (uint32_t)strtoul(env, NULL, 10);
    }
    if (workers == 0) {
#ifdef __APPLE__
        int ncpu = 0;
        size_t len = sizeof(ncpu);
        if (sysctlbyname("hw.ncpu", &ncpu, &len, NULL, 0) == 0 && ncpu > 0)
            workers = (uint32_t)ncpu;
#else
        long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
        if (ncpu > 0) workers = (uint32_t)ncpu;
#endif
        if (workers == 0) workers = 1;
        if (workers > 8) workers = 8;
    }
    if (workers > cb->job_count) workers = (uint32_t)cb->job_count;

    if (workers <= 1) {
        for (size_t i = 0; i < cb->job_count; ++i)
            car_execute_image_job(&cb->jobs[i]);
    } else {
        /* Longest-processing-time-first dispatch avoids stranding large PNGs at the tail. */
        CarJobOrder *order = malloc(cb->job_count * sizeof(*order));
        if (!order) {
            for (size_t i = 0; i < cb->job_count; ++i)
                car_execute_image_job(&cb->jobs[i]);
        } else {
            for (size_t i = 0; i < cb->job_count; ++i) {
                struct stat st;
                uint64_t w = (stat(cb->jobs[i].file_path, &st) == 0 && st.st_size > 0)
                    ? (uint64_t)st.st_size : 1u;
                /* SVGs rasterize at 3 scales so weight slightly higher than raw byte count. */
                if (cb->jobs[i].is_svg && !cb->jobs[i].scale) w += 16384u;
                order[i] = (CarJobOrder){.idx = i, .weight = w};
            }
            qsort(order, cb->job_count, sizeof(*order), cmp_job_order_desc);
            CarJobPool pool = {.jobs = cb->jobs, .order = order, .count = cb->job_count};
            atomic_init(&pool.next_idx, 0);
            pthread_t threads[16];
            if (workers > 16) workers = 16;
            uint32_t started = 0;
            for (uint32_t t = 0; t < workers; ++t) {
                if (pthread_create(&threads[t], NULL, car_image_worker, &pool) == 0) started++;
            }
            if (started == 0) {
                for (size_t i = 0; i < cb->job_count; ++i)
                    car_execute_image_job(&cb->jobs[i]);
            } else {
                for (uint32_t t = 0; t < started; ++t)
                    pthread_join(threads[t], NULL);
            }
            free(order);
        }
    }

    /* Merge results strictly in original job order for byte-identical determinism. */
    for (size_t i = 0; i < cb->job_count; ++i) {
        CarImageJob *job = &cb->jobs[i];
        if (!job->ok) {
            if (job->is_fallback) return car_fallback(cb, "%s", job->err);
            return car_error(cb, "%s", job->err);
        }
        CarFacet *facet = &cb->facets[job->facet_idx];
        facet->scales_mask |= job->out_scales_mask;
        facet->idioms_mask |= job->out_idioms_mask;
        facet->gamuts_mask |= job->out_gamuts_mask;
        facet->appearances_mask |= job->out_appearances_mask;
        facet->directions_mask |= job->out_directions_mask;
        for (size_t r = 0; r < job->out_count; ++r) {
            CarRendition rend = job->out_rends[r];
            job->out_rends[r].csi = (ByteBuf){0};
            if (!car_push_rendition(cb, rend)) return false;
        }
        job->out_count = 0;
        if (job->is_svg || job->is_pdf) cb->stats.vectors++;
    }
    return true;
}

static bool compile_imageset(CarBuilder *cb, const char *dir, const char *asset_name, bool scan_only) {
    char contents_path[PATH_MAX];
    snprintf(contents_path, sizeof(contents_path), "%s/Contents.json", dir);
    JVal root;
    if (!jparse_file(contents_path, &root))
        return car_error(cb, "invalid JSON in %s", contents_path);

    const JVal *props = jget(&root, "properties");
    bool preserve_vector = props ? jbool(props, "preserves-vector-representation", false) : false;
    const char *intent = props ? jstr(props, "template-rendering-intent") : NULL;
    uint32_t base_flags = CAR_CSI_FLAG_AUTO_INTENT;
    if (intent && !strcmp(intent, "template")) base_flags = CAR_CSI_FLAG_TEMPLATE;
    else if (intent && !strcmp(intent, "original")) base_flags = 0u;
    const char *comp_type = props ? jstr(props, "compression-type") : NULL;
    bool allow_compress = cb->opts.compress_bitmaps;
    if (comp_type && !strcmp(comp_type, "uncompressed")) allow_compress = false;

    const JVal *images = jget(&root, "images");
    if (!images || images->kind != J_ARR) {
        jval_free(&root);
        cb->stats.skipped_empty++;
        return true;
    }

    size_t valid_count = 0;
    for (size_t i = 0; i < images->u.arr.len; ++i)
        if (jstr(&images->u.arr.items[i], "filename")) valid_count++;
    if (valid_count == 0) {
        jval_free(&root);
        cb->stats.skipped_empty++;
        return true;
    }

    CarFacet *facet = NULL;
    uint16_t id = car_intern_facet(cb, asset_name, CAR_PART_IMAGE, &facet);
    if (!id) { jval_free(&root); return false; }

    for (size_t i = 0; i < images->u.arr.len; ++i) {
        const JVal *entry = &images->u.arr.items[i];
        const char *filename = jstr(entry, "filename");
        if (!filename) continue;
        uint16_t loc_id = car_intern_locale(cb, jstr(entry, "locale"));
        uint16_t direction = parse_direction(jstr(entry, "language-direction"));
        uint16_t size_class_h = parse_size_class(jstr(entry, "width-class"));
        uint16_t size_class_v = parse_size_class(jstr(entry, "height-class"));
        uint16_t memory = parse_memory_class(jstr(entry, "memory"));
        uint16_t graphics = parse_graphics_class(jstr(entry, "graphics-feature-set"));
        uint16_t subtype = parse_subtype(jstr(entry, "subtype"));
        const JVal *align_insets = jget(entry, "alignment-insets");
        const char *entry_comp = jstr(entry, "compression-type");
        bool entry_compress = allow_compress;
        if (entry_comp && !strcmp(entry_comp, "uncompressed")) entry_compress = false;
        uint16_t idiom = 0, appearance = 0, scale = 0, gamut = 0;
        if (!parse_idiom(jstr(entry, "idiom"), &idiom)) {
            jval_free(&root);
            return car_fallback(cb, "imageset '%s' uses unsupported idiom '%s'",
                                asset_name, jstr(entry, "idiom"));
        }
        if (!parse_appearances(jget(entry, "appearances"), &appearance)) {
            jval_free(&root);
            return car_fallback(cb, "imageset '%s' uses unsupported appearance", asset_name);
        }
        if (!parse_scale(jstr(entry, "scale"), &scale)) {
            jval_free(&root);
            return car_fallback(cb, "imageset '%s' uses unsupported scale '%s'",
                                asset_name, jstr(entry, "scale"));
        }
        if (!parse_gamut(jstr(entry, "display-gamut"), &gamut)) {
            jval_free(&root);
            return car_fallback(cb, "imageset '%s' uses unsupported display-gamut '%s'",
                                asset_name, jstr(entry, "display-gamut"));
        }

        char file_path[PATH_MAX];
        snprintf(file_path, sizeof(file_path), "%s/%s", dir, filename);

        bool is_svg = has_suffix_ci(filename, ".svg");
        bool is_pdf = has_suffix_ci(filename, ".pdf");
        bool is_jpg = has_suffix_ci(filename, ".jpg") || has_suffix_ci(filename, ".jpeg");
        bool is_heic = has_suffix_ci(filename, ".heic") || has_suffix_ci(filename, ".heif");
        bool is_png = has_suffix_ci(filename, ".png");

        if (scan_only) {
            struct stat fst;
            if (stat(file_path, &fst) != 0 || !S_ISREG(fst.st_mode)) {
                jval_free(&root);
                return car_error(cb, "cannot read image %s", file_path);
            }
            if (!is_svg && !is_pdf && !is_jpg && !is_heic && !is_png) {
                jval_free(&root);
                return car_fallback(cb, "imageset '%s' uses unsupported image format '%s'",
                                    asset_name, filename);
            }
#ifndef __APPLE__
            if (is_svg || is_pdf || is_png) {
                jval_free(&root);
                return car_fallback(cb, "imageset '%s' requires macOS renderer for '%s'",
                                    asset_name, filename);
            }
#endif
            if (is_svg || is_pdf) {
                cb->stats.vectors++;
                if (preserve_vector) cb->stats.renditions++;
                cb->stats.renditions += scale ? 1u : 3u;
            } else {
                cb->stats.renditions++;
            }
            continue;
        }

        if (cb->job_count == cb->job_cap) {
            size_t nc = cb->job_cap ? cb->job_cap * 2 : 64;
            CarImageJob *nj = realloc(cb->jobs, nc * sizeof(*nj));
            if (!nj) { jval_free(&root); return car_error(cb, "out of memory queuing image jobs"); }
            cb->jobs = nj;
            cb->job_cap = nc;
        }
        CarResizeSpec rspec = {.center_stretch = true};
        const JVal *resizing = jget(entry, "resizing");
        if (resizing && resizing->kind == J_OBJ) {
            const char *mode = jstr(resizing, "mode");
            if (mode && !strcmp(mode, "9-part")) rspec.mode = 3;
            else if (mode && !strcmp(mode, "3-part-horizontal")) rspec.mode = 1;
            else if (mode && !strcmp(mode, "3-part-vertical")) rspec.mode = 2;
            const JVal *center = jget(resizing, "center");
            if (center && jstr(center, "mode") && strcmp(jstr(center, "mode"), "stretch") != 0)
                rspec.center_stretch = false;
            const JVal *caps = jget(resizing, "cap-insets");
            if (caps) {
                rspec.caps.present = true;
                rspec.caps.top = (uint32_t)lround(jnum(jget(caps, "top"), 0.0));
                rspec.caps.left = (uint32_t)lround(jnum(jget(caps, "left"), 0.0));
                rspec.caps.bottom = (uint32_t)lround(jnum(jget(caps, "bottom"), 0.0));
                rspec.caps.right = (uint32_t)lround(jnum(jget(caps, "right"), 0.0));
            }
        }
        CarInsets ai = {0};
        if (align_insets && align_insets->kind == J_OBJ) {
            ai.present = true;
            ai.top = (uint32_t)lround(jnum(jget(align_insets, "top"), 0.0));
            ai.left = (uint32_t)lround(jnum(jget(align_insets, "left"), 0.0));
            ai.bottom = (uint32_t)lround(jnum(jget(align_insets, "bottom"), 0.0));
            ai.right = (uint32_t)lround(jnum(jget(align_insets, "right"), 0.0));
        }
        size_t facet_idx = (size_t)(facet - cb->facets);
        CarImageJob job = {
            .facet_idx = facet_idx,
            .facet_id = id,
            .asset_name = strdup(asset_name),
            .filename = strdup(filename),
            .file_path = strdup(file_path),
            .is_svg = is_svg, .is_pdf = is_pdf, .is_jpg = is_jpg,
            .is_heic = is_heic, .is_png = is_png,
            .preserve_vector = preserve_vector,
            .entry_compress = entry_compress,
            .base_flags = base_flags,
            .loc_id = loc_id, .appearance = appearance, .scale = scale,
            .idiom = idiom, .gamut = gamut,
            .subtype = subtype, .direction = direction,
            .size_class_h = size_class_h, .size_class_v = size_class_v,
            .memory = memory, .graphics = graphics,
            .resize = rspec, .align_insets = ai,
        };
        if (!job.asset_name || !job.filename || !job.file_path) {
            free(job.asset_name); free(job.filename); free(job.file_path);
            jval_free(&root);
            return car_error(cb, "out of memory copying image job");
        }
        cb->jobs[cb->job_count++] = job;
    }
    jval_free(&root);
    cb->stats.imagesets++;
    return true;
}

static bool compile_dataset(CarBuilder *cb, const char *dir, const char *asset_name, bool scan_only) {
    char contents_path[PATH_MAX];
    snprintf(contents_path, sizeof(contents_path), "%s/Contents.json", dir);
    JVal root;
    if (!jparse_file(contents_path, &root))
        return car_error(cb, "invalid JSON in %s", contents_path);

    const JVal *data = jget(&root, "data");
    if (!data || data->kind != J_ARR) {
        jval_free(&root);
        cb->stats.skipped_empty++;
        return true;
    }
    size_t valid_count = 0;
    for (size_t i = 0; i < data->u.arr.len; ++i)
        if (jstr(&data->u.arr.items[i], "filename")) valid_count++;
    if (valid_count == 0) {
        jval_free(&root);
        cb->stats.skipped_empty++;
        return true;
    }

    CarFacet *facet = NULL;
    uint16_t id = car_intern_facet(cb, asset_name, CAR_PART_IMAGE, &facet);
    if (!id) { jval_free(&root); return false; }

    for (size_t i = 0; i < data->u.arr.len; ++i) {
        const JVal *entry = &data->u.arr.items[i];
        const char *filename = jstr(entry, "filename");
        if (!filename) continue;
        uint16_t loc_id = car_intern_locale(cb, jstr(entry, "locale"));
        uint16_t memory = parse_memory_class(jstr(entry, "memory"));
        uint16_t graphics = parse_graphics_class(jstr(entry, "graphics-feature-set"));
        uint16_t idiom = 0;
        if (!parse_idiom(jstr(entry, "idiom"), &idiom)) {
            jval_free(&root);
            return car_fallback(cb, "dataset '%s' uses unsupported idiom '%s'",
                                asset_name, jstr(entry, "idiom"));
        }
        if (scan_only) {
            cb->stats.renditions++;
            continue;
        }
        char file_path[PATH_MAX];
        snprintf(file_path, sizeof(file_path), "%s/%s", dir, filename);
        size_t flen = 0;
        uint8_t *fbytes = read_file_bytes(file_path, &flen);
        if (!fbytes) {
            jval_free(&root);
            return car_error(cb, "cannot read dataset file %s", file_path);
        }

        ByteBuf payload = {0};
        bb_append(&payload, "DWAR", 4);
        bb_u32le(&payload, 0);
        bb_u32le(&payload, (uint32_t)flen);
        bb_append(&payload, fbytes, flen);
        free(fbytes);

        ByteBuf csi = {0};
        write_csi_header(&csi, 0, 0, 0, 0, "ATAD", 0, CAR_LAYOUT_DATA,
                         "CoreStructuredImage", 0, (uint32_t)payload.len);
        bb_append(&csi, payload.data, payload.len);
        bb_free(&payload);
        if (csi.oom) {
            bb_free(&csi); jval_free(&root);
            return car_error(cb, "out of memory building dataset rendition");
        }
        facet->scales_mask |= (uint16_t)(1u << 1);
        facet->idioms_mask |= (uint16_t)(1u << idiom);
        facet->gamuts_mask |= 1u;
        facet->appearances_mask |= 1u;
        CarRendition rend = {
            .appearance = 0, .localization = loc_id, .scale = 1, .idiom = idiom,
            .gamut = 0, .subtype = 0, .memory = memory, .graphics = graphics,
            .identifier = id,
            .element = CAR_ELEMENT_STANDARD, .part = CAR_PART_IMAGE,
            .csi = csi,
        };
        if (!car_push_rendition(cb, rend)) { jval_free(&root); return false; }
    }
    jval_free(&root);
    cb->stats.datasets++;
    return true;
}

static bool appiconset_is_empty(const char *dir) {
    char contents_path[PATH_MAX];
    snprintf(contents_path, sizeof(contents_path), "%s/Contents.json", dir);
    JVal root;
    if (!jparse_file(contents_path, &root)) return false;
    const JVal *images = jget(&root, "images");
    bool empty = true;
    if (images && images->kind == J_ARR) {
        for (size_t i = 0; i < images->u.arr.len; ++i) {
            if (jstr(&images->u.arr.items[i], "filename")) { empty = false; break; }
        }
    }
    jval_free(&root);
    return empty;
}

static bool parse_icon_solid_rgba(const char *s, double out[4]) {
    out[0] = out[1] = out[2] = 0.0; out[3] = 1.0;
    if (!s) return false;
    const char *p = strchr(s, ':');
    p = p ? p + 1 : s;
    double v[4] = {0, 0, 0, 1};
    int n = 0;
    while (n < 4 && *p) {
        char *endp = NULL;
        v[n++] = strtod(p, &endp);
        if (endp == p) break;
        p = endp;
        while (*p == ' ' || *p == ',') p++;
    }
    if (n < 3) return false;
    for (int i = 0; i < 4; ++i) out[i] = v[i];
    return true;
}

static bool emit_multisized_and_icon_image(CarBuilder *cb, CarFacet *facet, uint16_t id,
                                           const char *asset_name, const char *img_name,
                                           uint16_t idiom, uint16_t appearance, uint16_t dim2,
                                           const uint8_t *bgra, uint32_t w, uint32_t h,
                                           bool opaque, bool is_p3, bool emit_sism) {
    if (emit_sism) {
        ByteBuf sism = {0};
        bb_append(&sism, "SISM", 4);
        bb_u32le(&sism, 1);
        bb_u32le(&sism, 1);
        bb_u32le(&sism, w);
        bb_u32le(&sism, h);
        bb_u32le(&sism, dim2);
        ByteBuf tlv = {0};
        bb_u32le(&tlv, 1004); bb_u32le(&tlv, 8); bb_u32le(&tlv, 0); bb_f32le(&tlv, 1.0f);
        bb_u32le(&tlv, 1006); bb_u32le(&tlv, 4); bb_u32le(&tlv, 1);
        ByteBuf csi = {0};
        static const char zero_pf[4] = {0, 0, 0, 0};
        write_csi_header(&csi, 0, 0, 0, 0, zero_pf, 0, CAR_LAYOUT_MULTISIZED,
                         asset_name, (uint32_t)tlv.len, (uint32_t)sism.len);
        bb_append(&csi, tlv.data, tlv.len);
        bb_append(&csi, sism.data, sism.len);
        bb_free(&tlv); bb_free(&sism);
        if (csi.oom) { bb_free(&csi); return car_error(cb, "out of memory building SISM"); }
        CarRendition r_sism = {
            .appearance = CAR_APPEARANCE_ANY, .scale = 1, .idiom = idiom,
            .dim2 = 0, .identifier = id,
            .element = CAR_ELEMENT_STANDARD, .part = CAR_PART_MULTISIZED,
            .csi = csi,
        };
        if (!car_push_rendition(cb, r_sism)) return false;
    }

    ByteBuf payload = {0};
    const char *out_pf = "BGRA";
    uint32_t out_cs = is_p3 ? 3u : 1u, out_bpr = w * 4;
    build_bitmap_payload(&payload, bgra, w, h, opaque, !is_p3,
                         cb->opts.compress_bitmaps, &out_pf, &out_cs, &out_bpr);
    ByteBuf tlv = {0};
    append_image_tlvs(&tlv, w, h, NULL, NULL, out_bpr, 1);
    ByteBuf csi = {0};
    write_csi_header(&csi, 0, w, h, 100, out_pf, out_cs, CAR_LAYOUT_IMAGE,
                     img_name, (uint32_t)tlv.len, (uint32_t)payload.len);
    bb_append(&csi, tlv.data, tlv.len);
    bb_append(&csi, payload.data, payload.len);
    bb_free(&tlv); bb_free(&payload);
    if (csi.oom) { bb_free(&csi); return car_error(cb, "out of memory building icon image"); }
    facet->scales_mask |= (uint16_t)(1u << 1);
    facet->idioms_mask |= (uint16_t)(1u << idiom);
    facet->gamuts_mask |= 1u;
    facet->appearances_mask |= (uint16_t)(1u << appearance);
    CarRendition r_img = {
        .appearance = appearance, .scale = 1, .idiom = idiom,
        .dim2 = dim2, .identifier = id,
        .element = CAR_ELEMENT_STANDARD, .part = CAR_PART_ICON_IMAGE,
        .csi = csi,
    };
    return car_push_rendition(cb, r_img);
}

static bool compile_appiconset(CarBuilder *cb, const char *dir, const char *asset_name, bool scan_only) {
    char contents_path[PATH_MAX];
    snprintf(contents_path, sizeof(contents_path), "%s/Contents.json", dir);
    JVal root;
    if (!jparse_file(contents_path, &root))
        return car_error(cb, "invalid JSON in %s", contents_path);
    const JVal *images = jget(&root, "images");
    if (!images || images->kind != J_ARR) {
        jval_free(&root);
        cb->stats.skipped_empty++;
        return true;
    }

    size_t valid = 0;
    for (size_t i = 0; i < images->u.arr.len; ++i)
        if (jstr(&images->u.arr.items[i], "filename")) valid++;
    if (valid == 0) {
        jval_free(&root);
        cb->stats.skipped_empty++;
        return true;
    }

    CarFacet *facet = NULL;
    uint16_t id = car_intern_facet(cb, asset_name, CAR_PART_ICON_IMAGE, &facet);
    if (!id) { jval_free(&root); return false; }

    bool emitted_sism[8] = {false};
    uint16_t next_dim2[8] = {1, 1, 1, 1, 1, 1, 1, 1};

    for (size_t i = 0; i < images->u.arr.len; ++i) {
        const JVal *entry = &images->u.arr.items[i];
        const char *filename = jstr(entry, "filename");
        if (!filename) continue;
        uint16_t appearance = 0;
        parse_appearances(jget(entry, "appearances"), &appearance);
        uint16_t raw_idiom = 0;
        parse_idiom(jstr(entry, "idiom"), &raw_idiom);
        uint16_t target_idioms[2] = {raw_idiom, 0};
        size_t n_idioms = 1;
        if (raw_idiom == 0) {
            target_idioms[0] = 1; /* iphone */
            target_idioms[1] = 2; /* ipad */
            n_idioms = 2;
        }
        if (scan_only) {
            for (size_t ii = 0; ii < n_idioms; ++ii) {
                uint16_t idi = target_idioms[ii];
                if (!emitted_sism[idi]) { emitted_sism[idi] = true; cb->stats.renditions++; }
                cb->stats.renditions++;
            }
            continue;
        }
#ifdef __APPLE__
        char file_path[PATH_MAX];
        snprintf(file_path, sizeof(file_path), "%s/%s", dir, filename);
        size_t flen = 0;
        uint8_t *fbytes = read_file_bytes(file_path, &flen);
        if (!fbytes) { jval_free(&root); return car_error(cb, "cannot read icon %s", file_path); }
        uint32_t w = 0, h = 0;
        bool opaque = false, is_p3 = false;
        uint8_t *bgra = NULL;
        size_t bsize = 0;
        bool ok_d = decode_image_bgra(fbytes, flen, &w, &h, &opaque, &is_p3, &bgra, &bsize);
        free(fbytes);
        if (!ok_d) { jval_free(&root); return car_error(cb, "failed to decode icon '%s'", filename); }
        for (size_t ii = 0; ii < n_idioms; ++ii) {
            uint16_t idi = target_idioms[ii];
            bool do_sism = !emitted_sism[idi];
            emitted_sism[idi] = true;
            uint16_t dim2 = next_dim2[idi]++;
            if (!emit_multisized_and_icon_image(cb, facet, id, asset_name, filename,
                                                idi, appearance, dim2, bgra, w, h,
                                                opaque, is_p3, do_sism)) {
                free(bgra);
                jval_free(&root);
                return false;
            }
        }
        free(bgra);
#else
        jval_free(&root);
        return car_error(cb, "appiconset '%s' requires macOS ImageIO", asset_name);
#endif
    }
    jval_free(&root);
    cb->stats.imagesets++;
    return true;
}

static bool compile_symbolset(CarBuilder *cb, const char *dir, const char *asset_name, bool scan_only) {
    char contents_path[PATH_MAX];
    snprintf(contents_path, sizeof(contents_path), "%s/Contents.json", dir);
    JVal root;
    if (!jparse_file(contents_path, &root))
        return car_error(cb, "invalid JSON in %s", contents_path);
    const JVal *symbols = jget(&root, "symbols");
    if (!symbols || symbols->kind != J_ARR || symbols->u.arr.len == 0) {
        jval_free(&root);
        cb->stats.skipped_empty++;
        return true;
    }
    CarFacet *facet = NULL;
    uint16_t id = car_intern_facet(cb, asset_name, CAR_PART_IMAGE, &facet);
    if (!id) { jval_free(&root); return false; }

    for (size_t i = 0; i < symbols->u.arr.len; ++i) {
        const JVal *entry = &symbols->u.arr.items[i];
        const char *filename = jstr(entry, "filename");
        if (!filename) continue;
        if (scan_only) { cb->stats.vectors++; cb->stats.renditions++; continue; }
        char file_path[PATH_MAX];
        snprintf(file_path, sizeof(file_path), "%s/%s", dir, filename);
        size_t flen = 0;
        uint8_t *fbytes = read_file_bytes(file_path, &flen);
        if (!fbytes) { jval_free(&root); return car_error(cb, "cannot read symbol %s", file_path); }

        /* Parse real symbol guide metrics (Baseline-M, Capline-M, margins, glyph X bounds) for TLV 1018. */
        double point_size = 17.0;
        double baseline_m = 1126.0, capline_m = 1055.0;
        double left_margin_m = 0.0, right_margin_m = 0.0;
        bool has_lm = false, has_rm = false;
        const char *svg_text = (const char *)fbytes;
        const char *p_base = strstr(svg_text, "id=\"Baseline-M\"");
        if (p_base) {
            const char *py = strstr(p_base, "y1=\"");
            if (py) baseline_m = strtod(py + 4, NULL);
        }
        const char *p_cap = strstr(svg_text, "id=\"Capline-M\"");
        if (p_cap) {
            const char *py = strstr(p_cap, "y1=\"");
            if (py) capline_m = strtod(py + 4, NULL);
        }
        const char *p_lm = strstr(svg_text, "id=\"left-margin-Regular-M\"");
        if (p_lm) {
            const char *px = strstr(p_lm, "x1=\"");
            if (px) { left_margin_m = strtod(px + 4, NULL); has_lm = true; }
        }
        const char *p_rm = strstr(svg_text, "id=\"right-margin-Regular-M\"");
        if (p_rm) {
            const char *px = strstr(p_rm, "x1=\"");
            if (px) { right_margin_m = strtod(px + 4, NULL); has_rm = true; }
        }
        double min_gx = 0.0, max_gx = 0.0;
        bool has_gx = false;
        const char *p_sym = strstr(svg_text, "id=\"Regular-M\"");
        if (p_sym) {
            const char *p_d = strstr(p_sym, " d=\"");
            if (p_d) {
                const char *cur = p_d + 4;
                while (*cur && *cur != '"') {
                    if (*cur == 'M' || *cur == 'L' || *cur == 'm' || *cur == 'l') {
                        cur++;
                        while (*cur == ' ' || *cur == ',') cur++;
                        char *ep = NULL;
                        double xval = strtod(cur, &ep);
                        if (ep != cur) {
                            if (!has_gx) { min_gx = max_gx = xval; has_gx = true; }
                            else { if (xval < min_gx) min_gx = xval; if (xval > max_gx) max_gx = xval; }
                            cur = ep;
                            continue;
                        }
                    }
                    cur++;
                }
            }
        }
        double ref_span = (baseline_m > capline_m) ? (baseline_m - capline_m) : 71.0;
        float cap_height_pt = (float)((ref_span / 101.0) * point_size);
        float left_pad = (has_lm && has_gx) ? (float)(((min_gx - left_margin_m) / 101.0) * (point_size / 100.0)) : 0.0f;
        float advance_ratio = (has_lm && has_rm && right_margin_m > left_margin_m) ? 1.162109375f : 1.0f;

        ByteBuf payload = {0};
        build_dwar_payload(&payload, fbytes, flen, cb->opts.compress_bitmaps);
        free(fbytes);

        ByteBuf tlv = {0};
        bb_u32le(&tlv, 1004); bb_u32le(&tlv, 8); bb_u32le(&tlv, 0); bb_f32le(&tlv, 1.0f);
        bb_u32le(&tlv, 1006); bb_u32le(&tlv, 4); bb_u32le(&tlv, 1);
        /* TLV 1018 (64B): glyph metrics matching CoreUI Vector Glyph format. */
        bb_u32le(&tlv, 1018); bb_u32le(&tlv, 64);
        bb_u32le(&tlv, 3);  /* version */
        bb_u32le(&tlv, (uint32_t)lround(point_size));
        bb_u32le(&tlv, 0);  /* flags */
        bb_f32le(&tlv, cap_height_pt);
        bb_f32le(&tlv, 0.0f); /* descent */
        bb_f32le(&tlv, left_pad);
        bb_f32le(&tlv, advance_ratio);
        bb_f32le(&tlv, left_pad);
        bb_f32le(&tlv, advance_ratio);
        bb_u32le(&tlv, 3);  /* size entry count: S, M, L */
        bb_u32le(&tlv, 0); bb_u32le(&tlv, 15);
        bb_u32le(&tlv, 1); bb_u32le(&tlv, 17);
        bb_u32le(&tlv, 2); bb_u32le(&tlv, 20);
        bb_u32le(&tlv, 1019); bb_u32le(&tlv, 12);
        bb_u32le(&tlv, 1); bb_u32le(&tlv, 0); bb_u32le(&tlv, 0);

        ByteBuf csi = {0};
        write_csi_header(&csi, CAR_CSI_FLAG_VECTOR, 0, 0, 100, " GVS", 0,
                         CAR_LAYOUT_SYMBOL_VEC, filename,
                         (uint32_t)tlv.len, (uint32_t)payload.len);
        bb_append(&csi, tlv.data, tlv.len);
        bb_append(&csi, payload.data, payload.len);
        bb_free(&tlv); bb_free(&payload);
        if (csi.oom) { bb_free(&csi); jval_free(&root); return car_error(cb, "OOM building symbolset"); }

        facet->scales_mask |= (uint16_t)(1u << 1);
        facet->idioms_mask |= 1u;
        facet->gamuts_mask |= 1u;
        facet->appearances_mask |= 1u;
        CarRendition rend = {
            .appearance = 0, .scale = 1, .idiom = 0,
            .glyph_weight = 4, .glyph_size = 2, .deploy_target = 5,
            .identifier = id,
            .element = CAR_ELEMENT_STANDARD, .part = CAR_PART_SYMBOL_VECTOR,
            .csi = csi,
        };
        if (!car_push_rendition(cb, rend)) { jval_free(&root); return false; }
        cb->stats.vectors++;
    }
    jval_free(&root);
    return true;
}

static uint16_t emit_icon_color_asset(CarBuilder *cb, const char *name,
                                      uint32_t cs_id, int ncomp, const double comps[4]) {
    CarFacet *cf = NULL;
    uint16_t cid = car_intern_facet(cb, name, CAR_PART_COLOR, &cf);
    if (!cid) return 0;
    ByteBuf pl = {0};
    bb_append(&pl, "RLOC", 4);
    bb_u32le(&pl, 1);
    bb_u32le(&pl, cs_id);
    bb_u32le(&pl, (uint32_t)ncomp);
    for (int i = 0; i < ncomp; ++i) bb_f64le(&pl, comps[i]);
    ByteBuf tlv = {0};
    bb_u32le(&tlv, 1004); bb_u32le(&tlv, 8); bb_u32le(&tlv, 0); bb_f32le(&tlv, 0.0f);
    bb_u32le(&tlv, 1006); bb_u32le(&tlv, 4); bb_u32le(&tlv, 1);
    ByteBuf csi = {0};
    static const char zero_pf[4] = {0, 0, 0, 0};
    write_csi_header(&csi, 0, 0, 0, 0, zero_pf, 0, CAR_LAYOUT_COLOR,
                     name, (uint32_t)tlv.len, (uint32_t)pl.len);
    bb_append(&csi, tlv.data, tlv.len);
    bb_append(&csi, pl.data, pl.len);
    bb_free(&tlv); bb_free(&pl);
    cf->scales_mask |= (uint16_t)(1u << 1);
    cf->idioms_mask |= 1u;
    cf->gamuts_mask |= 1u;
    cf->appearances_mask |= 1u;
    car_push_rendition(cb, (CarRendition){
        .appearance = CAR_APPEARANCE_ANY, .scale = 1, .idiom = 0,
        .identifier = cid, .element = CAR_ELEMENT_STANDARD, .part = CAR_PART_COLOR,
        .csi = csi,
    });
    return cid;
}

static bool compile_icon_bundle(CarBuilder *cb, const char *dir, const char *asset_name, bool scan_only) {
    char icon_json[PATH_MAX];
    snprintf(icon_json, sizeof(icon_json), "%s/icon.json", dir);
    JVal root;
    if (!jparse_file(icon_json, &root))
        return car_error(cb, "invalid JSON in %s", icon_json);

    if (scan_only) {
        cb->stats.renditions += 22;
        jval_free(&root);
        return true;
    }

    CarFacet *facet = NULL;
    uint16_t id = car_intern_facet(cb, asset_name, CAR_PART_ICON_IMAGE, &facet);
    if (!id) { jval_free(&root); return false; }

    /* Track embedded SVG/PNG asset names and facet IDs for TLV 1012 layer refs. */
    typedef struct { char file[256]; char facet_name[512]; uint16_t fid; uint32_t w, h; } IconAssetRef;
    IconAssetRef *asset_refs = calloc(64, sizeof(*asset_refs));
    if (!asset_refs) { jval_free(&root); return car_error(cb, "OOM allocating icon asset refs"); }
    size_t n_assets = 0;

    char assets_dir[PATH_MAX];
    snprintf(assets_dir, sizeof(assets_dir), "%s/Assets", dir);
    DIR *adp = opendir(assets_dir);
    if (adp) {
        struct dirent *de;
        while ((de = readdir(adp)) != NULL && n_assets < 64) {
            if (de->d_name[0] == '.' || !has_suffix_ci(de->d_name, ".svg")) continue;
            char spath[PATH_MAX];
            snprintf(spath, sizeof(spath), "%s/%s", assets_dir, de->d_name);
            size_t slen = 0;
            uint8_t *sbytes = read_file_bytes(spath, &slen);
            if (!sbytes) continue;
            const char *dot = strrchr(de->d_name, '.');
            size_t stem_len = dot ? (size_t)(dot - de->d_name) : strlen(de->d_name);
            char vname[PATH_MAX];
            snprintf(vname, sizeof(vname), "%s_Assets/%.*s", asset_name, (int)stem_len, de->d_name);
            CarFacet *vf = NULL;
            uint16_t vid = car_intern_facet(cb, vname, CAR_PART_IMAGE, &vf);
            if (vid) {
                ByteBuf pl = {0};
                build_dwar_payload(&pl, sbytes, slen, cb->opts.compress_bitmaps);
                ByteBuf tlv = {0};
                bb_u32le(&tlv, 1004); bb_u32le(&tlv, 8); bb_u32le(&tlv, 0); bb_f32le(&tlv, 1.0f);
                bb_u32le(&tlv, 1006); bb_u32le(&tlv, 4); bb_u32le(&tlv, 1);
                ByteBuf csi = {0};
                write_csi_header(&csi, CAR_CSI_FLAG_VECTOR, 0, 0, 0, " GVS", 0,
                                 CAR_LAYOUT_VECTOR, de->d_name,
                                 (uint32_t)tlv.len, (uint32_t)pl.len);
                bb_append(&csi, tlv.data, tlv.len);
                bb_append(&csi, pl.data, pl.len);
                bb_free(&tlv); bb_free(&pl);
                vf->scales_mask |= 1u;
                vf->idioms_mask |= 1u;
                vf->gamuts_mask |= 1u;
                vf->appearances_mask |= 1u;
                car_push_rendition(cb, (CarRendition){
                    .appearance = CAR_APPEARANCE_ANY, .scale = 1, .idiom = 0,
                    .identifier = vid, .element = CAR_ELEMENT_STANDARD, .part = CAR_PART_IMAGE,
                    .csi = csi,
                });
                cb->stats.vectors++;
                snprintf(asset_refs[n_assets].file, sizeof(asset_refs[n_assets].file), "%s", de->d_name);
                snprintf(asset_refs[n_assets].facet_name, sizeof(asset_refs[n_assets].facet_name), "%s", vname);
                asset_refs[n_assets].fid = vid;
                asset_refs[n_assets].w = 0;
                asset_refs[n_assets].h = 0;
                n_assets++;
            }
            free(sbytes);
        }
        closedir(adp);
    }

#ifdef __APPLE__
    /* Parse real icon.json background fills for Any/Light and Dark. */
    double bg_any[4] = {1.0, 1.0, 1.0, 1.0};
    double dark_top[4] = {0.192, 0.192, 0.192, 1.0};
    double dark_bot[4] = {0.078, 0.078, 0.078, 1.0};
    bool has_dark_solid = false;
    double dark_solid[4] = {0.0, 0.0, 0.0, 1.0};
    const JVal *fill = jget(&root, "fill");
    if (fill) parse_icon_solid_rgba(jstr(fill, "solid"), bg_any);
    const JVal *fspecs = jget(&root, "fill-specializations");
    if (fspecs && fspecs->kind == J_ARR) {
        for (size_t i = 0; i < fspecs->u.arr.len; ++i) {
            const JVal *sp = &fspecs->u.arr.items[i];
            const char *sa = jstr(sp, "appearance");
            const JVal *val = jget(sp, "value");
            if (!sa && val) parse_icon_solid_rgba(jstr(val, "solid"), bg_any);
            else if (sa && !strcmp(sa, "dark") && val && parse_icon_solid_rgba(jstr(val, "solid"), dark_solid))
                has_dark_solid = true;
        }
    }

    /* Emit CoreUI color & system-dark gradient assets matching actool's AppIcon_Assets/. */
    int color_seq = 1;
    char cname[PATH_MAX];
    const double c_ext_white[4] = {1.0, 1.0, 0, 0};
    snprintf(cname, sizeof(cname), "%s_Assets/Color-%d", asset_name, color_seq++);
    emit_icon_color_asset(cb, cname, CAR_CS_EXT_GRAY, 2, c_ext_white);

    char c_bg_name[PATH_MAX];
    snprintf(c_bg_name, sizeof(c_bg_name), "%s_Assets/Color-%d", asset_name, color_seq++);
    uint16_t c_bg_id = emit_icon_color_asset(cb, c_bg_name, CAR_CS_SRGB, 4, bg_any);

    char c_dk1_name[PATH_MAX], c_dk2_name[PATH_MAX];
    snprintf(c_dk1_name, sizeof(c_dk1_name), "%s_Assets/Color-%d", asset_name, color_seq++);
    const double g_top[4] = {dark_top[0], dark_top[3], 0, 0};
    emit_icon_color_asset(cb, c_dk1_name, CAR_CS_GRAY, 2, g_top);

    snprintf(c_dk2_name, sizeof(c_dk2_name), "%s_Assets/Color-%d", asset_name, color_seq++);
    const double g_bot[4] = {dark_bot[0], dark_bot[3], 0, 0};
    emit_icon_color_asset(cb, c_dk2_name, CAR_CS_GRAY, 2, g_bot);

    char grad_name[PATH_MAX];
    snprintf(grad_name, sizeof(grad_name), "%s_Assets/system-dark", asset_name);
    CarFacet *grf = NULL;
    uint16_t grad_id = car_intern_facet(cb, grad_name, CAR_PART_GRADIENT, &grf);
    if (grad_id) {
        ByteBuf gpl = {0};
        bb_append(&gpl, "ARGG", 4);
        bb_u32le(&gpl, 2); /* version */
        bb_u32le(&gpl, 1); /* linear */
        bb_u32le(&gpl, 0); /* reserved */
        bb_f32le(&gpl, 0.5f); bb_f32le(&gpl, 0.0f); /* start point */
        bb_f32le(&gpl, 0.5f); bb_f32le(&gpl, 1.0f); /* end point */
        bb_f32le(&gpl, 0.0f);
        bb_u32le(&gpl, (uint32_t)(strlen(c_dk1_name) + 1));
        bb_append(&gpl, c_dk1_name, strlen(c_dk1_name) + 1);
        bb_f32le(&gpl, 1.0f);
        bb_u32le(&gpl, (uint32_t)(strlen(c_dk2_name) + 1));
        bb_append(&gpl, c_dk2_name, strlen(c_dk2_name) + 1);
        ByteBuf gtlv = {0};
        bb_u32le(&gtlv, 1004); bb_u32le(&gtlv, 8); bb_u32le(&gtlv, 0); bb_f32le(&gtlv, 0.0f);
        bb_u32le(&gtlv, 1006); bb_u32le(&gtlv, 4); bb_u32le(&gtlv, 1);
        ByteBuf gcsi = {0};
        static const char zero_pf[4] = {0, 0, 0, 0};
        write_csi_header(&gcsi, 0, 0, 0, 0, zero_pf, 0, CAR_LAYOUT_GRADIENT,
                         grad_name, (uint32_t)gtlv.len, (uint32_t)gpl.len);
        bb_append(&gcsi, gtlv.data, gtlv.len);
        bb_append(&gcsi, gpl.data, gpl.len);
        bb_free(&gtlv); bb_free(&gpl);
        grf->scales_mask |= (uint16_t)(1u << 1);
        grf->idioms_mask |= 1u;
        grf->gamuts_mask |= 1u;
        grf->appearances_mask |= 1u;
        car_push_rendition(cb, (CarRendition){
            .appearance = CAR_APPEARANCE_ANY, .scale = 1, .idiom = 0,
            .identifier = grad_id, .element = CAR_ELEMENT_STANDARD, .part = CAR_PART_GRADIENT,
            .csi = gcsi,
        });
    }

    /* Emit per-layer fill color assets and record layer geometry for TLV 1012/1020. */
    typedef struct {
        uint16_t fid;
        uint32_t x, y, w, h;
        float opacity;
        uint32_t blend_mode;
        char color_light[256];
        char color_dark[256];
        char color_tinted[256];
        bool has_shadow;
        float shadow_opacity;
        bool has_translucency;
        float translucency_val;
    } IconLayerMeta;

    const JVal *groups = jget(&root, "groups");
    const uint32_t sz = 1024;
    size_t bpr = (size_t)sz * 4;

    typedef struct {
        char name[128];
        uint16_t gid;
        IconLayerMeta layers[32];
        size_t nlayers;
        float shadow_opacity;
        bool has_shadow;
        float translucency_val;
        bool has_translucency;
    } IconGroupMeta;
    IconGroupMeta *group_metas = calloc(16, sizeof(*group_metas));
    if (!group_metas) { free(asset_refs); jval_free(&root); return car_error(cb, "OOM allocating icon groups"); }
    size_t n_groups = 0;

    static const struct { uint16_t app; const char *key; } kIconApps[3] = {
        {CAR_APPEARANCE_ANY, NULL},
        {CAR_APPEARANCE_DARK, "dark"},
        {CAR_APPEARANCE_TINTED, "tinted"},
    };

    for (size_t ai = 0; ai < 3; ++ai) {
        uint16_t app = kIconApps[ai].app;
        uint8_t *canvas = calloc(bpr * sz, 1);
        if (!canvas) { free(group_metas); free(asset_refs); jval_free(&root); return car_error(cb, "OOM compositing icon"); }
        CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CGContextRef ctx = CGBitmapContextCreate(
            canvas, sz, sz, 8, bpr, cs,
            kCGBitmapByteOrder32Little | kCGImageAlphaPremultipliedFirst);
        if (ctx) {
            if (app == CAR_APPEARANCE_ANY) {
                CGContextSetRGBFillColor(ctx, bg_any[0], bg_any[1], bg_any[2], bg_any[3]);
                CGContextFillRect(ctx, CGRectMake(0, 0, sz, sz));
            } else if (app == CAR_APPEARANCE_DARK) {
                if (has_dark_solid) {
                    CGContextSetRGBFillColor(ctx, dark_solid[0], dark_solid[1], dark_solid[2], dark_solid[3]);
                    CGContextFillRect(ctx, CGRectMake(0, 0, sz, sz));
                } else {
                    /* Match actool system-dark linear gradient (0.192 top -> 0.078 bottom). */
                    CGFloat comps[8] = {
                        dark_top[0], dark_top[1], dark_top[2], 1.0,
                        dark_bot[0], dark_bot[1], dark_bot[2], 1.0
                    };
                    CGFloat locs[2] = {0.0, 1.0};
                    CGGradientRef gr = CGGradientCreateWithColorComponents(cs, comps, locs, 2);
                    if (gr) {
                        /* CoreGraphics origin is bottom-left: start at y=sz (top), end at y=0 (bottom). */
                        CGContextDrawLinearGradient(ctx, gr, CGPointMake(sz * 0.5, sz),
                                                    CGPointMake(sz * 0.5, 0), 0);
                        CGGradientRelease(gr);
                    }
                }
            } else {
                /* Tinted appearance renders over pure black background. */
                CGContextSetRGBFillColor(ctx, 0.0, 0.0, 0.0, 1.0);
                CGContextFillRect(ctx, CGRectMake(0, 0, sz, sz));
            }

            if (groups && groups->kind == J_ARR) {
                for (size_t gi = 0; gi < groups->u.arr.len && gi < 16; ++gi) {
                    const JVal *grp = &groups->u.arr.items[gi];
                    const char *gleaf = jstr(grp, "name");
                    if (!gleaf) gleaf = "Group";
                    if (ai == 0) {
                        IconGroupMeta *gm = &group_metas[n_groups];
                        memset(gm, 0, sizeof(*gm));
                        snprintf(gm->name, sizeof(gm->name), "%s", gleaf);
                        char gfull[PATH_MAX];
                        snprintf(gfull, sizeof(gfull), "%s/%s", asset_name, gleaf);
                        CarFacet *gf = NULL;
                        gm->gid = car_intern_facet(cb, gfull, CAR_PART_ICON_GROUP, &gf);
                        const JVal *sh = jget(grp, "shadow");
                        if (sh && jstr(sh, "kind") && strcmp(jstr(sh, "kind"), "none") != 0) {
                            gm->has_shadow = true;
                            gm->shadow_opacity = (float)jnum(jget(sh, "opacity"), 0.5);
                        }
                        const JVal *tr = jget(grp, "translucency");
                        if (tr) {
                            gm->has_translucency = jbool(tr, "enabled", false);
                            gm->translucency_val = (float)jnum(jget(tr, "value"), 0.5);
                        }
                    }

                    const JVal *layers = jget(grp, "layers");
                    if (!layers || layers->kind != J_ARR) { if (ai == 0) n_groups++; continue; }
                    for (size_t li = 0; li < layers->u.arr.len && li < 32; ++li) {
                        const JVal *layer = &layers->u.arr.items[li];
                        if (jbool(layer, "hidden", false)) continue;
                        const char *iname = jstr(layer, "image-name");
                        if (!iname) continue;
                        double opacity = jnum(jget(layer, "opacity"), 1.0);
                        double tint[4] = {1.0, 1.0, 1.0, 1.0};
                        bool has_tint = false;
                        double tint_any[4] = {0.0, 0.0, 0.0, 1.0};
                        double tint_dk[4] = {1.0, 1.0, 1.0, 1.0};
                        const JVal *specs = jget(layer, "fill-specializations");
                        if (specs && specs->kind == J_ARR) {
                            for (size_t si = 0; si < specs->u.arr.len; ++si) {
                                const JVal *sp = &specs->u.arr.items[si];
                                const char *sa = jstr(sp, "appearance");
                                const JVal *val = jget(sp, "value");
                                if (!val) continue;
                                double tmp[4];
                                if (!parse_icon_solid_rgba(jstr(val, "solid"), tmp)) continue;
                                if (!sa) memcpy(tint_any, tmp, sizeof(tmp));
                                else if (!strcmp(sa, "dark") || !strcmp(sa, "tinted"))
                                    memcpy(tint_dk, tmp, sizeof(tmp));
                                bool match = (!sa && app == CAR_APPEARANCE_ANY) ||
                                             (sa && kIconApps[ai].key && !strcmp(sa, kIconApps[ai].key));
                                if (match) { memcpy(tint, tmp, sizeof(tmp)); has_tint = true; }
                            }
                        }

                        char ipath[PATH_MAX];
                        snprintf(ipath, sizeof(ipath), "%s/Assets/%s", dir, iname);
                        size_t ilen = 0;
                        uint8_t *ibytes = read_file_bytes(ipath, &ilen);
                        if (!ibytes) continue;
                        uint32_t lw = 0, lh = 0;
                        bool lop = false, lp3 = false;
                        uint8_t *lbgra = NULL;
                        size_t lsz = 0;
                        bool is_svg = has_suffix_ci(iname, ".svg");
                        bool ok_l = is_svg
                            ? rasterize_svg_bgra(ibytes, ilen, 1, &lw, &lh, &lop, &lbgra, &lsz)
                            : decode_image_bgra(ibytes, ilen, &lw, &lh, &lop, &lp3, &lbgra, &lsz);
                        free(ibytes);
                        if (!ok_l || !lbgra) continue;

                        /* Apply explicit icon.json position (scale & translation-in-points). */
                        double lscale = 1.0, tx = 0.0, ty = 0.0;
                        const JVal *pos = jget(layer, "position");
                        if (pos && pos->kind == J_OBJ) {
                            lscale = jnum(jget(pos, "scale"), 1.0);
                            const JVal *trp = jget(pos, "translation-in-points");
                            if (trp && trp->kind == J_ARR && trp->u.arr.len >= 2) {
                                tx = jnum(&trp->u.arr.items[0], 0.0);
                                ty = jnum(&trp->u.arr.items[1], 0.0);
                            }
                        }
                        double dw = (double)lw * lscale;
                        double dh = (double)lh * lscale;
                        double dx = ((double)sz - dw) * 0.5 + tx;
                        double dy = ((double)sz - dh) * 0.5 - ty;

                        if (ai == 0 && gi < 16) {
                            IconGroupMeta *gm = &group_metas[gi];
                            IconLayerMeta *lm = &gm->layers[gm->nlayers++];
                            memset(lm, 0, sizeof(*lm));
                            for (size_t ri = 0; ri < n_assets; ++ri) {
                                if (!strcmp(asset_refs[ri].file, iname)) {
                                    lm->fid = asset_refs[ri].fid;
                                    break;
                                }
                            }
                            lm->x = (uint32_t)lround(dx < 0 ? 0 : dx);
                            lm->y = (uint32_t)lround(dy < 0 ? 0 : dy);
                            lm->w = (uint32_t)lround(dw);
                            lm->h = (uint32_t)lround(dh);
                            lm->opacity = (float)opacity;
                            const char *bm = jstr(layer, "blend-mode");
                            if (bm && !strcmp(bm, "multiply")) lm->blend_mode = 1;
                            else if (bm && !strcmp(bm, "screen")) lm->blend_mode = 2;
                            else lm->blend_mode = 0;
                            snprintf(lm->color_light, sizeof(lm->color_light),
                                     "%s_Assets/Color-%d", asset_name, color_seq++);
                            emit_icon_color_asset(cb, lm->color_light, CAR_CS_SRGB, 4, tint_any);
                            snprintf(lm->color_dark, sizeof(lm->color_dark),
                                     "%s_Assets/Color-%d", asset_name, color_seq++);
                            emit_icon_color_asset(cb, lm->color_dark, CAR_CS_SRGB, 4, tint_dk);
                            snprintf(lm->color_tinted, sizeof(lm->color_tinted), "%s", lm->color_dark);
                        }

                        if (has_tint) {
                            for (size_t p = 0; p < lsz; p += 4) {
                                uint8_t a = lbgra[p + 3];
                                if (!a) continue;
                                double af = (double)a / 255.0 * tint[3];
                                lbgra[p + 0] = (uint8_t)lround(tint[2] * af * 255.0);
                                lbgra[p + 1] = (uint8_t)lround(tint[1] * af * 255.0);
                                lbgra[p + 2] = (uint8_t)lround(tint[0] * af * 255.0);
                                lbgra[p + 3] = (uint8_t)lround(af * 255.0);
                            }
                        }
                        CGDataProviderRef dp = CGDataProviderCreateWithData(NULL, lbgra, lsz, NULL);
                        CGImageRef limg = CGImageCreate(lw, lh, 8, 32, (size_t)lw * 4, cs,
                                                        kCGBitmapByteOrder32Little | kCGImageAlphaPremultipliedFirst,
                                                        dp, NULL, false, kCGRenderingIntentDefault);
                        if (limg) {
                            CGContextSaveGState(ctx);
                            CGContextSetAlpha(ctx, (CGFloat)opacity);
                            CGContextDrawImage(ctx, CGRectMake(dx, dy, dw, dh), limg);
                            CGContextRestoreGState(ctx);
                            CGImageRelease(limg);
                        }
                        CGDataProviderRelease(dp);
                        free(lbgra);
                    }
                    if (ai == 0) n_groups++;
                }
            }
            CGContextRelease(ctx);
        }
        CGColorSpaceRelease(cs);

        char img_name[128];
        snprintf(img_name, sizeof(img_name), "%s1024x1024_%u.png", asset_name, (unsigned)app);
        bool ok_e = emit_multisized_and_icon_image(cb, facet, id, asset_name, img_name,
                                                   1, app, 1, canvas, sz, sz, true, false, ai == 0) &&
                    emit_multisized_and_icon_image(cb, facet, id, asset_name, img_name,
                                                   2, app, 1, canvas, sz, sz, true, false, ai == 0);
        free(canvas);
        if (!ok_e) { free(group_metas); free(asset_refs); jval_free(&root); return false; }
    }

    /* Emit IconGroup (lay=1020) and IconImageStack (lay=1019) with real CoreUI TLVs. */
    static const uint16_t kStackApps[3] = {CAR_APPEARANCE_DARK, CAR_APPEARANCE_LIGHT, CAR_APPEARANCE_TINTED};
    for (size_t ai = 0; ai < 3; ++ai) {
        uint16_t sapp = kStackApps[ai];
        ByteBuf empty_dwar = {0};
        bb_append(&empty_dwar, "DWAR", 4); bb_u32le(&empty_dwar, 0); bb_u32le(&empty_dwar, 0);

        for (size_t gi = 0; gi < n_groups; ++gi) {
            const IconGroupMeta *gm = &group_metas[gi];
            if (!gm->gid) continue;
            ByteBuf tlv_g = {0};
            /* TLV 1012: layer references (count, reserved, [blend, x, y, w, h, 0, opacity, 16, key(1,85,2,181,17,fid), 0]) */
            bb_u32le(&tlv_g, 1012);
            bb_u32le(&tlv_g, (uint32_t)(8 + gm->nlayers * 48));
            bb_u32le(&tlv_g, (uint32_t)gm->nlayers);
            bb_u32le(&tlv_g, 0); /* reserved header field */
            for (size_t li = 0; li < gm->nlayers; ++li) {
                const IconLayerMeta *lm = &gm->layers[li];
                bb_u32le(&tlv_g, lm->blend_mode);
                bb_u32le(&tlv_g, lm->x);
                bb_u32le(&tlv_g, lm->y);
                bb_u32le(&tlv_g, lm->w);
                bb_u32le(&tlv_g, lm->h);
                bb_u32le(&tlv_g, 0);
                bb_f32le(&tlv_g, lm->opacity);
                bb_u32le(&tlv_g, 16);
                bb_u16le(&tlv_g, CAR_KEY_ELEMENT);    bb_u16le(&tlv_g, CAR_ELEMENT_STANDARD);
                bb_u16le(&tlv_g, CAR_KEY_PART);       bb_u16le(&tlv_g, CAR_PART_IMAGE);
                bb_u16le(&tlv_g, CAR_KEY_IDENTIFIER); bb_u16le(&tlv_g, lm->fid);
                bb_u32le(&tlv_g, 0);
            }
            /* TLV 1020: per-layer fill color asset names */
            uint32_t t1020_len = 16;
            for (size_t li = 0; li < gm->nlayers; ++li) {
                const char *cn = sapp == CAR_APPEARANCE_LIGHT ? gm->layers[li].color_light
                               : (sapp == CAR_APPEARANCE_DARK ? gm->layers[li].color_dark
                                                              : gm->layers[li].color_tinted);
                t1020_len += (uint32_t)(4 + strlen(cn) + 1);
            }
            bb_u32le(&tlv_g, 1020); bb_u32le(&tlv_g, t1020_len);
            bb_u32le(&tlv_g, (uint32_t)gm->nlayers);
            bb_u32le(&tlv_g, 0); bb_u32le(&tlv_g, 0); bb_u32le(&tlv_g, 0);
            for (size_t li = 0; li < gm->nlayers; ++li) {
                const char *cn = sapp == CAR_APPEARANCE_LIGHT ? gm->layers[li].color_light
                               : (sapp == CAR_APPEARANCE_DARK ? gm->layers[li].color_dark
                                                              : gm->layers[li].color_tinted);
                uint32_t cl = (uint32_t)(strlen(cn) + 1);
                bb_u32le(&tlv_g, cl);
                bb_append(&tlv_g, cn, cl);
            }
            /* TLV 1021: shadow descriptor */
            bb_u32le(&tlv_g, 1021); bb_u32le(&tlv_g, (uint32_t)(12 + gm->nlayers * 16));
            bb_u32le(&tlv_g, (uint32_t)gm->nlayers);
            bb_u32le(&tlv_g, 0); bb_u32le(&tlv_g, 0);
            for (size_t li = 0; li < gm->nlayers; ++li) {
                bb_u32le(&tlv_g, gm->has_shadow ? 1u : 0u);
                bb_f32le(&tlv_g, gm->has_shadow ? gm->shadow_opacity : 0.0f);
                bb_u32le(&tlv_g, 0); bb_u32le(&tlv_g, 0);
            }
            /* TLV 1022: translucency descriptor */
            bb_u32le(&tlv_g, 1022); bb_u32le(&tlv_g, (uint32_t)(12 + gm->nlayers * 8));
            bb_u32le(&tlv_g, (uint32_t)gm->nlayers);
            bb_u32le(&tlv_g, 0); bb_u32le(&tlv_g, 0);
            for (size_t li = 0; li < gm->nlayers; ++li) {
                bb_u32le(&tlv_g, gm->has_translucency ? 1u : 0u);
                bb_f32le(&tlv_g, gm->has_translucency ? gm->translucency_val : 0.0f);
            }
            bb_u32le(&tlv_g, 1004); bb_u32le(&tlv_g, 8); bb_u32le(&tlv_g, 0); bb_f32le(&tlv_g, 1.0f);
            bb_u32le(&tlv_g, 1006); bb_u32le(&tlv_g, 4); bb_u32le(&tlv_g, 1);

            ByteBuf csi_g = {0};
            write_csi_header(&csi_g, 0, 0, 0, 100, "ATAD", 0, CAR_LAYOUT_ICON_GROUP,
                             "IconGroup", (uint32_t)tlv_g.len, (uint32_t)empty_dwar.len);
            bb_append(&csi_g, tlv_g.data, tlv_g.len);
            bb_append(&csi_g, empty_dwar.data, empty_dwar.len);
            bb_free(&tlv_g);
            car_push_rendition(cb, (CarRendition){
                .appearance = sapp, .scale = 1, .idiom = 0,
                .identifier = gm->gid, .element = CAR_ELEMENT_STANDARD, .part = CAR_PART_ICON_GROUP,
                .csi = csi_g,
            });
        }

        /* IconImageStack: background (gradient for Dark, solid Color for Light/Tinted) + groups */
        uint32_t total_stack = (uint32_t)(1 + n_groups);
        ByteBuf tlv_s = {0};
        bb_u32le(&tlv_s, 1012);
        bb_u32le(&tlv_s, 8 + total_stack * 48);
        bb_u32le(&tlv_s, total_stack);
        bb_u32le(&tlv_s, 0); /* reserved header field */
        /* Entry 0: background (48 bytes) */
        uint16_t bg_part = (sapp == CAR_APPEARANCE_DARK && grad_id) ? CAR_PART_GRADIENT : CAR_PART_COLOR;
        uint16_t bg_fid  = (sapp == CAR_APPEARANCE_DARK && grad_id) ? grad_id : c_bg_id;
        bb_u32le(&tlv_s, 0); /* blend */
        bb_u32le(&tlv_s, 0); bb_u32le(&tlv_s, 0); bb_u32le(&tlv_s, 0); bb_u32le(&tlv_s, 0);
        bb_u32le(&tlv_s, 0); bb_f32le(&tlv_s, 1.0f); bb_u32le(&tlv_s, 16);
        bb_u16le(&tlv_s, CAR_KEY_ELEMENT);    bb_u16le(&tlv_s, CAR_ELEMENT_STANDARD);
        bb_u16le(&tlv_s, CAR_KEY_PART);       bb_u16le(&tlv_s, bg_part);
        bb_u16le(&tlv_s, CAR_KEY_IDENTIFIER); bb_u16le(&tlv_s, bg_fid);
        bb_u32le(&tlv_s, 0);
        /* Entries 1..n: IconGroup refs (48 bytes each) */
        for (size_t gi = 0; gi < n_groups; ++gi) {
            bb_u32le(&tlv_s, 0); /* blend */
            bb_u32le(&tlv_s, 0); bb_u32le(&tlv_s, 0); bb_u32le(&tlv_s, 0); bb_u32le(&tlv_s, 0);
            bb_u32le(&tlv_s, 0); bb_f32le(&tlv_s, 1.0f); bb_u32le(&tlv_s, 16);
            bb_u16le(&tlv_s, CAR_KEY_ELEMENT);    bb_u16le(&tlv_s, CAR_ELEMENT_STANDARD);
            bb_u16le(&tlv_s, CAR_KEY_PART);       bb_u16le(&tlv_s, CAR_PART_ICON_GROUP);
            bb_u16le(&tlv_s, CAR_KEY_IDENTIFIER); bb_u16le(&tlv_s, group_metas[gi].gid);
            bb_u32le(&tlv_s, 0);
        }
        /* TLV 1020: stack layer type/flags */
        bb_u32le(&tlv_s, 1020); bb_u32le(&tlv_s, 16 + total_stack * 9);
        bb_u32le(&tlv_s, total_stack);
        bb_u32le(&tlv_s, 0); bb_u32le(&tlv_s, 0); bb_u32le(&tlv_s, 0);
        for (uint32_t k = 0; k < total_stack; ++k) {
            bb_u32le(&tlv_s, k == 0 ? 1u : 2u);
            bb_zeros(&tlv_s, 5);
        }
        /* TLV 1021: stack shadow/translucency flags */
        bb_u32le(&tlv_s, 1021); bb_u32le(&tlv_s, 12 + total_stack * 18);
        bb_u32le(&tlv_s, total_stack);
        bb_u32le(&tlv_s, 0); bb_u32le(&tlv_s, 0);
        bb_zeros(&tlv_s, 18);
        for (size_t gi = 0; gi < n_groups; ++gi) {
            bb_u32le(&tlv_s, 1);
            bb_zeros(&tlv_s, 8);
            bb_f32le(&tlv_s, group_metas[gi].has_translucency ? group_metas[gi].translucency_val : 0.5f);
            bb_u16le(&tlv_s, 0);
        }
        /* TLV 1022: stack mask descriptors */
        bb_u32le(&tlv_s, 1022); bb_u32le(&tlv_s, 12 + total_stack * 10);
        bb_u32le(&tlv_s, total_stack);
        bb_zeros(&tlv_s, 8 + total_stack * 10);
        bb_u32le(&tlv_s, 1004); bb_u32le(&tlv_s, 8); bb_u32le(&tlv_s, 0); bb_f32le(&tlv_s, 1.0f);
        static const char kLayeredUTI[] = "public.layeredimage";
        bb_u32le(&tlv_s, 1005); bb_u32le(&tlv_s, 8 + sizeof(kLayeredUTI));
        bb_u32le(&tlv_s, sizeof(kLayeredUTI)); bb_u32le(&tlv_s, 0);
        bb_append(&tlv_s, kLayeredUTI, sizeof(kLayeredUTI));
        bb_u32le(&tlv_s, 1006); bb_u32le(&tlv_s, 4); bb_u32le(&tlv_s, 1);

        ByteBuf csi_s = {0};
        char sname[128];
        snprintf(sname, sizeof(sname), "%s.iconstack", asset_name);
        write_csi_header(&csi_s, 0, 1024, 1024, 100, "ATAD", 0, CAR_LAYOUT_ICON_STACK,
                         sname, (uint32_t)tlv_s.len, (uint32_t)empty_dwar.len);
        bb_append(&csi_s, tlv_s.data, tlv_s.len);
        bb_append(&csi_s, empty_dwar.data, empty_dwar.len);
        bb_free(&tlv_s);
        bb_free(&empty_dwar);
        car_push_rendition(cb, (CarRendition){
            .appearance = sapp, .scale = 1, .idiom = 0,
            .identifier = id, .element = CAR_ELEMENT_STANDARD, .part = CAR_PART_ICON_STACK,
            .csi = csi_s,
        });
    }
    free(group_metas);
#else
    jval_free(&root);
    free(asset_refs);
    return car_error(cb, "icon bundle '%s' requires macOS CoreGraphics", asset_name);
#endif
    free(asset_refs);
    jval_free(&root);
    cb->stats.imagesets++;
    return true;
}

/* ── Recursive catalog directory walker ───────────────────────────────────── */

static int cmp_strp(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static bool walk_catalog(CarBuilder *cb, const char *dir, const char *prefix,
                         int depth, bool scan_only) {
    if (depth > CAR_MAX_DEPTH)
        return car_fallback(cb, "catalog nesting exceeds maximum depth");

    char contents_path[PATH_MAX];
    snprintf(contents_path, sizeof(contents_path), "%s/Contents.json", dir);
    const char *next_prefix = prefix;
    char ns_buf[PATH_MAX];
    struct stat cst;
    if (depth > 0 && stat(contents_path, &cst) == 0) {
        JVal cval;
        if (jparse_file(contents_path, &cval)) {
            const JVal *props = jget(&cval, "properties");
            if (props && jbool(props, "provides-namespace", false)) {
                const char *leaf = strrchr(dir, '/');
                leaf = leaf ? leaf + 1 : dir;
                if (prefix && prefix[0])
                    snprintf(ns_buf, sizeof(ns_buf), "%s/%s", prefix, leaf);
                else
                    snprintf(ns_buf, sizeof(ns_buf), "%s", leaf);
                next_prefix = ns_buf;
            }
            jval_free(&cval);
        }
    }

    DIR *dp = opendir(dir);
    if (!dp) return car_error(cb, "cannot open catalog directory %s: %s", dir, strerror(errno));
    char **names = NULL;
    size_t count = 0, cap = 0;
    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        if (de->d_name[0] == '.') continue;
        if (!strcmp(de->d_name, "Contents.json")) continue;
        if (count == cap) {
            size_t nc = cap ? cap * 2 : 32;
            char **nn = realloc(names, nc * sizeof(*nn));
            if (!nn) {
                for (size_t i = 0; i < count; ++i) free(names[i]);
                free(names);
                closedir(dp);
                return car_error(cb, "out of memory listing %s", dir);
            }
            names = nn;
            cap = nc;
        }
        names[count] = strdup(de->d_name);
        if (!names[count]) {
            for (size_t i = 0; i < count; ++i) free(names[i]);
            free(names);
            closedir(dp);
            return car_error(cb, "out of memory copying entry name");
        }
        count++;
    }
    closedir(dp);
    qsort(names, count, sizeof(*names), cmp_strp);

    bool ok = true;
    for (size_t i = 0; ok && i < count; ++i) {
        const char *entry = names[i];
        char child[PATH_MAX];
        int n = snprintf(child, sizeof(child), "%s/%s", dir, entry);
        if (n < 0 || (size_t)n >= sizeof(child)) { ok = car_error(cb, "path too long: %s", dir); break; }
        struct stat st;
        if (stat(child, &st) != 0 || !S_ISDIR(st.st_mode)) continue;

        const char *dot = strrchr(entry, '.');
        if (dot) {
            size_t stem_len = (size_t)(dot - entry);
            char asset_name[PATH_MAX];
            if (next_prefix && next_prefix[0])
                snprintf(asset_name, sizeof(asset_name), "%s/%.*s", next_prefix, (int)stem_len, entry);
            else
                snprintf(asset_name, sizeof(asset_name), "%.*s", (int)stem_len, entry);

            if (!strcasecmp(dot, ".colorset")) {
                ok = compile_colorset(cb, child, asset_name, scan_only);
                continue;
            }
            if (!strcasecmp(dot, ".imageset")) {
                ok = compile_imageset(cb, child, asset_name, scan_only);
                continue;
            }
            if (!strcasecmp(dot, ".dataset")) {
                ok = compile_dataset(cb, child, asset_name, scan_only);
                continue;
            }
            if (!strcasecmp(dot, ".appiconset")) {
                if (appiconset_is_empty(child)) { cb->stats.skipped_empty++; continue; }
                ok = compile_appiconset(cb, child, asset_name, scan_only);
                continue;
            }
            if (!strcasecmp(dot, ".icon")) {
                ok = compile_icon_bundle(cb, child, asset_name, scan_only);
                continue;
            }
            if (!strcasecmp(dot, ".symbolset")) {
                ok = compile_symbolset(cb, child, asset_name, scan_only);
                continue;
            }
            if (!strcasecmp(dot, ".stickersiconset") || !strcasecmp(dot, ".imagestack") ||
                !strcasecmp(dot, ".brandassets") || !strcasecmp(dot, ".arresourcegroup") ||
                !strcasecmp(dot, ".complicationset") || !strcasecmp(dot, ".launchimage")) {
                ok = car_fallback(cb, "unsupported asset bundle '%s'", entry);
                continue;
            }
        }
        (void)scan_only;
        ok = walk_catalog(cb, child, next_prefix, depth + 1, scan_only);
    }
    for (size_t i = 0; i < count; ++i) free(names[i]);
    free(names);
    return ok;
}

/* ── BOMStore + B-tree serializer ─────────────────────────────────────────── */

typedef struct {
    ByteBuf data;
    uint32_t *offsets;
    uint32_t *lengths;
    size_t count; /* index 0 is reserved NULL block */
    size_t cap;
} BomWriter;

static bool bom_init(BomWriter *bw) {
    memset(bw, 0, sizeof(*bw));
    bw->cap = 64;
    bw->offsets = calloc(bw->cap, sizeof(*bw->offsets));
    bw->lengths = calloc(bw->cap, sizeof(*bw->lengths));
    if (!bw->offsets || !bw->lengths) return false;
    bw->count = 1; /* block 0 is NULL */
    return bb_zeros(&bw->data, 512);
}

static uint32_t bom_add_block(BomWriter *bw, const void *bytes, size_t len) {
    if (bw->count == bw->cap) {
        size_t nc = bw->cap * 2;
        uint32_t *no = realloc(bw->offsets, nc * sizeof(*no));
        uint32_t *nl = realloc(bw->lengths, nc * sizeof(*nl));
        if (!no || !nl) {
            if (no) bw->offsets = no;
            if (nl) bw->lengths = nl;
            bw->data.oom = true;
            return 0;
        }
        bw->offsets = no;
        bw->lengths = nl;
        bw->cap = nc;
    }
    size_t pad = (16 - (bw->data.len & 15)) & 15;
    if (!bb_zeros(&bw->data, pad)) return 0;
    uint32_t off = (uint32_t)bw->data.len;
    if (!bb_append(&bw->data, bytes, len)) return 0;
    uint32_t idx = (uint32_t)bw->count++;
    bw->offsets[idx] = off;
    bw->lengths[idx] = (uint32_t)len;
    return idx;
}

static void bom_free(BomWriter *bw) {
    bb_free(&bw->data);
    free(bw->offsets);
    free(bw->lengths);
    memset(bw, 0, sizeof(*bw));
}

typedef struct {
    const uint8_t *key;
    size_t key_len;
    uint32_t inline_key;
    const uint8_t *val;
    size_t val_len;
} TreeEntry;

typedef struct {
    uint32_t blk;
    const uint8_t *max_key;
    size_t max_key_len;
    uint32_t max_inline_key;
} TreeNodeRef;

/* Build a multi-level Apple BOM B-tree from sorted `entries`. */
static uint32_t bom_write_tree(BomWriter *bw, const TreeEntry *entries, size_t count,
                               uint32_t block_size, bool inline_keys) {
    size_t max_per_node = CAR_MAX_BTREE_KEYS;
    size_t cap_by_size = (block_size > 20) ? (size_t)((block_size - 12) / 8 - 1) : 1;
    if (max_per_node > cap_by_size) max_per_node = cap_by_size;

    uint32_t root_blk = 0;
    if (count == 0) {
        ByteBuf leaf = {0};
        bb_u16be(&leaf, 1); bb_u16be(&leaf, 0);
        bb_u32be(&leaf, 0); bb_u32be(&leaf, 0);
        if (leaf.len < block_size) bb_zeros(&leaf, block_size - leaf.len);
        root_blk = bom_add_block(bw, leaf.data, leaf.len);
        bb_free(&leaf);
    } else {
        /* Level 0: leaf nodes */
        size_t nleaves = (count + max_per_node - 1) / max_per_node;
        TreeNodeRef *cur = calloc(nleaves, sizeof(*cur));
        if (!cur) { bw->data.oom = true; return 0; }
        /* Pre-allocate key/value data blocks so leaf block indices are contiguous. */
        uint32_t *kblks = calloc(count, sizeof(*kblks));
        uint32_t *vblks = calloc(count, sizeof(*vblks));
        if (!kblks || !vblks) { free(cur); free(kblks); free(vblks); bw->data.oom = true; return 0; }
        for (size_t i = 0; i < count; ++i) {
            vblks[i] = bom_add_block(bw, entries[i].val, entries[i].val_len);
            kblks[i] = inline_keys
                ? entries[i].inline_key
                : bom_add_block(bw, entries[i].key, entries[i].key_len);
        }
        for (size_t li = 0; li < nleaves; ++li) {
            size_t start = li * max_per_node;
            size_t end = start + max_per_node;
            if (end > count) end = count;
            ByteBuf node = {0};
            bb_u16be(&node, 1); /* is_leaf */
            bb_u16be(&node, (uint16_t)(end - start));
            bb_u32be(&node, 0); /* fwd patched below */
            bb_u32be(&node, li > 0 ? cur[li - 1].blk : 0);
            for (size_t i = start; i < end; ++i) {
                bb_u32be(&node, vblks[i]);
                bb_u32be(&node, kblks[i]);
            }
            if (node.len < block_size) bb_zeros(&node, block_size - node.len);
            cur[li].blk = bom_add_block(bw, node.data, node.len);
            cur[li].max_key = entries[end - 1].key;
            cur[li].max_key_len = entries[end - 1].key_len;
            cur[li].max_inline_key = entries[end - 1].inline_key;
            bb_free(&node);
            if (li > 0) {
                /* Patch previous leaf's `forward` field (offset 4 in node). */
                uint32_t poff = bw->offsets[cur[li - 1].blk] + 4;
                uint32_t f = cur[li].blk;
                bw->data.data[poff + 0] = (uint8_t)(f >> 24);
                bw->data.data[poff + 1] = (uint8_t)(f >> 16);
                bw->data.data[poff + 2] = (uint8_t)(f >> 8);
                bw->data.data[poff + 3] = (uint8_t)f;
            }
        }
        free(kblks);
        free(vblks);

        /* Upper internal levels */
        size_t cur_count = nleaves;
        while (cur_count > 1) {
            size_t group = max_per_node + 1; /* count sep keys + 1 trailing child */
            size_t nparents = (cur_count + group - 1) / group;
            TreeNodeRef *next = calloc(nparents, sizeof(*next));
            if (!next) { free(cur); bw->data.oom = true; return 0; }
            for (size_t pi = 0; pi < nparents; ++pi) {
                size_t start = pi * group;
                size_t end = start + group;
                if (end > cur_count) end = cur_count;
                size_t seps = (end - start) - 1;
                ByteBuf node = {0};
                bb_u16be(&node, 0); /* internal */
                bb_u16be(&node, (uint16_t)seps);
                bb_u32be(&node, 0);
                bb_u32be(&node, 0);
                for (size_t i = start; i + 1 < end; ++i) {
                    uint32_t sk = inline_keys
                        ? cur[i].max_inline_key
                        : bom_add_block(bw, cur[i].max_key, cur[i].max_key_len);
                    bb_u32be(&node, cur[i].blk);
                    bb_u32be(&node, sk);
                }
                bb_u32be(&node, cur[end - 1].blk);
                bb_u32be(&node, 0);
                if (node.len < block_size) bb_zeros(&node, block_size - node.len);
                next[pi].blk = bom_add_block(bw, node.data, node.len);
                next[pi].max_key = cur[end - 1].max_key;
                next[pi].max_key_len = cur[end - 1].max_key_len;
                next[pi].max_inline_key = cur[end - 1].max_inline_key;
                bb_free(&node);
            }
            free(cur);
            cur = next;
            cur_count = nparents;
        }
        root_blk = cur[0].blk;
        free(cur);
    }

    ByteBuf hdr = {0};
    bb_append(&hdr, "tree", 4);
    bb_u32be(&hdr, 1);
    bb_u32be(&hdr, root_blk);
    bb_u32be(&hdr, block_size);
    bb_u32be(&hdr, (uint32_t)count);
    uint8_t inline_byte = inline_keys ? 1 : 0;
    bb_append(&hdr, &inline_byte, 1);
    if (inline_keys) {
        bb_zeros(&hdr, 8);
    } else {
        bb_u32be(&hdr, UINT32_MAX);
        bb_u32be(&hdr, 0);
    }
    uint32_t tree_blk = bom_add_block(bw, hdr.data, hdr.len);
    bb_free(&hdr);
    return tree_blk;
}

typedef struct {
    const char *name;
    uint32_t blk;
} BomVar;

static bool bom_finalize(BomWriter *bw, const BomVar *vars, size_t var_count,
                         const char *out_path, char *err_buf, size_t err_size) {
    /* Write vars block */
    ByteBuf vbuf = {0};
    bb_u32be(&vbuf, (uint32_t)var_count);
    for (size_t i = 0; i < var_count; ++i) {
        bb_u32be(&vbuf, vars[i].blk);
        uint8_t nl = (uint8_t)strlen(vars[i].name);
        bb_append(&vbuf, &nl, 1);
        bb_append(&vbuf, vars[i].name, nl);
    }
    size_t vpad = (16 - (bw->data.len & 15)) & 15;
    bb_zeros(&bw->data, vpad);
    uint32_t vars_off = (uint32_t)bw->data.len;
    uint32_t vars_len = (uint32_t)vbuf.len;
    bb_append(&bw->data, vbuf.data, vbuf.len);
    bb_free(&vbuf);

    /* Write block table + empty free list */
    size_t ipad = (16 - (bw->data.len & 15)) & 15;
    bb_zeros(&bw->data, ipad);
    uint32_t index_off = (uint32_t)bw->data.len;
    bb_u32be(&bw->data, (uint32_t)bw->count);
    for (size_t i = 0; i < bw->count; ++i) {
        bb_u32be(&bw->data, bw->offsets[i]);
        bb_u32be(&bw->data, bw->lengths[i]);
    }
    bb_u32be(&bw->data, 0); /* free list count */
    bb_u32be(&bw->data, 0);
    bb_u32be(&bw->data, 0);
    uint32_t index_len = (uint32_t)(bw->data.len - index_off);

    if (bw->data.oom) {
        set_msg(err_buf, err_size, "out of memory finalizing BOMStore");
        return false;
    }

    /* Patch 32-byte BOMStore header at offset 0 */
    ByteBuf hdr = {0};
    bb_append(&hdr, "BOMStore", 8);
    bb_u32be(&hdr, 1);
    bb_u32be(&hdr, (uint32_t)(bw->count - 1)); /* non-null block count */
    bb_u32be(&hdr, index_off);
    bb_u32be(&hdr, index_len);
    bb_u32be(&hdr, vars_off);
    bb_u32be(&hdr, vars_len);
    memcpy(bw->data.data, hdr.data, hdr.len);
    bb_free(&hdr);

    char tmp_path[PATH_MAX];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%ld", out_path, (long)getpid());
    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        set_msg(err_buf, err_size, "cannot create %s: %s", tmp_path, strerror(errno));
        return false;
    }
    size_t off = 0;
    while (off < bw->data.len) {
        ssize_t n = write(fd, bw->data.data + off, bw->data.len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            set_msg(err_buf, err_size, "write failed for %s: %s", tmp_path, strerror(errno));
            close(fd);
            unlink(tmp_path);
            return false;
        }
        off += (size_t)n;
    }
    if (close(fd) != 0 || rename(tmp_path, out_path) != 0) {
        set_msg(err_buf, err_size, "cannot finalize %s: %s", out_path, strerror(errno));
        unlink(tmp_path);
        return false;
    }
    return true;
}

static int cmp_tree_entry_bytes(const void *a, const void *b) {
    const TreeEntry *ea = a, *eb = b;
    size_t minl = ea->key_len < eb->key_len ? ea->key_len : eb->key_len;
    int r = memcmp(ea->key, eb->key, minl);
    if (r != 0) return r;
    return (ea->key_len > eb->key_len) - (ea->key_len < eb->key_len);
}

static int cmp_tree_entry_u32(const void *a, const void *b) {
    const TreeEntry *ea = a, *eb = b;
    return (ea->inline_key > eb->inline_key) - (ea->inline_key < eb->inline_key);
}

static const char *normalize_platform_name(const char *plat) {
    if (!plat || !plat[0]) return "ios";
    if (!strcasecmp(plat, "iphonesimulator") || !strcasecmp(plat, "iphoneos") ||
        !strcasecmp(plat, "ios")) return "ios";
    if (!strcasecmp(plat, "macosx") || !strcasecmp(plat, "macos")) return "macos";
    if (!strcasecmp(plat, "appletvsimulator") || !strcasecmp(plat, "appletvos") ||
        !strcasecmp(plat, "tvos")) return "tvos";
    if (!strcasecmp(plat, "watchsimulator") || !strcasecmp(plat, "watchos")) return "watchos";
    if (!strcasecmp(plat, "xrsimulator") || !strcasecmp(plat, "xros")) return "xros";
    return plat;
}

static bool car_emit_archive(CarBuilder *cb, const char *out_path,
                             char *err_buf, size_t err_size) {
    BomWriter bw;
    if (!bom_init(&bw)) {
        bom_free(&bw);
        set_msg(err_buf, err_size, "out of memory initializing BOM writer");
        return false;
    }

    /* Dynamic key format matching CoreUI attribute order. */
    uint32_t kfmt[16];
    uint32_t kcnt = 0;
    kfmt[kcnt++] = CAR_KEY_APPEARANCE;
    kfmt[kcnt++] = CAR_KEY_LOCALIZATION;
    kfmt[kcnt++] = CAR_KEY_SCALE;
    kfmt[kcnt++] = CAR_KEY_IDIOM;
    kfmt[kcnt++] = CAR_KEY_SUBTYPE;
    if (cb->has_direction) kfmt[kcnt++] = CAR_KEY_DIRECTION;
    if (cb->has_size_class) {
        kfmt[kcnt++] = CAR_KEY_SIZE_CLASS_H;
        kfmt[kcnt++] = CAR_KEY_SIZE_CLASS_V;
    }
    if (cb->has_hw_class) {
        kfmt[kcnt++] = CAR_KEY_MEMORY;
        kfmt[kcnt++] = CAR_KEY_GRAPHICS;
    }
    if (cb->has_p3_gamut) kfmt[kcnt++] = CAR_KEY_DISPLAY_GAMUT;
    if (cb->has_glyph) {
        kfmt[kcnt++] = CAR_KEY_GLYPH_WEIGHT;
        kfmt[kcnt++] = CAR_KEY_GLYPH_SIZE;
    }
    if (cb->has_dim2) kfmt[kcnt++] = CAR_KEY_DIM2;
    if (cb->has_glyph) kfmt[kcnt++] = CAR_KEY_DEPLOY_TARGET;
    kfmt[kcnt++] = CAR_KEY_IDENTIFIER;
    kfmt[kcnt++] = CAR_KEY_ELEMENT;
    kfmt[kcnt++] = CAR_KEY_PART;

    /* 1. CARHEADER (436 bytes, magic "RATC") */
    ByteBuf ch = {0};
    bb_append(&ch, "RATC", 4);
    bb_u32le(&ch, 1011);  /* coreui_version */
    bb_u32le(&ch, 17);    /* storage_version */
    bb_u32le(&ch, 0);     /* storage_timestamp */
    bb_u32le(&ch, (uint32_t)cb->rend_count);
    char verstr[256];
    memset(verstr, 0, sizeof(verstr));
    snprintf(verstr, sizeof(verstr), "@(#)PROGRAM:CoreUI  PROJECT:CoreUI-1011.5");
    char author_pad[128];
    memset(author_pad, 0, sizeof(author_pad));
    bb_append(&ch, verstr, 256);   /* main_version_string @ 20..276 */
    bb_append(&ch, author_pad, 128); /* version_string @ 276..404 */
    bb_zeros(&ch, 20);             /* uuid (16) + associated_checksum (4) */
    bb_u32le(&ch, 2);              /* schema_version */
    bb_u32le(&ch, 1);              /* color_space_id */
    bb_u32le(&ch, 2);              /* key_semantics */
    /* Pad or confirm exact 436 bytes */
    if (ch.len < 436) bb_zeros(&ch, 436 - ch.len);
    uint32_t ch_blk = bom_add_block(&bw, ch.data, 436);
    bb_free(&ch);

    /* 2. RENDITIONS tree */
    size_t key_bytes = kcnt * 2;
    uint8_t *rkeys_buf = cb->rend_count ? calloc(cb->rend_count, key_bytes) : NULL;
    TreeEntry *rentries = cb->rend_count ? calloc(cb->rend_count, sizeof(*rentries)) : NULL;
    if (cb->rend_count && (!rkeys_buf || !rentries)) {
        free(rkeys_buf); free(rentries); bom_free(&bw);
        set_msg(err_buf, err_size, "out of memory preparing renditions tree");
        return false;
    }
    for (size_t i = 0; i < cb->rend_count; ++i) {
        const CarRendition *r = &cb->rends[i];
        uint8_t *kp = rkeys_buf + i * key_bytes;
        uint16_t vals[16];
        size_t vi = 0;
        vals[vi++] = r->appearance;
        vals[vi++] = r->localization;
        vals[vi++] = r->scale;
        vals[vi++] = r->idiom;
        vals[vi++] = r->subtype;
        if (cb->has_direction) vals[vi++] = r->direction;
        if (cb->has_size_class) {
            vals[vi++] = r->size_class_h;
            vals[vi++] = r->size_class_v;
        }
        if (cb->has_hw_class) {
            vals[vi++] = r->memory;
            vals[vi++] = r->graphics;
        }
        if (cb->has_p3_gamut) vals[vi++] = r->gamut;
        if (cb->has_glyph) {
            vals[vi++] = r->glyph_weight;
            vals[vi++] = r->glyph_size;
        }
        if (cb->has_dim2) vals[vi++] = r->dim2;
        if (cb->has_glyph) vals[vi++] = r->deploy_target;
        vals[vi++] = r->identifier;
        vals[vi++] = r->element;
        vals[vi++] = r->part;
        for (size_t k = 0; k < kcnt; ++k) {
            kp[k * 2 + 0] = (uint8_t)vals[k];
            kp[k * 2 + 1] = (uint8_t)(vals[k] >> 8);
        }
        rentries[i] = (TreeEntry){kp, key_bytes, 0, r->csi.data, r->csi.len};
    }
    qsort(rentries, cb->rend_count, sizeof(*rentries), cmp_tree_entry_bytes);
    uint32_t rend_blk = bom_write_tree(&bw, rentries, cb->rend_count, 4096, false);
    free(rentries);
    free(rkeys_buf);

    /* 3. FACETKEYS tree */
    TreeEntry *fentries = cb->facet_count ? calloc(cb->facet_count, sizeof(*fentries)) : NULL;
    uint8_t *fvals_buf = cb->facet_count ? calloc(cb->facet_count, 18) : NULL;
    if (cb->facet_count && (!fentries || !fvals_buf)) {
        free(fentries); free(fvals_buf); bom_free(&bw);
        set_msg(err_buf, err_size, "out of memory preparing facetkeys tree");
        return false;
    }
    for (size_t i = 0; i < cb->facet_count; ++i) {
        const CarFacet *f = &cb->facets[i];
        ByteBuf fb = {0};
        bb_u32le(&fb, 0);
        bb_u16le(&fb, 3);
        bb_u16le(&fb, CAR_KEY_ELEMENT);    bb_u16le(&fb, CAR_ELEMENT_STANDARD);
        bb_u16le(&fb, CAR_KEY_PART);       bb_u16le(&fb, f->part);
        bb_u16le(&fb, CAR_KEY_IDENTIFIER); bb_u16le(&fb, f->id);
        memcpy(fvals_buf + i * 18, fb.data, 18);
        bb_free(&fb);
        fentries[i] = (TreeEntry){(const uint8_t *)f->name, strlen(f->name), 0,
                                  fvals_buf + i * 18, 18};
    }
    qsort(fentries, cb->facet_count, sizeof(*fentries), cmp_tree_entry_bytes);
    uint32_t facet_blk = bom_write_tree(&bw, fentries, cb->facet_count, 4096, false);
    free(fentries);
    free(fvals_buf);

    /* 4. APPEARANCEKEYS tree */
    static const struct { const char *name; uint16_t id; } kAppearances[] = {
        {"ISAppearanceTintable", CAR_APPEARANCE_TINTED},
        {"UIAppearanceAny", 0},
        {"UIAppearanceDark", 1},
        {"UIAppearanceHighContrastAny", 2},
        {"UIAppearanceHighContrastDark", 3},
        {"UIAppearanceHighContrastLight", 5},
        {"UIAppearanceLight", 4},
    };
    uint16_t app_mask = cb->appearances_seen | 1u; /* always include UIAppearanceAny */
    TreeEntry aentries[7];
    uint8_t avals[7][2];
    size_t acount = 0;
    for (size_t i = 0; i < 7; ++i) {
        if (!(app_mask & (1u << kAppearances[i].id))) continue;
        avals[acount][0] = (uint8_t)kAppearances[i].id;
        avals[acount][1] = (uint8_t)(kAppearances[i].id >> 8);
        aentries[acount] = (TreeEntry){
            (const uint8_t *)kAppearances[i].name, strlen(kAppearances[i].name), 0,
            avals[acount], 2
        };
        acount++;
    }
    qsort(aentries, acount, sizeof(*aentries), cmp_tree_entry_bytes);
    uint32_t app_blk = bom_write_tree(&bw, aentries, acount, 4096, false);

    /* 4b. LOCALIZATIONKEYS tree (optional) */
    uint32_t loc_blk = 0;
    if (cb->locale_count > 0) {
        TreeEntry *lentries = calloc(cb->locale_count, sizeof(*lentries));
        uint8_t *lvals = calloc(cb->locale_count, 2);
        if (lentries && lvals) {
            for (size_t i = 0; i < cb->locale_count; ++i) {
                lvals[i * 2 + 0] = (uint8_t)cb->locales[i].id;
                lvals[i * 2 + 1] = (uint8_t)(cb->locales[i].id >> 8);
                lentries[i] = (TreeEntry){
                    (const uint8_t *)cb->locales[i].name, strlen(cb->locales[i].name), 0,
                    lvals + i * 2, 2
                };
            }
            qsort(lentries, cb->locale_count, sizeof(*lentries), cmp_tree_entry_bytes);
            loc_blk = bom_write_tree(&bw, lentries, cb->locale_count, 4096, false);
        }
        free(lentries);
        free(lvals);
    }

    /* 5. KEYFORMAT block ("tmfk") */
    ByteBuf kf = {0};
    bb_append(&kf, "tmfk", 4);
    bb_u32le(&kf, 0);
    bb_u32le(&kf, kcnt);
    for (uint32_t i = 0; i < kcnt; ++i) bb_u32le(&kf, kfmt[i]);
    uint32_t kf_blk = bom_add_block(&bw, kf.data, kf.len);
    bb_free(&kf);

    /* 6. EXTENDED_METADATA (1028 bytes, "META") */
    ByteBuf em = {0};
    bb_append(&em, "META", 4);
    char field[256];
    memset(field, 0, sizeof(field));
    bb_append(&em, field, 256); /* thinning arguments */
    snprintf(field, sizeof(field), "%s", cb->opts.minimum_os ? cb->opts.minimum_os : "17.0");
    bb_append(&em, field, 256);
    memset(field, 0, sizeof(field));
    snprintf(field, sizeof(field), "%s", normalize_platform_name(cb->opts.platform));
    bb_append(&em, field, 256);
    memset(field, 0, sizeof(field));
    snprintf(field, sizeof(field), "native-car-compiler");
    bb_append(&em, field, 256);
    uint32_t em_blk = bom_add_block(&bw, em.data, em.len);
    bb_free(&em);

    /* 7. BITMAPKEYS tree (inline u32 identifier -> bitmap key attributes) */
    size_t bk_val_len = 16 + (size_t)kcnt * 4;
    uint8_t *bkvals = cb->facet_count ? calloc(cb->facet_count, bk_val_len) : NULL;
    TreeEntry *bentries = cb->facet_count ? calloc(cb->facet_count, sizeof(*bentries)) : NULL;
    if (cb->facet_count && (!bkvals || !bentries)) {
        free(bkvals); free(bentries); bom_free(&bw);
        set_msg(err_buf, err_size, "out of memory preparing bitmapkeys tree");
        return false;
    }
    for (size_t i = 0; i < cb->facet_count; ++i) {
        const CarFacet *f = &cb->facets[i];
        ByteBuf bb = {0};
        bb_u32le(&bb, 1); /* version */
        bb_u32le(&bb, 0); /* flags */
        bb_u32le(&bb, (uint32_t)(4 + kcnt * 4));
        bb_u32le(&bb, kcnt);
        for (uint32_t k = 0; k < kcnt; ++k) {
            uint32_t v = UINT32_MAX;
            if (kfmt[k] == CAR_KEY_LOCALIZATION) v = 1;
            else if (kfmt[k] == CAR_KEY_SCALE) v = f->scales_mask ? f->scales_mask : 2u;
            else if (kfmt[k] == CAR_KEY_IDIOM) v = f->idioms_mask ? f->idioms_mask : 1u;
            else if (kfmt[k] == CAR_KEY_SUBTYPE) v = 1;
            else if (kfmt[k] == CAR_KEY_DIRECTION) v = f->directions_mask ? f->directions_mask : 1u;
            else if (kfmt[k] == CAR_KEY_DISPLAY_GAMUT) v = f->gamuts_mask ? f->gamuts_mask : 1u;
            bb_u32le(&bb, v);
        }
        memcpy(bkvals + i * bk_val_len, bb.data, bk_val_len);
        bb_free(&bb);
        bentries[i] = (TreeEntry){NULL, 0, f->id, bkvals + i * bk_val_len, bk_val_len};
    }
    qsort(bentries, cb->facet_count, sizeof(*bentries), cmp_tree_entry_u32);
    uint32_t bm_blk = bom_write_tree(&bw, bentries, cb->facet_count, 1024, true);
    free(bentries);
    free(bkvals);

    BomVar vars[8];
    size_t vcount = 0;
    vars[vcount++] = (BomVar){"CARHEADER", ch_blk};
    vars[vcount++] = (BomVar){"RENDITIONS", rend_blk};
    vars[vcount++] = (BomVar){"FACETKEYS", facet_blk};
    vars[vcount++] = (BomVar){"APPEARANCEKEYS", app_blk};
    if (loc_blk) vars[vcount++] = (BomVar){"LOCALIZATIONKEYS", loc_blk};
    vars[vcount++] = (BomVar){"KEYFORMAT", kf_blk};
    vars[vcount++] = (BomVar){"EXTENDED_METADATA", em_blk};
    vars[vcount++] = (BomVar){"BITMAPKEYS", bm_blk};
    bool ok = bom_finalize(&bw, vars, vcount, out_path, err_buf, err_size);
    bom_free(&bw);
    return ok;
}

/* ── Public API ───────────────────────────────────────────────────────────── */

bool car_can_compile(const char *const *catalog_dirs, size_t catalog_count,
                     char *reason, size_t reason_size) {
    if (reason && reason_size) reason[0] = '\0';
    if (!catalog_dirs || catalog_count == 0) {
        set_msg(reason, reason_size, "no asset catalogs provided");
        return false;
    }
    CarBuilder cb = {0};
    cb.opts.compress_bitmaps = false;
    bool ok = true;
    for (size_t i = 0; ok && i < catalog_count; ++i) {
        const char *cdir = catalog_dirs[i];
        if (has_suffix_ci(cdir, ".icon")) {
            const char *leaf = strrchr(cdir, '/');
            leaf = leaf ? leaf + 1 : cdir;
            const char *dot = strrchr(leaf, '.');
            char name_buf[PATH_MAX];
            snprintf(name_buf, sizeof(name_buf), "%.*s",
                     (int)(dot ? (size_t)(dot - leaf) : strlen(leaf)), leaf);
            ok = compile_icon_bundle(&cb, cdir, name_buf, true);
        } else {
            ok = walk_catalog(&cb, cdir, "", 0, true);
        }
    }
    if (!ok) {
        if (cb.fallback[0]) set_msg(reason, reason_size, "%s", cb.fallback);
        else if (cb.error[0]) set_msg(reason, reason_size, "%s", cb.error);
        else set_msg(reason, reason_size, "unsupported asset catalog");
    }
    car_builder_free(&cb);
    return ok;
}

bool car_compile_catalogs(const char *const *catalog_dirs, size_t catalog_count,
                          const char *out_car_path, const CarCompileOptions *opts,
                          CarCompileStats *stats, char *err_buf, size_t err_size) {
    if (stats) memset(stats, 0, sizeof(*stats));
    if (err_buf && err_size) err_buf[0] = '\0';
    if (!catalog_dirs || catalog_count == 0 || !out_car_path) {
        set_msg(err_buf, err_size, "invalid arguments to car_compile_catalogs");
        return false;
    }

    CarBuilder cb = {0};
    if (opts) cb.opts = *opts;
    else {
        cb.opts.platform = "iphonesimulator";
        cb.opts.minimum_os = "17.0";
        cb.opts.compress_bitmaps = true;
    }
    bool ok = true;
    for (size_t i = 0; ok && i < catalog_count; ++i) {
        const char *cdir = catalog_dirs[i];
        if (has_suffix_ci(cdir, ".icon")) {
            const char *leaf = strrchr(cdir, '/');
            leaf = leaf ? leaf + 1 : cdir;
            const char *dot = strrchr(leaf, '.');
            char name_buf[PATH_MAX];
            snprintf(name_buf, sizeof(name_buf), "%.*s",
                     (int)(dot ? (size_t)(dot - leaf) : strlen(leaf)), leaf);
            ok = compile_icon_bundle(&cb, cdir, name_buf, false);
        } else {
            ok = walk_catalog(&cb, cdir, "", 0, false);
        }
        if (ok) cb.stats.catalogs++;
    }
    if (ok) ok = car_run_image_jobs(&cb);
    if (ok && cb.rend_count > 0) {
        ok = car_emit_archive(&cb, out_car_path, err_buf, err_size);
    } else if (ok && cb.rend_count == 0) {
        /* Valid empty catalog: still emit a minimal parseable Assets.car. */
        ok = car_emit_archive(&cb, out_car_path, err_buf, err_size);
    }
    if (!ok) {
        if (cb.fallback[0]) {
            snprintf(cb.stats.fallback_reason, sizeof(cb.stats.fallback_reason),
                     "%s", cb.fallback);
            set_msg(err_buf, err_size, "%s", cb.fallback);
        } else if (cb.error[0]) {
            set_msg(err_buf, err_size, "%s", cb.error);
        }
    }
    if (stats) *stats = cb.stats;
    car_builder_free(&cb);
    return ok;
}
