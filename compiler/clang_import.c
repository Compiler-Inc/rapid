#define _XOPEN_SOURCE 700
#define _POSIX_C_SOURCE 200809L

#include "clang_import.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* ============================================================================
 * Utilities & Dynamic Buffers
 * ========================================================================== */

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static uint32_t fnv1a_32(const char *s, size_t len) {
    const unsigned char *p = (const unsigned char *)s;
    uint64_t h = 0x9e3779b97f4a7c15ull ^ len;
    while (len >= 8) {
        uint64_t w;
        memcpy(&w, p, 8);
        h = (h ^ w) * 0xff51afd7ed558ccdull;
        h ^= h >> 32;
        p += 8;
        len -= 8;
    }
    uint64_t w = 0;
    if (len & 4u) { uint32_t v; memcpy(&v, p, 4); w = v; p += 4; }
    if (len & 2u) { uint16_t v; memcpy(&v, p, 2); w |= (uint64_t)v << ((len & 4u) * 8u); p += 2; }
    if (len & 1u) { w |= (uint64_t)*p << ((len & 6u) * 8u); }
    h = (h ^ w) * 0xc4ceb9fe1a85ec53ull;
    h ^= h >> 29;
    return (uint32_t)(h ^ (h >> 32));
}

static uint64_t align_up(uint64_t v, uint32_t a) {
    return a <= 1 ? v : (v + a - 1) & ~((uint64_t)a - 1);
}

static char *arena_printf(Arena *a, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static char *arena_printf(Arena *a, const char *fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) n = 0;
    char *buf = (char *)arena_alloc(a, (size_t)n + 1, 1);
    vsnprintf(buf, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    return buf;
}

typedef struct StrBuf {
    char *data;
    size_t len;
    size_t cap;
    bool on_heap;
} StrBuf;

static void sb_init(StrBuf *sb, size_t init_cap) {
    sb->cap = init_cap ? init_cap : 256;
    sb->len = 0;
    sb->on_heap = true;
    sb->data = (char *)malloc(sb->cap);
    if (sb->data) sb->data[0] = '\0';
}

static void sb_init_stack(StrBuf *sb, char *buf, size_t cap) {
    sb->cap = cap;
    sb->len = 0;
    sb->on_heap = false;
    sb->data = buf;
    sb->data[0] = '\0';
}

static void sb_free(StrBuf *sb) {
    if (sb->on_heap) free(sb->data);
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
    sb->on_heap = false;
}

static void sb_reserve(StrBuf *sb, size_t extra) {
    if (sb->len + extra + 1 <= sb->cap) return;
    size_t ncap = sb->cap ? sb->cap * 2 : 256;
    while (ncap < sb->len + extra + 1) ncap *= 2;
    char *nd;
    if (sb->on_heap) {
        nd = (char *)realloc(sb->data, ncap);
    } else {
        nd = (char *)malloc(ncap);
        if (nd && sb->data) memcpy(nd, sb->data, sb->len + 1);
        sb->on_heap = true;
    }
    if (!nd) abort();
    sb->data = nd;
    sb->cap = ncap;
}

static void sb_append_bytes(StrBuf *sb, const char *p, size_t n) {
    if (!n) return;
    sb_reserve(sb, n);
    if (!sb->data) return;
    memcpy(sb->data + sb->len, p, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
}

static void sb_append_char(StrBuf *sb, char c) {
    sb_append_bytes(sb, &c, 1);
}

static void sb_append_cstr(StrBuf *sb, const char *s) {
    if (s) sb_append_bytes(sb, s, strlen(s));
}

static char *read_entire_file(const char *path, size_t *out_len) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
        close(fd);
        return NULL;
    }
    size_t sz = (size_t)st.st_size;
    char *buf = (char *)malloc(sz + 1);
    if (!buf) { close(fd); return NULL; }
    size_t got = 0;
    while (got < sz) {
        ssize_t n = read(fd, buf + got, sz - got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        got += (size_t)n;
    }
    close(fd);
    buf[got] = '\0';
    if (out_len) *out_len = got;
    return buf;
}

static bool file_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static const char *external_path(const ClangImportConfig *cfg, const char *path) {
    return cfg && cfg->external ? cfg->external(cfg->find_ctx, path, NULL) : path;
}

/* File identity and contents come from the backing file. A virtual header
 * can still include siblings relative to its location in the overlay. */
static const char *header_backing(const ClangImportConfig *cfg, const char **name) {
    if (!cfg || !cfg->external) return *name;
    bool external = false;
    const char *path = cfg->external(cfg->find_ctx, *name, &external);
    if (external) *name = path;
    return path;
}

/* ---- Arena-owned file cache shared across modulemap imports of one compilation ---- */

typedef struct CfRealEntry {
    const char *key;
    const char *canon;                   /* NULL if realpath failed */
    uint32_t hash;
} CfRealEntry;

typedef struct CfStatEntry {
    const char *key;
    uint32_t hash;
    bool exists;
} CfStatEntry;

typedef struct CfTextEntry {
    const char *key;
    const char *clean;
    size_t len;
    uint32_t hash;
    bool found;
} CfTextEntry;

struct ClangFileCache {
    pthread_mutex_t mu;
    Arena *arena;
    CfRealEntry *reals;
    uint32_t real_cap, real_count;
    CfStatEntry *stats;
    uint32_t stat_cap, stat_count;
    CfTextEntry *texts;
    uint32_t text_cap, text_count;
};

struct ClangFileCache *clang_file_cache_new(Arena *arena) {
    if (!arena) return NULL;
    struct ClangFileCache *c = ARENA_ALLOC(arena, struct ClangFileCache);
    pthread_mutex_init(&c->mu, NULL);
    c->arena = arena;
    return c;
}

static const char *cf_copy_str(Arena *a, const char *s, size_t len) {
    char *p = arena_alloc(a, len + 1, 1);
    if (len) memcpy(p, s, len);
    p[len] = '\0';
    return p;
}

static void cf_grow_reals(struct ClangFileCache *c) {
    uint32_t ncap = c->real_cap ? c->real_cap * 2u : 256u;
    CfRealEntry *nt = ARENA_ALLOC_N(c->arena, CfRealEntry, ncap);
    for (uint32_t i = 0; i < c->real_cap; i++) {
        if (!c->reals[i].key) continue;
        uint32_t idx = c->reals[i].hash & (ncap - 1u);
        while (nt[idx].key) idx = (idx + 1u) & (ncap - 1u);
        nt[idx] = c->reals[i];
    }
    c->reals = nt;
    c->real_cap = ncap;
}

static const char *cf_realpath(struct ClangFileCache *c, const char *path) {
    if (!path || !c) return NULL;
    size_t len = strlen(path);
    uint32_t h = fnv1a_32(path, len);
    pthread_mutex_lock(&c->mu);
    if (c->real_cap) {
        uint32_t idx = h & (c->real_cap - 1u);
        while (c->reals[idx].key) {
            if (c->reals[idx].hash == h && !strcmp(c->reals[idx].key, path)) {
                const char *res = c->reals[idx].canon;
                pthread_mutex_unlock(&c->mu);
                return res;
            }
            idx = (idx + 1u) & (c->real_cap - 1u);
        }
    }
    pthread_mutex_unlock(&c->mu);
    char *r = realpath(path, NULL);
    pthread_mutex_lock(&c->mu);
    if (c->real_cap) {
        uint32_t idx = h & (c->real_cap - 1u);
        while (c->reals[idx].key) {
            if (c->reals[idx].hash == h && !strcmp(c->reals[idx].key, path)) {
                const char *res = c->reals[idx].canon;
                pthread_mutex_unlock(&c->mu);
                free(r);
                return res;
            }
            idx = (idx + 1u) & (c->real_cap - 1u);
        }
    }
    const char *canon = r ? cf_copy_str(c->arena, r, strlen(r)) : NULL;
    free(r);
    if (c->real_count * 2u >= c->real_cap) cf_grow_reals(c);
    uint32_t idx = h & (c->real_cap - 1u);
    while (c->reals[idx].key) idx = (idx + 1u) & (c->real_cap - 1u);
    c->reals[idx] = (CfRealEntry){cf_copy_str(c->arena, path, len), canon, h};
    c->real_count++;
    pthread_mutex_unlock(&c->mu);
    return canon;
}

static void cf_grow_stats(struct ClangFileCache *c) {
    uint32_t ncap = c->stat_cap ? c->stat_cap * 2u : 512u;
    CfStatEntry *nt = ARENA_ALLOC_N(c->arena, CfStatEntry, ncap);
    for (uint32_t i = 0; i < c->stat_cap; i++) {
        if (!c->stats[i].key) continue;
        uint32_t idx = c->stats[i].hash & (ncap - 1u);
        while (nt[idx].key) idx = (idx + 1u) & (ncap - 1u);
        nt[idx] = c->stats[i];
    }
    c->stats = nt;
    c->stat_cap = ncap;
}

static bool cf_file_exists(struct ClangFileCache *c, const char *path) {
    if (!c) return file_exists(path);
    size_t len = strlen(path);
    uint32_t h = fnv1a_32(path, len);
    pthread_mutex_lock(&c->mu);
    if (c->stat_cap) {
        uint32_t idx = h & (c->stat_cap - 1u);
        while (c->stats[idx].key) {
            if (c->stats[idx].hash == h && !strcmp(c->stats[idx].key, path)) {
                bool res = c->stats[idx].exists;
                pthread_mutex_unlock(&c->mu);
                return res;
            }
            idx = (idx + 1u) & (c->stat_cap - 1u);
        }
    }
    pthread_mutex_unlock(&c->mu);
    bool ex = file_exists(path);
    pthread_mutex_lock(&c->mu);
    if (c->stat_cap) {
        uint32_t idx = h & (c->stat_cap - 1u);
        while (c->stats[idx].key) {
            if (c->stats[idx].hash == h && !strcmp(c->stats[idx].key, path)) {
                bool res = c->stats[idx].exists;
                pthread_mutex_unlock(&c->mu);
                return res;
            }
            idx = (idx + 1u) & (c->stat_cap - 1u);
        }
    }
    if (c->stat_count * 2u >= c->stat_cap) cf_grow_stats(c);
    uint32_t idx = h & (c->stat_cap - 1u);
    while (c->stats[idx].key) idx = (idx + 1u) & (c->stat_cap - 1u);
    c->stats[idx] = (CfStatEntry){cf_copy_str(c->arena, path, len), h, ex};
    c->stat_count++;
    pthread_mutex_unlock(&c->mu);
    return ex;
}

static char *pp_strip_comments_and_continuations(const char *src, size_t len, size_t *out_len);

static void cf_grow_texts(struct ClangFileCache *c) {
    uint32_t ncap = c->text_cap ? c->text_cap * 2u : 256u;
    CfTextEntry *nt = ARENA_ALLOC_N(c->arena, CfTextEntry, ncap);
    for (uint32_t i = 0; i < c->text_cap; i++) {
        if (!c->texts[i].key) continue;
        uint32_t idx = c->texts[i].hash & (ncap - 1u);
        while (nt[idx].key) idx = (idx + 1u) & (ncap - 1u);
        nt[idx] = c->texts[i];
    }
    c->texts = nt;
    c->text_cap = ncap;
}

static const char *cf_read_clean(struct ClangFileCache *c, const char *key, const char *path, size_t *out_len) {
    if (!c) return NULL;
    size_t klen = strlen(key);
    uint32_t h = fnv1a_32(key, klen);
    pthread_mutex_lock(&c->mu);
    if (c->text_cap) {
        uint32_t idx = h & (c->text_cap - 1u);
        while (c->texts[idx].key) {
            if (c->texts[idx].hash == h && !strcmp(c->texts[idx].key, key)) {
                *out_len = c->texts[idx].len;
                const char *res = c->texts[idx].found ? c->texts[idx].clean : NULL;
                pthread_mutex_unlock(&c->mu);
                return res;
            }
            idx = (idx + 1u) & (c->text_cap - 1u);
        }
    }
    pthread_mutex_unlock(&c->mu);
    size_t raw_len = 0, clen = 0;
    char *raw = read_entire_file(path, &raw_len);
    char *stripped = raw ? pp_strip_comments_and_continuations(raw, raw_len, &clen) : NULL;
    bool found = raw != NULL;
    free(raw);
    pthread_mutex_lock(&c->mu);
    if (c->text_cap) {
        uint32_t idx = h & (c->text_cap - 1u);
        while (c->texts[idx].key) {
            if (c->texts[idx].hash == h && !strcmp(c->texts[idx].key, key)) {
                *out_len = c->texts[idx].len;
                const char *res = c->texts[idx].found ? c->texts[idx].clean : NULL;
                pthread_mutex_unlock(&c->mu);
                free(stripped);
                return res;
            }
            idx = (idx + 1u) & (c->text_cap - 1u);
        }
    }
    const char *clean = stripped ? cf_copy_str(c->arena, stripped, clen) : NULL;
    free(stripped);
    if (c->text_count * 2u >= c->text_cap) cf_grow_texts(c);
    uint32_t idx = h & (c->text_cap - 1u);
    while (c->texts[idx].key) idx = (idx + 1u) & (c->text_cap - 1u);
    c->texts[idx] = (CfTextEntry){cf_copy_str(c->arena, key, klen), clean, clen, h, found};
    c->text_count++;
    *out_len = clen;
    pthread_mutex_unlock(&c->mu);
    return clean;
}

static char *path_dirname_malloc(const char *path) {
    const char *slash = strrchr(path, '/');
    if (!slash) {
        char *d = (char *)malloc(2);
        d[0] = '.'; d[1] = '\0';
        return d;
    }
    size_t len = (size_t)(slash - path);
    if (len == 0) len = 1;
    char *d = (char *)malloc(len + 1);
    memcpy(d, path, len);
    d[len] = '\0';
    return d;
}

/* Bit 0: ident start, bit 1: ident char. Avoids libc locale checks in lexer/pp hot loops. */
static const uint8_t k_ident_lut[256] = {
    ['$'] = 3, ['0'] = 2, ['1'] = 2, ['2'] = 2, ['3'] = 2, ['4'] = 2,
    ['5'] = 2, ['6'] = 2, ['7'] = 2, ['8'] = 2, ['9'] = 2,
    ['A'] = 3, ['B'] = 3, ['C'] = 3, ['D'] = 3, ['E'] = 3, ['F'] = 3, ['G'] = 3, ['H'] = 3, ['I'] = 3,
    ['J'] = 3, ['K'] = 3, ['L'] = 3, ['M'] = 3, ['N'] = 3, ['O'] = 3, ['P'] = 3, ['Q'] = 3, ['R'] = 3,
    ['S'] = 3, ['T'] = 3, ['U'] = 3, ['V'] = 3, ['W'] = 3, ['X'] = 3, ['Y'] = 3, ['Z'] = 3,
    ['_'] = 3,
    ['a'] = 3, ['b'] = 3, ['c'] = 3, ['d'] = 3, ['e'] = 3, ['f'] = 3, ['g'] = 3, ['h'] = 3, ['i'] = 3,
    ['j'] = 3, ['k'] = 3, ['l'] = 3, ['m'] = 3, ['n'] = 3, ['o'] = 3, ['p'] = 3, ['q'] = 3, ['r'] = 3,
    ['s'] = 3, ['t'] = 3, ['u'] = 3, ['v'] = 3, ['w'] = 3, ['x'] = 3, ['y'] = 3, ['z'] = 3,
};

static inline bool is_ident_start(int c) {
    return (k_ident_lut[(unsigned char)c] & 1u) != 0;
}

static inline bool is_ident_char(int c) {
    return (k_ident_lut[(unsigned char)c] & 2u) != 0;
}

static void trim_ws(const char **p, const char *end) {
    while (*p < end && isspace((unsigned char)**p)) (*p)++;
}

static bool is_preserved_decl_macro(const char *name, size_t len) {
    if (len >= 6 && !memcmp(name, "__API_", 6)) {
        name += 2;
        len -= 2;
    }
    if (len >= 12 && !memcmp(name, "API_", 4)) {
        StrView id = sv_make(name, (uint32_t)len);
        return sv_eq_cstr(id, "API_AVAILABLE") || sv_eq_cstr(id, "API_UNAVAILABLE") ||
               sv_eq_cstr(id, "API_DEPRECATED") || sv_eq_cstr(id, "API_DEPRECATED_WITH_REPLACEMENT");
    }
    if (len < 7 || (name[0] != 'N' && name[0] != 'C' && name[0] != 'S' && name[0] != '_'))
        return false;
    /* Retain annotations until their declaration has been parsed. */
    static const struct { const char *s; uint8_t len; } k_pres[] = {
        {"NS_ENUM", 7}, {"NS_OPTIONS", 10}, {"NS_CLOSED_ENUM", 14}, {"NS_ERROR_ENUM", 13},
        {"CF_ENUM", 7}, {"CF_OPTIONS", 10}, {"CF_CLOSED_ENUM", 14},
        {"NS_TYPED_ENUM", 13}, {"NS_TYPED_EXTENSIBLE_ENUM", 24},
        {"CF_TYPED_ENUM", 13}, {"CF_TYPED_EXTENSIBLE_ENUM", 24},
        {"NS_SWIFT_NAME", 13}, {"CF_SWIFT_NAME", 13}, {"SWIFT_NAME", 10},
        {"NS_REFINED_FOR_SWIFT", 20}, {"CF_REFINED_FOR_SWIFT", 20},
        {"CF_BRIDGED_TYPE", 15}, {"CF_BRIDGED_MUTABLE_TYPE", 23},
        {"NS_SWIFT_NEWTYPE", 16}, {"NS_SWIFT_EXTENSIBLE_STRING_ENUM", 31},
        {"NS_ASSUME_NONNULL_BEGIN", 23}, {"NS_ASSUME_NONNULL_END", 21},
        {"CF_ASSUME_NONNULL_BEGIN", 23}, {"CF_ASSUME_NONNULL_END", 21},
        {"NS_HEADER_AUDIT_BEGIN", 21}, {"NS_HEADER_AUDIT_END", 19},
        {"CF_HEADER_AUDIT_BEGIN", 21}, {"CF_HEADER_AUDIT_END", 19},
        {"_Nullable", 9}, {"_Nonnull", 8}, {"_Null_unspecified", 17},
        {"__nullable", 10}, {"__nonnull", 9},
    };
    for (size_t i = 0; i < sizeof(k_pres) / sizeof(k_pres[0]); i++) {
        if (k_pres[i].len == len && memcmp(k_pres[i].s, name, len) == 0) return true;
    }
    return false;
}

/* ============================================================================
 * Public config & lookup helpers
 * ========================================================================== */

void clang_import_config_init(ClangImportConfig *cfg) {
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->platform = "macos";
    cfg->minos = "17.0";
    cfg->enable_objc = true;
    cfg->export_defines = true;
    cfg->export_static_inline = false;
    cfg->max_include_depth = 64;
}

/* Store vector positions, never pointers into growing declaration arrays. */
typedef enum NameKind {
    IDX_TYPE, IDX_STRUCT, IDX_ENUM, IDX_CASE, IDX_FUNC, IDX_CONST, IDX_TYPEDEF,
    IDX_CLASS, IDX_PROTOCOL
} NameKind;

typedef struct NameSlot {
    StrView name;
    NameKind kind;
    uint32_t pos, member;
} NameSlot;

struct ClangImportIndex {
    NameSlot *slots;
    uint32_t count, capacity;
};

static NameSlot *name_slot(const struct ClangImportIndex *idx, NameKind kind, StrView name) {
    uint32_t mask = idx->capacity - 1;
    uint32_t i = (sv_hash(name) ^ (kind * 2654435761u)) & mask;
    while (idx->slots[i].name.len) {
        NameSlot *s = &idx->slots[i];
        if (s->kind == kind && sv_eq(s->name, name)) return s;
        i = (i + 1) & mask;
    }
    return &idx->slots[i];
}

static uint32_t index_get(const ClangModule *mod, NameKind kind, StrView name) {
    if (!name.len || !mod || !mod->index || !mod->index->capacity) return UINT32_MAX;
    const NameSlot *s = name_slot(mod->index, kind, name);
    return s->name.len ? s->pos : UINT32_MAX;
}

static void index_put(ClangModule *mod, NameKind kind, StrView name, uint32_t pos, uint32_t member) {
    if (!name.len) return;
    struct ClangImportIndex *idx = mod->index;
    if (idx->count * 3 >= idx->capacity * 2) {
        uint32_t old_cap = idx->capacity;
        NameSlot *old = idx->slots;
        idx->capacity = old_cap ? old_cap * 2 : 128;
        idx->slots = ARENA_ALLOC_N(mod->arena, NameSlot, idx->capacity);
        for (uint32_t i = 0; i < old_cap; i++) {
            if (old[i].name.len) *name_slot(idx, old[i].kind, old[i].name) = old[i];
        }
    }
    NameSlot *s = name_slot(idx, kind, name);
    if (!s->name.len) idx->count++;
    *s = (NameSlot){name, kind, pos, member};
}

static void index_alias(ClangModule *mod, NameKind kind, StrView name, uint32_t pos) {
    if (name.len && index_get(mod, kind, name) == UINT32_MAX)
        index_put(mod, kind, name, pos, 0);
}

/* The linear fallback preserves queries on caller-constructed legacy modules. */
#define DEFINE_FIND(suffix, T, kind, array, count) \
const T *clang_mod_find_##suffix(const ClangModule *mod, const char *name) { \
    if (!mod || !name) return NULL; \
    if (!mod->index) { \
        for (uint32_t i = 0; i < mod->count; i++) \
            if (sv_eq_cstr(mod->array[i].name, name)) return &mod->array[i]; \
        return NULL; \
    } \
    uint32_t i = index_get(mod, kind, sv_from_cstr(name)); \
    return i < mod->count ? &mod->array[i] : NULL; \
}
DEFINE_FIND(type, ClangType, IDX_TYPE, types, type_count)
DEFINE_FIND(struct, ClangStruct, IDX_STRUCT, structs, struct_count)
DEFINE_FIND(enum, ClangEnum, IDX_ENUM, enums, enum_count)
DEFINE_FIND(func, ClangFunc, IDX_FUNC, funcs, func_count)
DEFINE_FIND(const, ClangConst, IDX_CONST, consts, const_count)
DEFINE_FIND(typedef, ClangTypedef, IDX_TYPEDEF, typedefs, typedef_count)
#undef DEFINE_FIND

const ClangEnumCase *clang_mod_find_enum_case(const ClangModule *mod, const char *name) {
    if (!mod || !name || !mod->index || !mod->index->capacity) return NULL;
    const NameSlot *s = name_slot(mod->index, IDX_CASE, sv_from_cstr(name));
    if (!s->name.len || s->pos >= mod->enum_count) return NULL;
    const ClangEnum *en = &mod->enums[s->pos];
    return s->member < en->case_count ? &en->cases[s->member] : NULL;
}

static const ClangObjCInterface *find_objc(const ClangModule *mod, StrView name, bool proto) {
    if (!mod || !name.len) return NULL;
    if (!mod->index) {
        for (uint32_t i = 0; i < mod->interface_count; i++)
            if (mod->interfaces[i].is_protocol == proto && sv_eq(mod->interfaces[i].name, name))
                return &mod->interfaces[i];
        return NULL;
    }
    uint32_t i = index_get(mod, proto ? IDX_PROTOCOL : IDX_CLASS, name);
    return i < mod->interface_count ? &mod->interfaces[i] : NULL;
}

const ClangObjCInterface *clang_mod_find_class(const ClangModule *mod, const char *name) {
    return find_objc(mod, sv_from_cstr(name), false);
}

const ClangObjCInterface *clang_mod_find_protocol(const ClangModule *mod, const char *name) {
    return find_objc(mod, sv_from_cstr(name), true);
}

const ClangObjCInterface *clang_mod_find_interface(const ClangModule *mod, const char *name) {
    const ClangObjCInterface *cls = clang_mod_find_class(mod, name);
    const ClangObjCInterface *proto = clang_mod_find_protocol(mod, name);
    return (!cls || (proto && proto < cls)) ? proto : cls;
}

const ClangObjCInterface *clang_mod_superclass(const ClangModule *mod, const ClangObjCInterface *iface) {
    return iface ? find_objc(mod, iface->superclass, false) : NULL;
}

const ClangObjCProperty *clang_mod_find_property(const ClangModule *mod,
                                                const ClangObjCInterface *iface, const char *name) {
    if (!mod || !name) return NULL;
    for (uint32_t n = 0; iface && n < mod->interface_count; n++, iface = clang_mod_superclass(mod, iface)) {
        for (uint32_t i = 0; i < iface->property_count; i++) {
            const ClangObjCProperty *p = &iface->properties[i];
            if (sv_eq_cstr(p->name, name) || (p->swift_name.len && sv_eq_cstr(p->swift_name, name))) return p;
        }
    }
    return NULL;
}

const ClangObjCMethod *clang_mod_find_method(const ClangModule *mod, const ClangObjCInterface *iface,
                                            const char *selector, bool is_class_method) {
    if (!mod || !selector) return NULL;
    for (uint32_t n = 0; iface && n < mod->interface_count; n++, iface = clang_mod_superclass(mod, iface)) {
        for (uint32_t i = 0; i < iface->method_count; i++) {
            const ClangObjCMethod *m = &iface->methods[i];
            if (m->is_class_method == is_class_method && (sv_eq_cstr(m->selector, selector) ||
                (m->swift_name.len && sv_eq_cstr(m->swift_name, selector)))) return m;
        }
    }
    return NULL;
}

/* ============================================================================
 * Stage 1: Integrated C11 Preprocessor (streaming #include/#import/#if/#define)
 * ========================================================================== */

typedef struct MacroDef {
    char *name;
    size_t name_len;
    char *body;
    size_t body_len;
    char **params;
    uint32_t param_count;
    bool is_func_like;
    bool is_variadic;
    bool expanding;
    bool from_user_header;
    bool predefined;
    const char *file;
    struct MacroDef *next;
    struct MacroDef *next_all;
} MacroDef;

typedef struct StrSetNode {
    char *key;
    uint32_t hash;
    struct StrSetNode *next;
} StrSetNode;

typedef struct MacroSlot {
    uint32_t hash;
    uint32_t name_len;
    MacroDef *def; /* NULL: empty, MACRO_TOMB: deleted */
} MacroSlot;

#define MACRO_TOMB ((MacroDef *)(uintptr_t)1)

typedef struct Preproc {
    Arena *arena;
    const ClangImportConfig *cfg;
    MacroSlot *macro_ht;
    uint32_t macro_ht_cap;
    uint32_t macro_ht_used; /* live + tombstones */
    MacroDef *macro_list;
    MacroDef *macro_tail;
    uint32_t macro_count;

    StrSetNode **once_ht;
    uint32_t once_ht_cap;

    StrBuf out;
    uint32_t include_depth;
    uint32_t max_include_depth;
    uint32_t expand_depth;
    uint32_t counter;
    const char *module_dir;
    const char *module_name;
    const char *include_dir;
    const char *cur_path;

    uint32_t headers_parsed;
    uint32_t bytes_lexed;
    uint32_t directives_processed;
    uint32_t skipped_errors;

    bool plain;                  /* clang_import_text: nothing stays unexpanded, and files are marked */
    const char *file;            /* plain: the one being read */
    const char *trouble;
    ClangInclude *includes;
    uint32_t include_count;
    uint32_t include_cap;
} Preproc;

/* The older parser recovers from everything; whoever wants the text has to know. */
static void pp_trouble(Preproc *pp, const char *what, const char *name, size_t len) {
    pp->skipped_errors++;
    if (pp->plain && !pp->trouble) {
        pp->trouble = arena_printf(pp->arena, "%s: %s %.*s", pp->file ? pp->file : "-", what, (int)len, name);
    }
}

static void pp_init(Preproc *pp, Arena *arena, const ClangImportConfig *cfg) {
    memset(pp, 0, sizeof(*pp));
    pp->arena = arena;
    pp->cfg = cfg;
    pp->macro_ht_cap = cfg && cfg->include_dir_count ? 8192 : 1024;
    pp->macro_ht = (MacroSlot *)calloc(pp->macro_ht_cap, sizeof(MacroSlot));
    pp->once_ht_cap = 256;
    pp->once_ht = (StrSetNode **)calloc(pp->once_ht_cap, sizeof(StrSetNode *));
    pp->max_include_depth = (cfg && cfg->max_include_depth) ? cfg->max_include_depth : 64;
    sb_init(&pp->out, 16 * 1024);
}

static void pp_free(Preproc *pp) {
    MacroDef *m = pp->macro_list;
    while (m) {
        MacroDef *next = m->next_all;
        free(m->name);
        free(m->body);
        if (m->params) {
            for (uint32_t i = 0; i < m->param_count; i++) free(m->params[i]);
            free(m->params);
        }
        free(m);
        m = next;
    }
    free(pp->macro_ht);
    for (uint32_t i = 0; i < pp->once_ht_cap; i++) {
        StrSetNode *n = pp->once_ht[i];
        while (n) {
            StrSetNode *next = n->next;
            free(n->key);
            free(n);
            n = next;
        }
    }
    free(pp->once_ht);
    free(pp->includes);
    sb_free(&pp->out);
}

static bool pp_set_contains(Preproc *pp, const char *key) {
    uint32_t h = fnv1a_32(key, strlen(key));
    uint32_t idx = h & (pp->once_ht_cap - 1u);
    for (StrSetNode *n = pp->once_ht[idx]; n; n = n->next) {
        if (n->hash == h && strcmp(n->key, key) == 0) return true;
    }
    return false;
}

static void pp_set_add(Preproc *pp, const char *key) {
    if (pp_set_contains(pp, key)) return;
    uint32_t h = fnv1a_32(key, strlen(key));
    uint32_t idx = h & (pp->once_ht_cap - 1u);
    StrSetNode *n = (StrSetNode *)malloc(sizeof(StrSetNode));
    n->key = strdup(key);
    n->hash = h;
    n->next = pp->once_ht[idx];
    pp->once_ht[idx] = n;
}

static void pp_rehash_macros(Preproc *pp) {
    uint32_t ncap = pp->macro_count * 2u >= pp->macro_ht_cap ? pp->macro_ht_cap * 2u : pp->macro_ht_cap;
    MacroSlot *nt = (MacroSlot *)calloc(ncap, sizeof(MacroSlot));
    if (!nt) abort();
    uint32_t mask = ncap - 1u;
    uint32_t live = 0;
    for (uint32_t i = 0; i < pp->macro_ht_cap; i++) {
        MacroDef *m = pp->macro_ht[i].def;
        if (!m || m == MACRO_TOMB) continue;
        uint32_t idx = pp->macro_ht[i].hash & mask;
        while (nt[idx].def) idx = (idx + 1u) & mask;
        nt[idx] = pp->macro_ht[i];
        live++;
    }
    free(pp->macro_ht);
    pp->macro_ht = nt;
    pp->macro_ht_cap = ncap;
    pp->macro_ht_used = live;
}

static MacroDef *pp_find_macro(Preproc *pp, const char *name, size_t len) {
    uint32_t h = fnv1a_32(name, len);
    uint32_t mask = pp->macro_ht_cap - 1u;
    uint32_t idx = h & mask;
    for (;;) {
        MacroSlot s = pp->macro_ht[idx];
        if (!s.def) return NULL;
        if (s.def != MACRO_TOMB && s.hash == h && s.name_len == len &&
            memcmp(s.def->name, name, len) == 0) return s.def;
        idx = (idx + 1u) & mask;
    }
}

static void pp_remove_macro(Preproc *pp, const char *name, size_t len) {
    uint32_t h = fnv1a_32(name, len);
    uint32_t mask = pp->macro_ht_cap - 1u;
    uint32_t idx = h & mask;
    for (;;) {
        MacroSlot *s = &pp->macro_ht[idx];
        if (!s->def) return;
        if (s->def != MACRO_TOMB && s->hash == h && s->name_len == len &&
            memcmp(s->def->name, name, len) == 0) {
            s->def = MACRO_TOMB;
            return;
        }
        idx = (idx + 1u) & mask;
    }
}

static void pp_define_macro(Preproc *pp, const char *name, size_t name_len,
                            const char *body, size_t body_len,
                            char **params, uint32_t param_count,
                            bool is_func_like, bool is_variadic,
                            bool from_user, bool predefined) {
    pp_remove_macro(pp, name, name_len);
    MacroDef *m = (MacroDef *)calloc(1, sizeof(MacroDef));
    m->name = (char *)malloc(name_len + 1);
    memcpy(m->name, name, name_len);
    m->name[name_len] = '\0';
    m->name_len = name_len;
    m->body = (char *)malloc(body_len + 1);
    if (body_len && body) memcpy(m->body, body, body_len);
    m->body[body_len] = '\0';
    m->body_len = body_len;
    m->params = params;
    m->param_count = param_count;
    m->is_func_like = is_func_like;
    m->is_variadic = is_variadic;
    m->from_user_header = from_user;
    m->predefined = predefined;
    m->file = pp->file;

    m->next_all = pp->macro_list;
    pp->macro_list = m;
    if ((pp->macro_ht_used + 1u) * 3u >= pp->macro_ht_cap * 2u) pp_rehash_macros(pp);
    uint32_t h = fnv1a_32(name, name_len);
    uint32_t mask = pp->macro_ht_cap - 1u;
    uint32_t idx = h & mask;
    while (pp->macro_ht[idx].def && pp->macro_ht[idx].def != MACRO_TOMB) idx = (idx + 1u) & mask;
    if (!pp->macro_ht[idx].def) pp->macro_ht_used++;
    pp->macro_ht[idx] = (MacroSlot){h, (uint32_t)name_len, m};
    pp->macro_count++;
}

static void pp_define_cstr(Preproc *pp, const char *name, const char *val, bool predefined) {
    pp_define_macro(pp, name, strlen(name), val ? val : "", val ? strlen(val) : 0,
                    NULL, 0, false, false, !predefined, predefined);
}

/* Headers supply fallbacks when the preprocessor lacks an operator. */
static const char *const pp_operators[] = {
    "__has_feature", "__has_extension", "__has_attribute", "__has_builtin",
    "__has_include", "__has_include_next", "__is_target_arch", "__is_target_os", "__is_target_vendor",
    "__is_target_environment", NULL
};

static uint32_t pp_min_version(const char *v, uint32_t fallback) {
    if (!v || !*v) return fallback;
    uint32_t version = 0;
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t part = 0;
        if (*v) {
            if (*v < '0' || *v > '9') return fallback;
            while (*v >= '0' && *v <= '9') {
                part = part * 10 + (uint32_t)(*v++ - '0');
                if (part > 99) return fallback;
            }
            if (*v && *v++ != '.') return fallback;
        }
        version = version * 100 + part;
    }
    return *v ? fallback : version;
}

static void pp_define_predefined(Preproc *pp) {
    const char *plat = (pp->cfg && pp->cfg->platform) ? pp->cfg->platform : "macos";
    pp_define_cstr(pp, "__APPLE__", "1", true);
    pp_define_cstr(pp, "__MACH__", "1", true);
    for (unsigned i = 0; pp_operators[i]; ++i)
        pp_define_cstr(pp, pp_operators[i], pp_operators[i], true);
    pp_define_cstr(pp, "__BLOCKS__", "1", true);
    pp_define_cstr(pp, "__SIZEOF_SIZE_T__", "8", true);
    pp_define_cstr(pp, "__SIZEOF_PTRDIFF_T__", "8", true);
    pp_define_cstr(pp, "__SIZEOF_LONG_LONG__", "8", true);
    pp_define_cstr(pp, "__SIZEOF_INT128__", "16", true);
    pp_define_cstr(pp, "__INTPTR_WIDTH__", "64", true);
    pp_define_cstr(pp, "__INT_MAX__", "2147483647", true);
    pp_define_cstr(pp, "__LONG_MAX__", "9223372036854775807L", true);
    pp_define_cstr(pp, "__LONG_LONG_MAX__", "9223372036854775807LL", true);
    pp_define_cstr(pp, "__SIZE_MAX__", "18446744073709551615UL", true);
    pp_define_cstr(pp, "TARGET_CPU_ARM64", "1", true);
    pp_define_cstr(pp, "TARGET_RT_64_BIT", "1", true);
    pp_define_cstr(pp, "__arm64__", "1", true);
    pp_define_cstr(pp, "__arm64", "1", true);
    pp_define_cstr(pp, "__aarch64__", "1", true);
    pp_define_cstr(pp, "__AARCH64EL__", "1", true);
    pp_define_cstr(pp, "__LP64__", "1", true);
    pp_define_cstr(pp, "__LITTLE_ENDIAN__", "1", true);
    pp_define_cstr(pp, "__ORDER_LITTLE_ENDIAN__", "1234", true);
    pp_define_cstr(pp, "__ORDER_BIG_ENDIAN__", "4321", true);
    pp_define_cstr(pp, "__BYTE_ORDER__", "1234", true);
    pp_define_cstr(pp, "__ATOMIC_RELAXED", "0", true);
    pp_define_cstr(pp, "__ATOMIC_CONSUME", "1", true);
    pp_define_cstr(pp, "__ATOMIC_ACQUIRE", "2", true);
    pp_define_cstr(pp, "__ATOMIC_RELEASE", "3", true);
    pp_define_cstr(pp, "__ATOMIC_ACQ_REL", "4", true);
    pp_define_cstr(pp, "__ATOMIC_SEQ_CST", "5", true);
    pp_define_cstr(pp, "__STDC__", "1", true);
    pp_define_cstr(pp, "__STDC_VERSION__", "201112L", true);
    pp_define_cstr(pp, "__SIZEOF_POINTER__", "8", true);
    pp_define_cstr(pp, "__SIZEOF_LONG__", "8", true);
    pp_define_cstr(pp, "__SIZEOF_INT__", "4", true);
    pp_define_cstr(pp, "__SIZEOF_SHORT__", "2", true);
    pp_define_cstr(pp, "__SIZEOF_DOUBLE__", "8", true);
    pp_define_cstr(pp, "__SIZEOF_FLOAT__", "4", true);
    pp_define_cstr(pp, "__SIZE_TYPE__", "long unsigned int", true);
    pp_define_cstr(pp, "__PTRDIFF_TYPE__", "long int", true);
    pp_define_cstr(pp, "__INT64_TYPE__", "long long int", true);
    pp_define_cstr(pp, "__UINT64_TYPE__", "long long unsigned int", true);
    pp_define_cstr(pp, "__INT32_TYPE__", "int", true);
    pp_define_cstr(pp, "__UINT32_TYPE__", "unsigned int", true);
    pp_define_cstr(pp, "__INT16_TYPE__", "short int", true);
    pp_define_cstr(pp, "__UINT16_TYPE__", "short unsigned int", true);
    pp_define_cstr(pp, "__INT8_TYPE__", "signed char", true);
    pp_define_cstr(pp, "__UINT8_TYPE__", "unsigned char", true);
    pp_define_cstr(pp, "__CHAR_BIT__", "8", true);
    pp_define_cstr(pp, "__clang__", "1", true);
    pp_define_cstr(pp, "__clang_major__", "17", true);
    pp_define_cstr(pp, "__GNUC__", "4", true);
    pp_define_cstr(pp, "__GNUC_MINOR__", "2", true);
    if (pp->plain) {
        pp_define_cstr(pp, "__INTPTR_TYPE__", "long int", true);
        pp_define_cstr(pp, "__UINTPTR_TYPE__", "long unsigned int", true);
        pp_define_cstr(pp, "__INTMAX_TYPE__", "long int", true);
        pp_define_cstr(pp, "__UINTMAX_TYPE__", "long unsigned int", true);
        pp_define_cstr(pp, "__WCHAR_TYPE__", "int", true);
        pp_define_cstr(pp, "__WINT_TYPE__", "int", true);
        pp_define_cstr(pp, "__SCHAR_MAX__", "127", true);
        pp_define_cstr(pp, "__SHRT_MAX__", "32767", true);
        pp_define_cstr(pp, "__OBJC_BOOL_IS_BOOL", "1", true);
        pp_define_cstr(pp, "__STDC_HOSTED__", "1", true);
        pp_define_cstr(pp, "__ARM_NEON", "1", true);
        pp_define_cstr(pp, "__ARM_64BIT_STATE", "1", true);
        pp_define_cstr(pp, "__ARM_ARCH", "8", true);
        pp_define_cstr(pp, "__GNUC_STDC_INLINE__", "1", true);
        pp_define_cstr(pp, "__PRAGMA_REDEFINE_EXTNAME", "1", true);
        pp_define_cstr(pp, "__USER_LABEL_PREFIX__", "_", true);
        pp_define_cstr(pp, "__strong", "__attribute__((objc_ownership(strong)))", true);
        pp_define_cstr(pp, "__weak", "__attribute__((objc_ownership(weak)))", true);
        pp_define_cstr(pp, "__unsafe_unretained", "__attribute__((objc_ownership(none)))", true);
        pp_define_cstr(pp, "__autoreleasing", "__attribute__((objc_ownership(autoreleasing)))", true);
    }

    if (!pp->cfg || pp->cfg->enable_objc) {
        pp_define_cstr(pp, "__OBJC__", "1", true);
        pp_define_cstr(pp, "__OBJC2__", "1", true);
    }

    bool sim = strstr(plat, "-simulator") != NULL;
    bool ios = !strcmp(plat, "ios") || !strcmp(plat, "ios-simulator");
    bool tv = !strncmp(plat, "tvos", 4), watch = !strncmp(plat, "watchos", 7);
    bool mac = !ios && !tv && !watch;
    const char *minos = pp->cfg ? pp->cfg->minos : NULL;
    char version[16];
    snprintf(version, sizeof(version), "%u", pp_min_version(minos, mac ? 140000 : 170000));
    pp_define_cstr(pp, "TARGET_OS_MAC", "1", true);
    pp_define_cstr(pp, "TARGET_OS_OSX", mac ? "1" : "0", true);
    pp_define_cstr(pp, "TARGET_OS_IPHONE", mac ? "0" : "1", true);
    pp_define_cstr(pp, "TARGET_OS_IOS", ios ? "1" : "0", true);
    pp_define_cstr(pp, "TARGET_OS_TV", tv ? "1" : "0", true);
    pp_define_cstr(pp, "TARGET_OS_WATCH", watch ? "1" : "0", true);
    pp_define_cstr(pp, "TARGET_OS_SIMULATOR", sim ? "1" : "0", true);
    pp_define_cstr(pp, "__ENVIRONMENT_OS_VERSION_MIN_REQUIRED__", version, true);
    pp_define_cstr(pp, mac ? "__ENVIRONMENT_MAC_OS_X_VERSION_MIN_REQUIRED__" :
                       tv ? "__ENVIRONMENT_TV_OS_VERSION_MIN_REQUIRED__" :
                       watch ? "__ENVIRONMENT_WATCH_OS_VERSION_MIN_REQUIRED__" :
                       "__ENVIRONMENT_IPHONE_OS_VERSION_MIN_REQUIRED__", version, true);

    /* User -D defines */
    if (pp->cfg && pp->cfg->defines) {
        for (uint32_t i = 0; i < pp->cfg->define_count; i++) {
            const char *d = pp->cfg->defines[i];
            if (!d) continue;
            const char *eq = strchr(d, '=');
            if (eq) {
                pp_define_macro(pp, d, (size_t)(eq - d), eq + 1, strlen(eq + 1),
                                NULL, 0, false, false, true, false);
            } else {
                pp_define_cstr(pp, d, "1", false);
            }
        }
    }
}

/* ---- Constant expression evaluator (used for #if, #define, enums) ---- */

typedef struct ConstExprParser {
    const char *p;
    const char *end;
    Preproc *pp;           /* optional, for defined(X) / macro lookup */
    bool in_pp_if;
    bool all_resolved;     /* set false if an unknown identifier is hit */
    bool saw_value;        /* set true if a literal/enum/macro value is hit */
    const ClangEnumCase *enum_cases;
    uint32_t enum_case_count;
    const struct Parser *decls;
    uint32_t depth;
} ConstExprParser;

static const ClangType *lookup_type(const struct Parser *, StrView);
static StrView trimmed(const char *, const char *);
static int64_t ce_parse_ternary(ConstExprParser *c);
static int64_t ce_parse_unary(ConstExprParser *c);

static void ce_skip_ws(ConstExprParser *c) {
    while (c->p < c->end && isspace((unsigned char)*c->p)) c->p++;
}

static int64_t ce_parse_int_lit(ConstExprParser *c) {
    ce_skip_ws(c);
    const char *start = c->p;
    uint64_t val = 0;
    if (c->end - c->p >= 2 && c->p[0] == '0' && (c->p[1] == 'x' || c->p[1] == 'X')) {
        c->p += 2;
        while (c->p < c->end && isxdigit((unsigned char)*c->p)) {
            char ch = *c->p++;
            uint64_t d = (ch >= '0' && ch <= '9') ? (uint64_t)(ch - '0') :
                         (ch >= 'a' && ch <= 'f') ? (uint64_t)(ch - 'a' + 10) :
                                                    (uint64_t)(ch - 'A' + 10);
            val = (val << 4) | d;
        }
    } else if (c->end - c->p >= 2 && c->p[0] == '0' && (c->p[1] == 'b' || c->p[1] == 'B')) {
        c->p += 2;
        while (c->p < c->end && (*c->p == '0' || *c->p == '1')) {
            val = (val << 1) | (uint64_t)(*c->p++ - '0');
        }
    } else if (c->p < c->end && c->p[0] == '0') {
        while (c->p < c->end && *c->p >= '0' && *c->p <= '7') {
            val = (val << 3) | (uint64_t)(*c->p++ - '0');
        }
    } else {
        while (c->p < c->end && isdigit((unsigned char)*c->p)) {
            val = val * 10u + (uint64_t)(*c->p++ - '0');
        }
    }
    /* Consume integer suffixes U/L/UL/ULL/LL */
    while (c->p < c->end && (*c->p == 'u' || *c->p == 'U' || *c->p == 'l' || *c->p == 'L')) {
        c->p++;
    }
    if (start == c->p) c->all_resolved = false;
    return (int64_t)val;
}

static bool lookup_integer(const struct Parser *ps, StrView name, int64_t *value);

static int64_t ce_lookup_enum_ident(ConstExprParser *c, const char *name, size_t len, bool *found) {
    *found = false;
    for (uint32_t i = 0; i < c->enum_case_count; i++) {
        if (c->enum_cases[i].name.len == len && memcmp(c->enum_cases[i].name.ptr, name, len) == 0) {
            *found = true;
            return c->enum_cases[i].value;
        }
    }
    if (c->decls) {
        int64_t v = 0;
        *found = lookup_integer(c->decls, sv_make(name, (uint32_t)len), &v);
        return v;
    }
    return 0;
}

static char *pp_resolve_include(Preproc *, const char *, const char *, bool);
static char *pp_resolve_include_next(Preproc *, const char *, const char *, bool);

/* Clang knows every attribute that headers ask for; of the features, those of Objective-C, blocks and nullability. */
static bool pp_test_plain(StrView op, StrView arg, bool *answer) {
    static const char *const starts[] = {"attribute_", "nullability", "objc_", "blocks", "enumerator_attributes",
                                         "c_", "assume_nonnull", "modules", "define_target_os_macros", "arc_cf_code_audited"};
    if (sv_eq_cstr(op, "__has_attribute")) return *answer = true;
    if (sv_eq_cstr(op, "__has_builtin")) return *answer = sv_starts_with_cstr(arg, "__builtin_");
    if (!sv_eq_cstr(op, "__has_feature") && !sv_eq_cstr(op, "__has_extension")) return false;
    *answer = false;
    for (size_t i = 0; i < sizeof starts / sizeof starts[0]; i++) *answer |= sv_starts_with_cstr(arg, starts[i]);
    return true;
}

/* C11 resource headers are supplied by the compiler, outside the sysroot. */
static bool pp_builtin_header(const char *name) {
    return !strcmp(name, "stdbool.h") || !strcmp(name, "stdarg.h");
}

static bool pp_test(Preproc *pp, StrView op, StrView arg) {
    const char *platform = pp->cfg && pp->cfg->platform ? pp->cfg->platform : "macos";
    bool objc = !pp->cfg || pp->cfg->enable_objc, answer = false;
    if (pp->plain && pp_test_plain(op, arg, &answer)) return answer;
    if (sv_eq_cstr(op, "__has_feature") || sv_eq_cstr(op, "__has_extension")) {
        if (sv_starts_with_cstr(arg, "objc_") && !objc) return false;
        static const char *const known[] = {
            "assume_nonnull", "nullability", "blocks", "c_static_assert",
            "c_alignas", "c_alignof", "c_atomic", "c_generic_selections",
            "c_fixed_enum", "enumerator_attributes", "objc_fixed_enum",
            "objc_generics", "objc_arc", "objc_arc_weak", "objc_instancetype",
            "objc_nonfragile_abi", "objc_class_property", "objc_kindof",
            "objc_subscripting", "attribute_availability", "attribute_deprecated_with_message",
            "define_target_os_macros", NULL
        };
        for (size_t i = 0; known[i]; ++i)
            if (sv_eq_cstr(arg, known[i])) return true;
        return false;
    }
    if (sv_eq_cstr(op, "__has_attribute")) {
        static const char *const known[] = {
            "availability", "aligned", "packed", "weak_import", "deprecated", "unavailable",
            "swift_name", "swift_private", "swift_newtype", "swift_wrapper", "enum_extensibility",
            "flag_enum", "objc_bridge", "objc_bridge_mutable", "objc_subclassing_restricted",
            "objc_runtime_name", "objc_boxable", "nonnull", "noescape", "warn_unused_result", NULL
        };
        for (size_t i = 0; known[i]; ++i)
            if (sv_eq_cstr(arg, known[i])) return true;
        return false;
    }
    if (sv_eq_cstr(op, "__has_builtin")) {
        for (size_t i = 0; pp_operators[i]; ++i)
            if (sv_eq_cstr(arg, pp_operators[i])) return true;
        return sv_eq_cstr(arg, "__builtin_offsetof");
    }
    if (sv_eq_cstr(op, "__is_target_arch"))
        return sv_eq_cstr(arg, "arm64") || sv_eq_cstr(arg, "aarch64");
    if (sv_eq_cstr(op, "__is_target_os"))
        return arg.len == strcspn(platform, "-") && !memcmp(arg.ptr, platform, arg.len);
    if (sv_eq_cstr(op, "__is_target_environment"))
        return sv_eq_cstr(arg, "simulator") && strstr(platform, "-simulator");
    if (sv_eq_cstr(op, "__is_target_vendor") && arg.len <= 64) {
        char key[68] = {'_', '_'};
        for (size_t i = 0; i < arg.len; ++i) key[i + 2] = (char)toupper((unsigned char)arg.ptr[i]);
        key[arg.len + 2] = key[arg.len + 3] = '_';
        return pp_find_macro(pp, key, arg.len + 4) != NULL;
    }
    return false;
}

static int64_t ce_parse_primary(ConstExprParser *c) {
    ce_skip_ws(c);
    if (c->p >= c->end) return 0;

    if (*c->p == '(') {
        /* Handle simple C cast like (int32_t)0 or (uint64_t)1 */
        const char *save = c->p;
        c->p++;
        ce_skip_ws(c);
        const char *tstart = c->p;
        while (c->p < c->end && (is_ident_char((unsigned char)*c->p) ||
               isspace((unsigned char)*c->p) || *c->p == '*')) c->p++;
        if (c->decls && c->p < c->end && *c->p == ')' && c->p > tstart) {
            const ClangType *t = lookup_type(c->decls, trimmed(tstart, c->p));
            if (t) {
                c->p++;
                uint64_t v = (uint64_t)ce_parse_unary(c);
                if (t->size && t->size < 8) {
                    uint64_t sign = UINT64_C(1) << (t->size * 8 - 1);
                    v &= 2 * sign - 1;
                    if (v >= sign && !sv_starts_with_cstr(t->swift_name, "UInt")) v |= ~(2 * sign - 1);
                }
                return (int64_t)v;
            }
        }
        c->p = save + 1;
        int64_t v = ce_parse_ternary(c);
        ce_skip_ws(c);
        if (c->p < c->end && *c->p == ')') c->p++;
        else c->all_resolved = false;
        return v;
    }

    if (*c->p == '\'') {
        c->saw_value = true;
        c->p++;
        int64_t v = 0;
        if (c->p < c->end && *c->p == '\\') {
            c->p++;
            if (c->p < c->end) {
                char ch = *c->p++;
                switch (ch) {
                    case 'n': v = '\n'; break;
                    case 'r': v = '\r'; break;
                    case 't': v = '\t'; break;
                    case '0': v = 0; break;
                    default:  v = (unsigned char)ch; break;
                }
            }
        } else if (c->p < c->end) {
            v = (unsigned char)*c->p++;
        }
        if (c->p < c->end && *c->p == '\'') c->p++;
        return v;
    }

    if (isdigit((unsigned char)*c->p)) {
        c->saw_value = true;
        return ce_parse_int_lit(c);
    }

    if (is_ident_start((unsigned char)*c->p)) {
        const char *id = c->p;
        while (c->p < c->end && is_ident_char((unsigned char)*c->p)) c->p++;
        size_t len = (size_t)(c->p - id);

        if (c->decls && ((len == 6 && !memcmp(id, "sizeof", 6)) ||
                         (len == 8 && !memcmp(id, "_Alignof", 8)))) {
            ce_skip_ws(c);
            if (c->p < c->end && *c->p == '(') {
                const char *start = ++c->p;
                while (c->p < c->end && *c->p != ')') c->p++;
                StrView type = trimmed(start, c->p);
                if (c->p < c->end) c->p++;
                if (sv_starts_with_cstr(type, "struct ")) type = sv_make(type.ptr + 7, type.len - 7);
                if (sv_starts_with_cstr(type, "union ")) type = sv_make(type.ptr + 6, type.len - 6);
                if (sv_starts_with_cstr(type, "enum ")) type = sv_make(type.ptr + 5, type.len - 5);
                const ClangType *t = lookup_type(c->decls, type);
                if (t || (type.len && type.ptr[type.len - 1] == '*')) {
                    c->saw_value = true;
                    return !t ? 8 : len == 6 ? t->size : t->align;
                }
            }
            c->all_resolved = false;
            return 0;
        }

        if (c->in_pp_if && len == 7 && memcmp(id, "defined", 7) == 0) {
            ce_skip_ws(c);
            bool paren = false;
            if (c->p < c->end && *c->p == '(') { paren = true; c->p++; ce_skip_ws(c); }
            const char *mstart = c->p;
            while (c->p < c->end && is_ident_char((unsigned char)*c->p)) c->p++;
            size_t mlen = (size_t)(c->p - mstart);
            if (paren) { ce_skip_ws(c); if (c->p < c->end && *c->p == ')') c->p++; }
            return (c->pp && pp_find_macro(c->pp, mstart, mlen) != NULL) ? 1 : 0;
        }

        if ((len == 4 && !memcmp(id, "true", 4)) || (len == 5 && !memcmp(id, "false", 5))) {
            c->saw_value = true;
            return len == 4;
        }

        /* Skip function-like unknown built-ins in #if like __has_builtin(...) */
        ce_skip_ws(c);
        if (c->in_pp_if && c->p < c->end && *c->p == '(') {
            const bool is_has_inc = (len == 13 && memcmp(id, "__has_include", 13) == 0);
            const bool is_has_inc_next = (len == 18 && memcmp(id, "__has_include_next", 18) == 0);
            if (is_has_inc || is_has_inc_next) {
                c->p++;
                ce_skip_ws(c);
                bool exists = false;
                if (c->p < c->end && (*c->p == '"' || *c->p == '<')) {
                    bool angled = *c->p++ == '<';
                    const char *begin = c->p;
                    while (c->p < c->end && *c->p != (angled ? '>' : '"')) c->p++;
                    char *inc = strndup(begin, (size_t)(c->p - begin));
                    char *path = is_has_inc_next
                        ? pp_resolve_include_next(c->pp, c->pp->include_dir, inc, angled)
                        : pp_resolve_include(c->pp, c->pp->include_dir, inc, angled);
                    exists = path != NULL || (!is_has_inc_next && pp_builtin_header(inc));
                    free(path);
                    free(inc);
                }
                while (c->p < c->end && *c->p != ')') c->p++;
                if (c->p < c->end) c->p++;
                return exists;
            }
            int d = 1;
            const char *arg = ++c->p;
            while (c->p < c->end && d > 0) {
                if (*c->p == '(') d++;
                else if (*c->p == ')') d--;
                c->p++;
            }
            return !d && c->pp && pp_test(c->pp, sv_make(id, (uint32_t)len), trimmed(arg, c->p - 1));
        }

        bool found = false;
        int64_t ev = ce_lookup_enum_ident(c, id, len, &found);
        if (found) {
            c->saw_value = true;
            return ev;
        }

        if (c->pp) {
            MacroDef *m = pp_find_macro(c->pp, id, len);
            if (m && !m->is_func_like && !m->expanding && m->body_len > 0) {
                m->expanding = true;
                ConstExprParser sub = *c;
                sub.p = m->body;
                sub.end = m->body + m->body_len;
                sub.all_resolved = true;
                sub.saw_value = false;
                int64_t v = ce_parse_ternary(&sub);
                ce_skip_ws(&sub);
                m->expanding = false;
                if (sub.all_resolved && sub.saw_value && sub.p == sub.end) {
                    c->saw_value = true;
                    return v;
                }
                c->all_resolved = false;
                return 0;
            }
        }
        c->all_resolved = false;
        return 0;
    }

    c->all_resolved = false;
    c->p++;
    return 0;
}

static int64_t ce_parse_unary_expr(ConstExprParser *c) {
    ce_skip_ws(c);
    if (c->p >= c->end) { c->all_resolved = false; return 0; }
    if (*c->p == '+') { c->p++; return ce_parse_unary(c); }
    if (*c->p == '-') { c->p++; return (int64_t)(0u - (uint64_t)ce_parse_unary(c)); }
    if (*c->p == '!' && !(c->end - c->p >= 2 && c->p[1] == '=')) { c->p++; return !ce_parse_unary(c); }
    if (*c->p == '~') { c->p++; return ~ce_parse_unary(c); }
    return ce_parse_primary(c);
}

static int64_t ce_parse_unary(ConstExprParser *c) {
    if (c->depth >= 96) {
        c->all_resolved = false;
        c->p = c->end;
        return 0;
    }
    c->depth++;
    int64_t v = ce_parse_unary_expr(c);
    c->depth--;
    return v;
}

static int64_t ce_parse_mul(ConstExprParser *c) {
    int64_t v = ce_parse_unary(c);
    for (;;) {
        ce_skip_ws(c);
        if (c->p >= c->end) break;
        if (*c->p == '*') { c->p++; v = (int64_t)((uint64_t)v * (uint64_t)ce_parse_unary(c)); }
        else if (*c->p == '/' || *c->p == '%') {
            char op = *c->p++;
            int64_t r = ce_parse_unary(c);
            if (!r) { c->all_resolved = false; v = 0; }
            else if (r == -1 && v == INT64_MIN) v = op == '/' ? INT64_MIN : 0;
            else v = op == '/' ? v / r : v % r;
        }
        else break;
    }
    return v;
}

static int64_t ce_parse_add(ConstExprParser *c) {
    int64_t v = ce_parse_mul(c);
    for (;;) {
        ce_skip_ws(c);
        if (c->p >= c->end) break;
        if (*c->p == '+' && !(c->end - c->p >= 2 && c->p[1] == '+')) { c->p++; v = (int64_t)((uint64_t)v + (uint64_t)ce_parse_mul(c)); }
        else if (*c->p == '-' && !(c->end - c->p >= 2 && c->p[1] == '-')) { c->p++; v = (int64_t)((uint64_t)v - (uint64_t)ce_parse_mul(c)); }
        else break;
    }
    return v;
}

static int64_t ce_parse_shift(ConstExprParser *c) {
    int64_t v = ce_parse_add(c);
    for (;;) {
        ce_skip_ws(c);
        if (c->end - c->p < 2) break;
        if (c->p[0] == '<' && c->p[1] == '<') {
            c->p += 2;
            int64_t sh = ce_parse_add(c);
            v = (sh >= 0 && sh < 64) ? (int64_t)((uint64_t)v << (unsigned)sh) : 0;
        } else if (c->p[0] == '>' && c->p[1] == '>') {
            c->p += 2;
            int64_t sh = ce_parse_add(c);
            v = (sh >= 0 && sh < 64) ? (v >> (unsigned)sh) : 0;
        } else break;
    }
    return v;
}

static int64_t ce_parse_rel(ConstExprParser *c) {
    int64_t v = ce_parse_shift(c);
    for (;;) {
        ce_skip_ws(c);
        if (c->p >= c->end) break;
        if (c->end - c->p >= 2 && c->p[0] == '<' && c->p[1] == '=') { c->p += 2; v = (v <= ce_parse_shift(c)); }
        else if (c->end - c->p >= 2 && c->p[0] == '>' && c->p[1] == '=') { c->p += 2; v = (v >= ce_parse_shift(c)); }
        else if (c->p[0] == '<' && !(c->end - c->p >= 2 && c->p[1] == '<')) { c->p++; v = (v < ce_parse_shift(c)); }
        else if (c->p[0] == '>' && !(c->end - c->p >= 2 && c->p[1] == '>')) { c->p++; v = (v > ce_parse_shift(c)); }
        else break;
    }
    return v;
}

static int64_t ce_parse_eq(ConstExprParser *c) {
    int64_t v = ce_parse_rel(c);
    for (;;) {
        ce_skip_ws(c);
        if (c->end - c->p < 2) break;
        if (c->p[0] == '=' && c->p[1] == '=') { c->p += 2; v = (v == ce_parse_rel(c)); }
        else if (c->p[0] == '!' && c->p[1] == '=') { c->p += 2; v = (v != ce_parse_rel(c)); }
        else break;
    }
    return v;
}

static int64_t ce_parse_bitand(ConstExprParser *c) {
    int64_t v = ce_parse_eq(c);
    for (;;) {
        ce_skip_ws(c);
        if (c->p < c->end && c->p[0] == '&' && !(c->end - c->p >= 2 && c->p[1] == '&')) {
            c->p++;
            v &= ce_parse_eq(c);
        } else break;
    }
    return v;
}

static int64_t ce_parse_bitxor(ConstExprParser *c) {
    int64_t v = ce_parse_bitand(c);
    for (;;) {
        ce_skip_ws(c);
        if (c->p < c->end && c->p[0] == '^') { c->p++; v ^= ce_parse_bitand(c); }
        else break;
    }
    return v;
}

static int64_t ce_parse_bitor(ConstExprParser *c) {
    int64_t v = ce_parse_bitxor(c);
    for (;;) {
        ce_skip_ws(c);
        if (c->p < c->end && c->p[0] == '|' && !(c->end - c->p >= 2 && c->p[1] == '|')) {
            c->p++;
            v |= ce_parse_bitxor(c);
        } else break;
    }
    return v;
}

static int64_t ce_parse_logand(ConstExprParser *c) {
    int64_t v = ce_parse_bitor(c);
    for (;;) {
        ce_skip_ws(c);
        if (c->end - c->p >= 2 && c->p[0] == '&' && c->p[1] == '&') {
            c->p += 2;
            int64_t r = ce_parse_bitor(c);
            v = (v && r) ? 1 : 0;
        } else break;
    }
    return v;
}

static int64_t ce_parse_logor(ConstExprParser *c) {
    int64_t v = ce_parse_logand(c);
    for (;;) {
        ce_skip_ws(c);
        if (c->end - c->p >= 2 && c->p[0] == '|' && c->p[1] == '|') {
            c->p += 2;
            int64_t r = ce_parse_logand(c);
            v = (v || r) ? 1 : 0;
        } else break;
    }
    return v;
}

static int64_t ce_parse_ternary(ConstExprParser *c) {
    int64_t cond = ce_parse_logor(c);
    ce_skip_ws(c);
    if (c->p < c->end && *c->p == '?') {
        c->p++;
        if (c->depth >= 96) { c->p = c->end; c->all_resolved = false; return 0; }
        c->depth++;
        int64_t tv = ce_parse_ternary(c);
        ce_skip_ws(c);
        if (c->p < c->end && *c->p == ':') c->p++;
        int64_t fv = ce_parse_ternary(c);
        c->depth--;
        return cond ? tv : fv;
    }
    return cond;
}

/* ---- Preprocessor include resolver & line processor ---- */

static char *join_path(const char *dir, const char *name) {
    if (name[0] == '/') return strdup(name);
    size_t n = strlen(dir) + strlen(name) + 2;
    char *path = malloc(n);
    snprintf(path, n, "%s/%s", dir, name);
    return path;
}

static char *find_header(Preproc *pp, const char *dir, const char *name) {
    if (!dir) return NULL;
    char *path = join_path(dir, name);
    struct ClangFileCache *cache = pp && pp->cfg ? pp->cfg->file_cache : NULL;
    if (cf_file_exists(cache, external_path(pp ? pp->cfg : NULL, path))) return path;
    free(path);
    return NULL;
}

static char *pp_resolve_include(Preproc *pp, const char *cur_dir, const char *inc, bool angled) {
    char *path;
    if (!angled && (path = find_header(pp, cur_dir, inc))) return path;
    if (!angled && pp->cur_path) {
        struct ClangFileCache *cache = pp->cfg ? pp->cfg->file_cache : NULL;
        char *real_owned = cache ? NULL : realpath(pp->cur_path, NULL);
        const char *real = cache ? cf_realpath(cache, pp->cur_path) : real_owned;
        if (real) {
            char *real_dir = path_dirname_malloc(real);
            if (!cur_dir || strcmp(real_dir, cur_dir) != 0)
                path = find_header(pp, real_dir, inc);
            free(real_dir);
        }
        free(real_owned);
        if (path) return path;
    }
    const char *slash = strchr(inc, '/');
    if (slash && cur_dir) {
        const char *suffix = strstr(cur_dir, ".framework/Headers");
        size_t prefix = (size_t)(slash - inc);
        if (suffix && (size_t)(suffix - cur_dir) >= prefix &&
            (suffix - cur_dir == (ptrdiff_t)prefix || suffix[-(ptrdiff_t)prefix - 1] == '/') &&
            !memcmp(suffix - prefix, inc, prefix)) {
            char *dir = strndup(cur_dir, (size_t)(suffix - cur_dir) + strlen(".framework/Headers"));
            path = find_header(pp, dir, slash + 1);
            free(dir);
            if (path) return path;
        }
    }
    if (slash && pp->module_name && (size_t)(slash - inc) == strlen(pp->module_name) &&
        !memcmp(pp->module_name, inc, (size_t)(slash - inc)) &&
        (path = find_header(pp, pp->module_dir, slash + 1))) return path;
    if ((path = find_header(pp, pp->module_dir, inc))) return path;
    const ClangImportConfig *cfg = pp->cfg;
    for (uint32_t i = 0; !cfg->find && cfg->include_dirs && i < cfg->include_dir_count; i++)
        if ((path = find_header(pp, cfg->include_dirs[i], inc))) return path;
    if (slash) {
        size_t n = strlen(inc) + sizeof(".framework/Headers/");
        char *rel = malloc(n);
        snprintf(rel, n, "%.*s.framework/Headers/%s", (int)(slash - inc), inc, slash + 1);
        /* A framework may carry subframeworks next to its own Headers. */
        const char *fw = cur_dir ? strstr(cur_dir, ".framework/") : NULL;
        if (fw) {
            size_t prefix = (size_t)(fw - cur_dir) + strlen(".framework");
            char *subdir = malloc(prefix + sizeof("/Frameworks"));
            memcpy(subdir, cur_dir, prefix);
            memcpy(subdir + prefix, "/Frameworks", sizeof("/Frameworks"));
            path = find_header(pp, subdir, rel);
            free(subdir);
            if (path) { free(rel); return path; }
        }
        for (uint32_t i = 0; !cfg->find && cfg->framework_dirs && i < cfg->framework_dir_count; i++) {
            path = find_header(pp, cfg->framework_dirs[i], rel);
            if (path) { free(rel); return path; }
        }
        free(rel);
    }
    if (cfg->find && (path = cfg->find(cfg->find_ctx, inc, angled))) return path;
    return angled ? find_header(pp, cur_dir, inc) : NULL;
}

static char *pp_resolve_include_next(Preproc *pp, const char *cur_dir, const char *inc, bool angled) {
    const ClangImportConfig *cfg = pp->cfg;
    if (cfg->find_next) return cfg->find_next(cfg->find_ctx, inc, cur_dir, angled);
    if (cfg->find || !cur_dir) return NULL;
    char *cur_canon = realpath(cur_dir, NULL);
    char *path = NULL;
    uint32_t start = UINT32_MAX;
    for (uint32_t i = 0; cfg->include_dirs && i < cfg->include_dir_count; i++) {
        char *d_canon = realpath(cfg->include_dirs[i], NULL);
        bool match = !strcmp(cfg->include_dirs[i], cur_dir) || (cur_canon && d_canon && !strcmp(cur_canon, d_canon));
        free(d_canon);
        if (match) {
            start = i + 1;
            break;
        }
    }
    if (start != UINT32_MAX) {
        for (uint32_t i = start; i < cfg->include_dir_count; i++)
            if ((path = find_header(pp, cfg->include_dirs[i], inc))) { free(cur_canon); return path; }
    }
    const char *slash = strchr(inc, '/');
    if (slash && cfg->framework_dirs) {
        size_t n = strlen(inc) + sizeof(".framework/Headers/");
        char *rel = malloc(n);
        snprintf(rel, n, "%.*s.framework/Headers/%s", (int)(slash - inc), inc, slash + 1);
        for (uint32_t i = 0; i < cfg->framework_dir_count; i++) {
            path = find_header(pp, cfg->framework_dirs[i], rel);
            if (path) {
                char *p_canon = realpath(path, NULL);
                char *p_dir = p_canon ? p_canon : strdup(path);
                char *sl = p_dir ? strrchr(p_dir, '/') : NULL;
                if (sl) *sl = '\0';
                bool same = p_dir && (!strcmp(p_dir, cur_dir) || (cur_canon && !strcmp(p_dir, cur_canon)));
                free(p_dir);
                if (!same) { free(rel); free(cur_canon); return path; }
                free(path);
                path = NULL;
            }
        }
        free(rel);
    }
    free(cur_canon);
    return NULL;
}

static size_t pp_quoted(const char *src, size_t i, size_t len) {
    char quote = src[i++];
    while (i < len) {
        char ch = src[i++];
        if (ch == quote) break;
        if (ch == '\\' && i < len) ++i;
    }
    return i;
}

static void pp_stringify(StrBuf *out, const char *src, size_t len) {
    sb_append_char(out, '"');
    for (size_t i = 0; i < len;) {
        if (isspace((unsigned char)src[i])) {
            sb_append_char(out, ' ');
            do ++i; while (i < len && isspace((unsigned char)src[i]));
            continue;
        }
        size_t end = src[i] == '"' || src[i] == '\'' ? pp_quoted(src, i, len) : i + 1;
        while (i < end) {
            if (src[i] == '"' || src[i] == '\\') sb_append_char(out, '\\');
            sb_append_char(out, src[i++]);
        }
    }
    sb_append_char(out, '"');
}

static void pp_expand_line(Preproc *, const char *, size_t, StrBuf *, bool);

/* Preserve raw arguments for # and ##. Expand ordinary arguments before
 * substitution so a macro can wrap another one that pastes tokens. */
static void pp_substitute(Preproc *pp, const MacroDef *m, const char **args,
                          const size_t *lengths, StrBuf *out, bool in_if) {
    const char *body = m->body;
    size_t len = m->body_len;
    bool paste = false, quote = false;
    for (size_t i = 0; i < len;) {
        if (body[i] == '#') {
            paste = ++i < len && body[i] == '#';
            quote = !paste;
            if (paste) {
                ++i;
                while (out->len && isspace((unsigned char)out->data[out->len - 1])) --out->len;
                if (out->data) out->data[out->len] = 0;
            }
            while (i < len && isspace((unsigned char)body[i])) ++i;
            continue;
        }
        size_t start = i;
        if (body[i] == '"' || body[i] == '\'') {
            i = pp_quoted(body, i, len);
            sb_append_bytes(out, body + start, i - start);
        } else if (is_ident_start((unsigned char)body[i])) {
            while (i < len && is_ident_char((unsigned char)body[i])) ++i;
            uint32_t p = 0;
            while (p < m->param_count && (strlen(m->params[p]) != i - start ||
                memcmp(m->params[p], body + start, i - start))) ++p;
            size_t next = i;
            while (next < len && isspace((unsigned char)body[next])) ++next;
            if (p == m->param_count) {
                sb_append_bytes(out, body + start, i - start);
            } else if (quote) {
                pp_stringify(out, args[p], lengths[p]);
            } else if (paste && !args[p] && m->is_variadic && p + 1 == m->param_count &&
                       out->len && out->data[out->len - 1] == ',') {
                out->data[--out->len] = 0;
            } else if (lengths[p]) {
                if (paste || (len - next >= 2 && !memcmp(body + next, "##", 2)))
                    sb_append_bytes(out, args[p], lengths[p]);
                else
                    pp_expand_line(pp, args[p], lengths[p], out, in_if);
            }
        } else {
            sb_append_char(out, body[i++]);
        }
        paste = quote = false;
    }
}

/* A macro may leave the name of another one, whose arguments follow behind the call: `PICK(a, b)(c)`. Takes that name
 * off the end of what was written since `from`. */
static MacroDef *pp_take_called(Preproc *pp, StrBuf *dst, size_t from, const char *rest, size_t len) {
    size_t i = 0, end = dst->len;
    while (i < len && isspace((unsigned char)rest[i])) i++;
    if (!pp->plain || i == len || rest[i] != '(') return NULL;
    while (end > from && isspace((unsigned char)dst->data[end - 1])) end--;
    size_t start = end;
    while (start > from && is_ident_char((unsigned char)dst->data[start - 1])) start--;
    MacroDef *m = end > start ? pp_find_macro(pp, dst->data + start, end - start) : NULL;
    if (!m || !m->is_func_like || m->expanding) return NULL;
    dst->len = start;
    dst->data[start] = '\0';
    return m;
}

static void pp_expand_line(Preproc *pp, const char *src, size_t len, StrBuf *dst, bool in_pp_if) {
    if (pp->expand_depth > (pp->plain ? 200u : 16u)) {
        pp_trouble(pp, "macros too deep in", src, len < 40 ? len : 40);
        sb_append_bytes(dst, src, len);
        return;
    }
    pp->expand_depth++;
    size_t i = 0;
    while (i < len) {
        char c = src[i];
        /* Preserve strings and char literals verbatim */
        if (c == '"' || c == '\'') {
            char q = c;
            size_t run = i++;
            while (i < len && src[i] != q) {
                if (src[i] == '\\' && i + 1 < len) i++;
                i++;
            }
            if (i < len) i++;
            sb_append_bytes(dst, src + run, i - run);
            continue;
        }
        if (is_ident_start((unsigned char)c)) {
            size_t start = i;
            while (i < len && is_ident_char((unsigned char)src[i])) i++;
            size_t id_len = i - start;

            /* Inside #if, do not expand the operand of `defined` */
            if (in_pp_if && id_len == 7 && memcmp(src + start, "defined", 7) == 0) {
                sb_append_bytes(dst, src + start, id_len);
                while (i < len && (src[i] == ' ' || src[i] == '\t')) sb_append_char(dst, src[i++]);
                if (i < len && src[i] == '(') {
                    sb_append_char(dst, src[i++]);
                    while (i < len && src[i] != ')') sb_append_char(dst, src[i++]);
                    if (i < len) sb_append_char(dst, src[i++]);
                } else {
                    while (i < len && is_ident_char((unsigned char)src[i])) sb_append_char(dst, src[i++]);
                }
                continue;
            }

            if (!pp->plain && is_preserved_decl_macro(src + start, id_len)) {
                sb_append_bytes(dst, src + start, id_len);
                continue;
            }

            if (id_len == 11 && memcmp(src + start, "__COUNTER__", 11) == 0) {
                char buf[16];
                int n = snprintf(buf, sizeof buf, "%u", pp->counter++);
                sb_append_bytes(dst, buf, (size_t)n);
                continue;
            }
            if ((id_len == 8 && memcmp(src + start, "__FILE__", 8) == 0) ||
                (id_len == 13 && memcmp(src + start, "__FILE_NAME__", 13) == 0)) {
                const char *path = pp->cur_path ? pp->cur_path : "";
                if (id_len == 13) {
                    const char *slash = strrchr(path, '/');
                    if (slash) path = slash + 1;
                }
                sb_append_char(dst, '"');
                for (const char *q = path; *q; q++) {
                    if (*q == '\\' || *q == '"') sb_append_char(dst, '\\');
                    sb_append_char(dst, *q);
                }
                sb_append_char(dst, '"');
                continue;
            }
            if (id_len == 8 && memcmp(src + start, "__LINE__", 8) == 0) {
                sb_append_char(dst, '0');
                continue;
            }

            MacroDef *m = pp_find_macro(pp, src + start, id_len);
            if (!m || m->expanding || (m->predefined && !strcmp(m->name, m->body))) {
                sb_append_bytes(dst, src + start, id_len);
                continue;
            }

            size_t from = dst->len;
            if (!m->is_func_like) {
                m->expanding = true;
                pp_expand_line(pp, m->body, m->body_len, dst, in_pp_if);
                m->expanding = false;
                m = pp_take_called(pp, dst, from, src + i, len - i);
                if (!m) continue;
            }

        call:;
            /* Function-like macro: requires '(' */
            size_t j = i;
            while (j < len && isspace((unsigned char)src[j])) j++;
            if (j >= len || src[j] != '(') {
                sb_append_bytes(dst, src + start, id_len);
                continue;
            }
            j++; /* skip '(' */
            /* Collect arguments */
            const char *arg_ptr[64] = {0};
            size_t arg_len[64] = {0};
            uint32_t max_args = m->param_count;
            uint32_t nargs = 0;
            int depth = 1;
            size_t astart = j;
            while (j < len && depth > 0) {
                char ch = src[j];
                if (ch == '"' || ch == '\'') {
                    char q = ch;
                    j++;
                    while (j < len && src[j] != q) {
                        if (src[j] == '\\' && j + 1 < len) j++;
                        j++;
                    }
                    if (j < len) j++;
                    continue;
                }
                if (ch == '(') depth++;
                else if (ch == ')') {
                    depth--;
                    if (depth == 0) {
                        if (nargs < max_args && !(nargs == 0 && j == astart && m->param_count == 0)) {
                            const char *ap = src + astart;
                            size_t al = j - astart;
                            while (al && isspace((unsigned char)*ap)) { ap++; al--; }
                            while (al && isspace((unsigned char)ap[al - 1])) al--;
                            arg_ptr[nargs] = ap;
                            arg_len[nargs] = al;
                            nargs++;
                        }
                        j++;
                        break;
                    }
                } else if (ch == ',' && depth == 1 && (!m->is_variadic || nargs + 1 < m->param_count)) {
                    if (nargs < max_args) {
                        const char *ap = src + astart;
                        size_t al = j - astart;
                        while (al && isspace((unsigned char)*ap)) { ap++; al--; }
                        while (al && isspace((unsigned char)ap[al - 1])) al--;
                        arg_ptr[nargs] = ap;
                        arg_len[nargs] = al;
                        nargs++;
                    }
                    astart = j + 1;
                }
                j++;
            }
            i = j;

            /* Substitute parameters into body */
            char sub_stack[512];
            StrBuf sub;
            sb_init_stack(&sub, sub_stack, sizeof(sub_stack));
            pp_substitute(pp, m, arg_ptr, arg_len, &sub, in_pp_if);
            m->expanding = true;
            /* SWIFT_ENUM marks a C enum for import with cases, even when the
             * macro only spells a forward typedef and a tag definition. */
            size_t skip = 0;
            if (pp->plain && !in_pp_if && !strcmp(m->name, "SWIFT_ENUM") &&
                sub.len > 4 && !memcmp(sub.data, "enum", 4) && isspace((unsigned char)sub.data[4]) &&
                !strstr(sub.data, "enum_extensibility")) {
                sb_append_cstr(dst, "enum __attribute__((enum_extensibility(open)))");
                skip = 4;
            }
            pp_expand_line(pp, sub.data + skip, sub.len - skip, dst, in_pp_if);
            m->expanding = false;
            sb_free(&sub);
            m = pp_take_called(pp, dst, from, src + i, len - i);
            if (m) goto call;
            continue;
        }
        size_t run = i++;
        while (i < len && src[i] != '"' && src[i] != '\'' && !is_ident_start((unsigned char)src[i])) i++;
        sb_append_bytes(dst, src + run, i - run);
    }
    pp->expand_depth--;
}

static bool pp_eval_if_expr(Preproc *pp, const char *expr, size_t len) {
    StrBuf exp;
    sb_init(&exp, len + 64);
    pp_expand_line(pp, expr, len, &exp, true);
    ConstExprParser cep;
    memset(&cep, 0, sizeof(cep));
    cep.p = exp.data;
    cep.end = exp.data + exp.len;
    cep.pp = pp;
    cep.in_pp_if = true;
    int64_t val = ce_parse_ternary(&cep);
    sb_free(&exp);
    return val != 0;
}

typedef struct PpIfFrame {
    bool parent_active;
    bool active;
    bool branch_taken;
} PpIfFrame;

/* Strip comments and splice backslash-newlines into a clean logical buffer */
static char *pp_strip_comments_and_continuations(const char *src, size_t len, size_t *out_len) {
    StrBuf out;
    sb_init(&out, len + 16);
    size_t i = 0;
    while (i < len) {
        size_t run = i;
        while (i < len) {
            char c = src[i];
            if (c == '\\' || c == '"' || c == '\'' || c == '/') break;
            i++;
        }
        if (i > run) sb_append_bytes(&out, src + run, i - run);
        if (i >= len) break;
        char c = src[i];
        if (c == '\\' && i + 1 < len && src[i + 1] == '\n') { i += 2; continue; }
        if (c == '\\' && i + 2 < len && src[i + 1] == '\r' && src[i + 2] == '\n') { i += 3; continue; }
        if (c == '"' || c == '\'') {
            char q = c;
            sb_append_char(&out, src[i++]);
            while (i < len && src[i] != q) {
                if (src[i] == '\\' && i + 1 < len && src[i + 1] == '\n') { i += 2; continue; }
                if (src[i] == '\\' && i + 1 < len) {
                    sb_append_char(&out, src[i++]);
                }
                if (i < len) sb_append_char(&out, src[i++]);
            }
            if (i < len) sb_append_char(&out, src[i++]);
            continue;
        }
        if (c == '/' && i + 1 < len && src[i + 1] == '/') {
            i += 2;
            while (i < len && src[i] != '\n') i++;
            continue;
        }
        if (c == '/' && i + 1 < len && src[i + 1] == '*') {
            i += 2;
            while (i + 1 < len && !(src[i] == '*' && src[i + 1] == '/')) {
                if (src[i] == '\\' && i + 1 < len && src[i + 1] == '\n') { i += 2; continue; }
                if (src[i] == '\\' && i + 2 < len && src[i + 1] == '\r' && src[i + 2] == '\n') { i += 3; continue; }
                if (src[i] == '\n') sb_append_char(&out, '\n');
                i++;
            }
            i = (i + 1 < len) ? i + 2 : len;
            sb_append_char(&out, ' ');
            continue;
        }
        sb_append_char(&out, c);
        i++;
    }
    *out_len = out.len;
    return out.data;
}

/* `# 1 "file"`: what follows comes from there. */
static void pp_mark_file(Preproc *pp, const char *file) {
    if (!pp->plain) return;
    pp->file = file;
    sb_append_cstr(&pp->out, "\n# 1 \"");
    sb_append_cstr(&pp->out, file ? file : "-");
    sb_append_cstr(&pp->out, "\"\n");
}

static bool pp_is_kept_pragma(const char *p, size_t len) {
    StrView s = sv_make(p, (uint32_t)len);
    return sv_starts_with_cstr(s, "clang assume_nonnull ") || sv_starts_with_cstr(s, "clang arc_cf_code_audited ") ||
           sv_starts_with_cstr(s, "pack") || sv_starts_with_cstr(s, "STDC F") || sv_starts_with_cstr(s, "clang fp ") ||
           sv_starts_with_cstr(s, "float_control") || sv_starts_with_cstr(s, "fp_contract");
}

/* `_Pragma("...")` becomes a line of its own, as the rest of the text knows it. */
static void pp_put_plain(Preproc *pp, const char *p, size_t len) {
    static const char word[] = "_Pragma";
    for (size_t i = 0; i < len;) {
        const size_t start = i;
        if (p[i] == '"' || p[i] == '\'') i = pp_quoted(p, i, len);
        else if (is_ident_start((unsigned char)p[i])) while (i < len && is_ident_char((unsigned char)p[i])) i++;
        else i++;
        if (i - start != sizeof word - 1 || memcmp(p + start, word, i - start) != 0) {
            sb_append_bytes(&pp->out, p + start, i - start);
            continue;
        }
        while (i < len && p[i] != '"' && p[i] != ')') i++;
        const size_t from = i + 1;
        if (i < len && p[i] == '"') i = pp_quoted(p, i, len);
        if (i > from + 1 && pp_is_kept_pragma(p + from, i - 1 - from)) {
            sb_append_cstr(&pp->out, "\n#pragma ");
            sb_append_bytes(&pp->out, p + from, i - 1 - from);
            sb_append_char(&pp->out, '\n');
        }
        while (i < len && p[i] != ')') i++;
        if (i < len) i++;
    }
}

static int pp_open_parens(const char *p, size_t len) {
    int depth = 0;
    for (size_t i = 0; i < len;) {
        if (p[i] == '"' || p[i] == '\'') { i = pp_quoted(p, i, len); continue; }
        depth += (p[i] == '(') - (p[i] == ')');
        i++;
    }
    return depth;
}

static bool pp_ends_with_func_macro(Preproc *pp, const char *p, const char *end) {
    for (uint32_t depth = 0; depth < 16; depth++) {
        while (end > p && isspace((unsigned char)end[-1])) end--;
        const char *start = end;
        while (start > p && is_ident_char((unsigned char)start[-1])) start--;
        if (start == end || !is_ident_start((unsigned char)*start)) return false;
        size_t id_len = (size_t)(end - start);
        if (!pp->plain && is_preserved_decl_macro(start, id_len)) return false;
        MacroDef *m = pp_find_macro(pp, start, id_len);
        if (!m || m->expanding) return false;
        if (m->is_func_like) return true;
        p = m->body;
        end = m->body + m->body_len;
    }
    return false;
}

static bool pp_next_starts_with_lparen(const char *text, size_t end, size_t pos,
                                       const char **out_line_end, size_t *out_pos) {
    size_t scan = pos;
    while (scan < end) {
        const char *next = text + scan, *nl = memchr(next, '\n', end - scan);
        const char *stop = nl ? nl : text + end, *first = next;
        trim_ws(&first, stop);
        if (first == stop) {
            scan = (size_t)(stop - text) + (nl ? 1 : 0);
            continue;
        }
        if (*first != '(') return false;
        *out_line_end = stop;
        *out_pos = (size_t)(stop - text) + (nl ? 1 : 0);
        return true;
    }
    return false;
}

/* The arguments of a macro may stand on several lines, and whitespace including newlines may separate a
 * function-like macro name from '('. Takes in the lines up to the closing parenthesis; `*pos` is the
 * start of the line behind them. */
static void pp_expand_plain(Preproc *pp, const char *text, size_t end, const char *p, const char *line_end, size_t *pos) {
    int depth = pp_open_parens(p, (size_t)(line_end - p));
    for (;;) {
        while (depth > 0 && *pos < end) {
            const char *next = text + *pos, *nl = memchr(next, '\n', end - *pos);
            const char *stop = nl ? nl : text + end, *first = next;
            trim_ws(&first, stop);
            if (first < stop && *first == '#') break;
            depth += pp_open_parens(next, (size_t)(stop - next));
            line_end = stop;
            *pos = (size_t)(stop - text) + (nl ? 1 : 0);
        }
        const char *next_end = NULL;
        size_t next_pos = *pos;
        if (depth == 0 && pp_ends_with_func_macro(pp, p, line_end) &&
            pp_next_starts_with_lparen(text, end, *pos, &next_end, &next_pos)) {
            depth += pp_open_parens(text + *pos, (size_t)(next_end - (text + *pos)));
            line_end = next_end;
            *pos = next_pos;
            continue;
        }
        break;
    }
    StrBuf joined, line;
    sb_init(&joined, (size_t)(line_end - p) + 1);
    sb_append_bytes(&joined, p, (size_t)(line_end - p));
    for (size_t i = 0; i < joined.len; i++) if (joined.data[i] == '\n') joined.data[i] = ' ';
    sb_init(&line, joined.len + 64);
    pp_expand_line(pp, joined.data, joined.len, &line, false);
    pp_put_plain(pp, line.data, line.len);
    sb_free(&joined);
    sb_free(&line);
}

static void pp_process_buffer(Preproc *pp, const char *path, const char *src, size_t len, bool is_user);

static void pp_process_buffer_ex(Preproc *pp, const char *path, const char *src, size_t len, bool is_user, bool already_clean);

/* Share the canonical file identity between direct module headers and
 * transitive includes, even if each spells a different virtual path. */
static const char *pp_header_key(Preproc *pp, const char **name, const char **file, char **owned) {
    struct ClangFileCache *cache = pp->cfg ? pp->cfg->file_cache : NULL;
    *file = header_backing(pp->cfg, name);
    *owned = cache ? NULL : realpath(*file, NULL);
    const char *canon = cache ? cf_realpath(cache, *file) : *owned;
    if (canon && *name == *file && (strstr(*file, "/../") || strstr(*file, "/./"))) *name = canon;
    return canon ? canon : *file;
}

static bool pp_include_resolved(Preproc *pp, const char *dir, const char *inc, bool angled, bool is_import, bool is_next) {
    char *resolved = is_next
        ? pp_resolve_include_next(pp, dir, inc, angled)
        : pp_resolve_include(pp, dir, inc, angled);
    if (!resolved) return false;
    struct ClangFileCache *cache = pp->cfg ? pp->cfg->file_cache : NULL;
    const char *use_path = resolved, *file;
    char *canon_owned;
    const char *key = pp_header_key(pp, &use_path, &file, &canon_owned);
    bool skip = pp_set_contains(pp, key);
    const char *base = strrchr(key, '/');
    bool multi_include = !is_import && base && !strcmp(base + 1, "stddef.h");
    if (!skip) {
        if ((is_import || pp->module_dir) && !multi_include) pp_set_add(pp, key);
        bool local = false;
        if (pp->module_dir) {
            size_t mlen = strlen(pp->module_dir);
            while (mlen > 1 && pp->module_dir[mlen - 1] == '/') mlen--;
            local = !strncmp(use_path, pp->module_dir, mlen) &&
                    (use_path[mlen] == '/' || use_path[mlen] == '\0');
        }
        size_t flen = 0;
        if (cache) {
            const char *fclean = cf_read_clean(cache, key, file, &flen);
            if (fclean) pp_process_buffer_ex(pp, use_path, fclean, flen, !angled || local, true);
        } else {
            char *fsrc = read_entire_file(file, &flen);
            if (fsrc) {
                pp_process_buffer_ex(pp, use_path, fsrc, flen, !angled || local, false);
                free(fsrc);
            }
        }
    }
    free(canon_owned);
    free(resolved);
    return true;
}

static void pp_handle_at_import(Preproc *pp, const char *dir, const char **plp, const char *le) {
    const char *lp = *plp + 7;
    trim_ws(&lp, le);
    const char *mod = lp;
    while (lp < le && is_ident_char((unsigned char)*lp)) lp++;
    size_t mod_len = (size_t)(lp - mod);
    const char *last = mod;
    size_t last_len = mod_len;
    bool has_sub = false;
    while (lp < le && *lp == '.') {
        has_sub = true;
        lp++;
        const char *part = lp;
        while (lp < le && is_ident_char((unsigned char)*lp)) lp++;
        if (lp > part) { last = part; last_len = (size_t)(lp - part); }
    }
    trim_ws(&lp, le);
    if (lp < le && *lp == ';') lp++;
    trim_ws(&lp, le);
    *plp = lp;
    if (!mod_len) return;
    bool loaded = false;
    if (has_sub && last_len) {
        size_t n = mod_len + 1 + last_len + 3;
        char *sub = malloc(n);
        if (sub) {
            snprintf(sub, n, "%.*s/%.*s.h", (int)mod_len, mod, (int)last_len, last);
            loaded = pp_include_resolved(pp, dir, sub, true, true, false);
            free(sub);
        }
    }
    if (!loaded) {
        size_t n = mod_len + 1 + mod_len + 3;
        char *hdr = malloc(n);
        if (hdr) {
            snprintf(hdr, n, "%.*s/%.*s.h", (int)mod_len, mod, (int)mod_len, mod);
            (void)pp_include_resolved(pp, dir, hdr, true, true, false);
            free(hdr);
        }
    }
}

static void pp_process_buffer_ex(Preproc *pp, const char *path, const char *src, size_t len, bool is_user, bool already_clean) {
    if (pp->include_depth > pp->max_include_depth) {
        pp_trouble(pp, "includes too deep", "", 0);
        return;
    }
    const char *outer_file = pp->file;
    const char *cur_file = path ? arena_printf(pp->arena, "%s", path) : NULL;
    if (pp->plain && cur_file) {
        if (pp->include_count == pp->include_cap) {
            uint32_t ncap = pp->include_cap ? pp->include_cap * 2 : 32;
            ClangInclude *more = (ClangInclude *)realloc(pp->includes, ncap * sizeof(*more));
            if (more) { pp->includes = more; pp->include_cap = ncap; }
        }
        if (pp->include_count < pp->include_cap)
            pp->includes[pp->include_count++] = (ClangInclude){cur_file, pp->include_depth ? outer_file : NULL};
    }
    pp_mark_file(pp, cur_file);
    pp->headers_parsed++;
    pp->bytes_lexed += (uint32_t)len;
    pp->include_depth++;

    char *dir = path ? path_dirname_malloc(path) : strdup(".");
    const char *saved_dir = pp->include_dir;
    const char *saved_path = pp->cur_path;
    pp->include_dir = dir;
    pp->cur_path = path;
    size_t clen = len;
    char *owned_clean = already_clean ? NULL : pp_strip_comments_and_continuations(src, len, &clen);
    const char *clean = already_clean ? src : owned_clean;

    PpIfFrame stack[128];
    int sp = 0;

    size_t pos = 0;
    while (pos < clen) {
        size_t lstart = pos;
        while (pos < clen && clean[pos] != '\n') pos++;
        size_t lend = pos;
        if (pos < clen && clean[pos] == '\n') pos++;

        const char *lp = clean + lstart;
        const char *le = clean + lend;
        trim_ws(&lp, le);
        bool active = (sp == 0) ? true : stack[sp - 1].active;

        if (lp < le && *lp == '#') {
            pp->directives_processed++;
            lp++;
            trim_ws(&lp, le);
            const char *dstart = lp;
            while (lp < le && is_ident_char((unsigned char)*lp)) lp++;
            size_t dlen = (size_t)(lp - dstart);
            trim_ws(&lp, le);

            if (dlen == 2 && memcmp(dstart, "if", 2) == 0) {
                if (sp < 128) {
                    bool cond = active ? pp_eval_if_expr(pp, lp, (size_t)(le - lp)) : false;
                    stack[sp].parent_active = active;
                    stack[sp].active = active && cond;
                    stack[sp].branch_taken = cond;
                    sp++;
                }
            } else if (dlen == 5 && memcmp(dstart, "ifdef", 5) == 0) {
                if (sp < 128) {
                    const char *id = lp;
                    while (lp < le && is_ident_char((unsigned char)*lp)) lp++;
                    bool cond = active ? (pp_find_macro(pp, id, (size_t)(lp - id)) != NULL) : false;
                    stack[sp].parent_active = active;
                    stack[sp].active = active && cond;
                    stack[sp].branch_taken = cond;
                    sp++;
                }
            } else if (dlen == 6 && memcmp(dstart, "ifndef", 6) == 0) {
                if (sp < 128) {
                    const char *id = lp;
                    while (lp < le && is_ident_char((unsigned char)*lp)) lp++;
                    bool cond = active ? (pp_find_macro(pp, id, (size_t)(lp - id)) == NULL) : false;
                    stack[sp].parent_active = active;
                    stack[sp].active = active && cond;
                    stack[sp].branch_taken = cond;
                    sp++;
                }
            } else if (dlen == 4 && memcmp(dstart, "elif", 4) == 0) {
                if (sp > 0) {
                    PpIfFrame *f = &stack[sp - 1];
                    if (f->parent_active && !f->branch_taken) {
                        bool cond = pp_eval_if_expr(pp, lp, (size_t)(le - lp));
                        f->active = cond;
                        if (cond) f->branch_taken = true;
                    } else {
                        f->active = false;
                    }
                }
            } else if (dlen == 4 && memcmp(dstart, "else", 4) == 0) {
                if (sp > 0) {
                    PpIfFrame *f = &stack[sp - 1];
                    f->active = f->parent_active && !f->branch_taken;
                    f->branch_taken = true;
                }
            } else if (dlen == 5 && memcmp(dstart, "endif", 5) == 0) {
                if (sp > 0) sp--;
            } else if (!active) {
                continue;
            } else if (dlen == 6 && memcmp(dstart, "pragma", 6) == 0) {
                if (le - lp >= 4 && memcmp(lp, "once", 4) == 0 && path) {
                    char *resolved = realpath(path, NULL);
                    pp_set_add(pp, resolved ? resolved : path);
                    free(resolved);
                } else if (le - lp >= 4 && !memcmp(lp, "pack", 4)) {
                    const char *args = lp + 4;
                    trim_ws(&args, le);
                    if (pp->plain) {
                        sb_append_cstr(&pp->out, "#pragma pack");
                        pp_expand_line(pp, args, (size_t)(le - args), &pp->out, false);
                        sb_append_char(&pp->out, '\n');
                    } else if (args < le && *args == '(') {
                        sb_append_cstr(&pp->out, "__import_pack");
                        pp_expand_line(pp, args, (size_t)(le - args), &pp->out, false);
                        sb_append_char(&pp->out, '\n');
                    }
                } else if (pp->plain) {
                    if (le - lp >= 17 && !memcmp(lp, "redefine_extname", 16) && isspace((unsigned char)lp[16])) {
                        const char *args = lp + 16;
                        trim_ws(&args, le);
                        sb_append_cstr(&pp->out, "#pragma redefine_extname ");
                        pp_expand_line(pp, args, (size_t)(le - args), &pp->out, false);
                        sb_append_char(&pp->out, '\n');
                    } else if (pp_is_kept_pragma(lp, (size_t)(le - lp))) {
                        sb_append_cstr(&pp->out, "#pragma ");
                        sb_append_bytes(&pp->out, lp, (size_t)(le - lp));
                        sb_append_char(&pp->out, '\n');
                    }
                } else if (le - lp >= 22 && !memcmp(lp, "clang assume_nonnull ", 21)) {
                    sb_append_cstr(&pp->out, le - lp >= 26 && !memcmp(lp + 21, "begin", 5)
                                             ? "NS_ASSUME_NONNULL_BEGIN\n" : "NS_ASSUME_NONNULL_END\n");
                }
            } else if (dlen == 5 && memcmp(dstart, "undef", 5) == 0) {
                const char *id = lp;
                while (lp < le && is_ident_char((unsigned char)*lp)) lp++;
                pp_remove_macro(pp, id, (size_t)(lp - id));
            } else if (dlen == 6 && memcmp(dstart, "define", 6) == 0) {
                const char *id = lp;
                while (lp < le && is_ident_char((unsigned char)*lp)) lp++;
                size_t id_len = (size_t)(lp - id);
                if (id_len == 0) continue;
                bool is_func = false;
                bool is_var = false;
                char **params = NULL;
                uint32_t pcount = 0;
                if (lp < le && *lp == '(') {
                    is_func = true;
                    lp++;
                    char *plist[64];
                    while (lp < le && *lp != ')') {
                        trim_ws(&lp, le);
                        if (le - lp >= 3 && memcmp(lp, "...", 3) == 0) {
                            is_var = true;
                            if (pcount < 64) plist[pcount++] = strdup("__VA_ARGS__");
                            lp += 3;
                            trim_ws(&lp, le);
                            if (lp < le && *lp == ')') break;
                            continue;
                        }
                        const char *ps = lp;
                        while (lp < le && is_ident_char((unsigned char)*lp)) lp++;
                        size_t pl = (size_t)(lp - ps);
                        if (pl > 0 && pcount < 64) {
                            char *pc = (char *)malloc(pl + 1);
                            memcpy(pc, ps, pl);
                            pc[pl] = '\0';
                            plist[pcount++] = pc;
                        }
                        trim_ws(&lp, le);
                        if (le - lp >= 3 && memcmp(lp, "...", 3) == 0) {
                            is_var = true;
                            lp += 3;
                            trim_ws(&lp, le);
                        }
                        if (lp < le && *lp == ',') lp++;
                        else if (lp == ps && lp < le && *lp != ')') lp++;
                    }
                    if (lp < le && *lp == ')') lp++;
                    if (pcount > 0) {
                        params = (char **)malloc(pcount * sizeof(char *));
                        memcpy(params, plist, pcount * sizeof(char *));
                    }
                }
                trim_ws(&lp, le);
                const char *be = le;
                while (be > lp && isspace((unsigned char)be[-1])) be--;
                pp_define_macro(pp, id, id_len, lp, (size_t)(be - lp),
                                params, pcount, is_func, is_var, is_user, false);
            } else if ((dlen == 7 && memcmp(dstart, "include", 7) == 0) ||
                       (dlen == 12 && memcmp(dstart, "include_next", 12) == 0) ||
                       (dlen == 6 && memcmp(dstart, "import", 6) == 0)) {
                bool is_import = (dlen == 6);
                bool is_next = (dlen == 12);
                StrBuf expansion = {0};
                if (lp < le && *lp != '"' && *lp != '<') {
                    sb_init(&expansion, 64);
                    pp_expand_line(pp, lp, (size_t)(le - lp), &expansion, false);
                    lp = expansion.data;
                    le = lp + expansion.len;
                    trim_ws(&lp, le);
                }
                bool angled = lp < le && *lp == '<';
                if (lp < le && (*lp == '"' || angled)) {
                    const char *begin = ++lp;
                    while (lp < le && *lp != (angled ? '>' : '"')) ++lp;
                    if (lp == le || lp == begin) {
                        pp_trouble(pp, "an include that cannot be read", "", 0);
                        sb_free(&expansion);
                        continue;
                    }
                    char *inc = strndup(begin, (size_t)(lp - begin));
                    if (pp_include_resolved(pp, dir, inc, angled, is_import, is_next)) {
                        /* handled */
                    } else if (pp_builtin_header(inc)) {
                        if (!pp_set_contains(pp, inc)) {
                            pp_set_add(pp, inc);
                            const char *body = !strcmp(inc, "stdbool.h")
                                ? "#define bool _Bool\n#define true 1\n#define false 0\n"
                                  "#define __bool_true_false_are_defined 1\n"
                                : "typedef char * __builtin_va_list;\n"
                                  "typedef __builtin_va_list va_list;\n";
                            pp_process_buffer(pp, NULL, body, strlen(body), false);
                        }
                    } else {
                        pp_trouble(pp, "no such header:", inc, strlen(inc));
                    }
                    free(inc);
                } else {
                    pp_trouble(pp, "an include that cannot be read", "", 0);
                }
                sb_free(&expansion);
            }
            continue;
        }

        if (!active) continue;
        while (lp < le && *lp == '@' && le - lp >= 7 && memcmp(lp, "@import", 7) == 0 &&
               (le - lp == 7 || !is_ident_char((unsigned char)lp[7]))) {
            pp_handle_at_import(pp, dir, &lp, le);
        }
        if (lp == le) continue;
        if (pp->plain) pp_expand_plain(pp, clean, clen, lp, le, &pos);
        else pp_expand_line(pp, lp, (size_t)(le - lp), &pp->out, false);
        sb_append_char(&pp->out, '\n');
    }

    if (sp) pp_trouble(pp, "an #if without its #endif", "", 0);
    if (pp->include_depth > 1) pp_mark_file(pp, outer_file);
    pp->include_dir = saved_dir;
    pp->cur_path = saved_path;
    free(owned_clean);
    free(dir);
    pp->include_depth--;
}

static void pp_process_buffer(Preproc *pp, const char *path, const char *src, size_t len, bool is_user) {
    pp_process_buffer_ex(pp, path, src, len, is_user, false);
}

/* ============================================================================
 * Stage 2: Type Table & C-to-Swift / AAPCS64 Layout Engine
 * ========================================================================== */

typedef struct ObjCCapacity {
    uint32_t categories, protocols, properties, methods;
} ObjCCapacity;

typedef struct TypeBridge { StrView object, mutable_object; } TypeBridge;

typedef struct Parser {
    Arena *arena;
    ClangModule *mod;
    const ClangImportConfig *cfg;
    Preproc *pp;

    const char *src;
    const char *p;
    const char *end;

    ClangType *types;
    uint32_t type_count;
    uint32_t type_cap;

    /* Dynamic arrays transferred to mod at end */
    ClangStruct *structs; uint32_t struct_count, struct_cap;
    ClangEnum *enums; uint32_t enum_count, enum_cap;
    ClangFunc *funcs; uint32_t func_count, func_cap;
    ClangConst *consts; uint32_t const_count, const_cap;
    ClangTypedef *typedefs; uint32_t typedef_count, typedef_cap;
    ClangObjCInterface *ifaces; uint32_t iface_count, iface_cap;

    uint32_t anon_counter;
    uint32_t record_depth;
    uint32_t pack, pack_depth;
    uint32_t pack_stack[64];
    uint32_t assume_nonnull, audit_depth;
    bool audits[64];
    uint16_t attr_slots[512];
    bool attrs_ready;
    ObjCCapacity *iface_caps;
    uint32_t iface_caps_count, iface_caps_cap;
    TypeBridge *bridges;
    uint32_t bridge_cap;
} Parser;

#define PUSH_VEC(p, arr, cnt, cap, T, val) do { \
    if ((cnt) == (cap)) { \
        uint32_t ncap = (cap) ? (cap) * 2u : 4u; \
        T *na = ARENA_ALLOC_N((p)->arena, T, ncap); \
        if ((cnt)) memcpy(na, (arr), (cnt) * sizeof(T)); \
        (arr) = na; (cap) = ncap; \
    } \
    (arr)[(cnt)++] = (val); \
} while (0)

static void register_type(Parser *ps, ClangType t) {
    uint32_t i = index_get(ps->mod, IDX_TYPE, t.name);
    if (i == UINT32_MAX) {
        index_put(ps->mod, IDX_TYPE, t.name, ps->type_count, 0);
        PUSH_VEC(ps, ps->types, ps->type_count, ps->type_cap, ClangType, t);
    } else {
        ps->types[i] = t;
    }
}

static void add_type_entry(Parser *ps, const char *name, const char *target,
                           const char *swift, uint32_t size, uint32_t align, bool func_ptr) {
    register_type(ps, (ClangType){sv_from_cstr(name), sv_from_cstr(target), sv_from_cstr(swift),
                                  size, align, func_ptr, CLANG_TYPE_BUILTIN});
}

static void init_builtin_types(Parser *ps) {
    ps->mod->index = ARENA_ALLOC(ps->arena, struct ClangImportIndex);
    add_type_entry(ps, "__int128", "__int128", "Int128", 16, 16, false);
    add_type_entry(ps, "unsigned __int128", "unsigned __int128", "UInt128", 16, 16, false);
    add_type_entry(ps, "__int128_t", "__int128_t", "Int128", 16, 16, false);
    add_type_entry(ps, "__uint128_t", "__uint128_t", "UInt128", 16, 16, false);
    add_type_entry(ps, "_Float16", "_Float16", "Float16", 2, 2, false);
    add_type_entry(ps, "__fp16", "__fp16", "Float16", 2, 2, false);
    add_type_entry(ps, "void", "void", "Void", 0, 1, false);
    add_type_entry(ps, "bool", "bool", "Bool", 1, 1, false);
    add_type_entry(ps, "_Bool", "_Bool", "Bool", 1, 1, false);
    add_type_entry(ps, "BOOL", "BOOL", "Bool", 1, 1, false);
    add_type_entry(ps, "char", "char", "CChar", 1, 1, false);
    add_type_entry(ps, "signed char", "signed char", "Int8", 1, 1, false);
    add_type_entry(ps, "unsigned char", "unsigned char", "UInt8", 1, 1, false);
    add_type_entry(ps, "short", "short", "Int16", 2, 2, false);
    add_type_entry(ps, "unsigned short", "unsigned short", "UInt16", 2, 2, false);
    add_type_entry(ps, "int", "int", "Int32", 4, 4, false);
    add_type_entry(ps, "unsigned int", "unsigned int", "UInt32", 4, 4, false);
    add_type_entry(ps, "unsigned", "unsigned", "UInt32", 4, 4, false);
    add_type_entry(ps, "long", "long", "Int", 8, 8, false);
    add_type_entry(ps, "unsigned long", "unsigned long", "UInt", 8, 8, false);
    add_type_entry(ps, "long long", "long long", "Int64", 8, 8, false);
    add_type_entry(ps, "unsigned long long", "unsigned long long", "UInt64", 8, 8, false);
    add_type_entry(ps, "float", "float", "Float", 4, 4, false);
    add_type_entry(ps, "double", "double", "Double", 8, 8, false);
    add_type_entry(ps, "long double", "long double", "Double", 8, 8, false);
    add_type_entry(ps, "int8_t", "int8_t", "Int8", 1, 1, false);
    add_type_entry(ps, "uint8_t", "uint8_t", "UInt8", 1, 1, false);
    add_type_entry(ps, "int16_t", "int16_t", "Int16", 2, 2, false);
    add_type_entry(ps, "uint16_t", "uint16_t", "UInt16", 2, 2, false);
    add_type_entry(ps, "int32_t", "int32_t", "Int32", 4, 4, false);
    add_type_entry(ps, "uint32_t", "uint32_t", "UInt32", 4, 4, false);
    add_type_entry(ps, "int64_t", "int64_t", "Int64", 8, 8, false);
    add_type_entry(ps, "uint64_t", "uint64_t", "UInt64", 8, 8, false);
    add_type_entry(ps, "size_t", "size_t", "Int", 8, 8, false);
    add_type_entry(ps, "ssize_t", "ssize_t", "Int", 8, 8, false);
    add_type_entry(ps, "ptrdiff_t", "ptrdiff_t", "Int", 8, 8, false);
    add_type_entry(ps, "intptr_t", "intptr_t", "Int", 8, 8, false);
    add_type_entry(ps, "uintptr_t", "uintptr_t", "UInt", 8, 8, false);
    add_type_entry(ps, "wchar_t", "wchar_t", "Int32", 4, 4, false);
    add_type_entry(ps, "NSInteger", "NSInteger", "Int", 8, 8, false);
    add_type_entry(ps, "NSUInteger", "NSUInteger", "UInt", 8, 8, false);
    add_type_entry(ps, "CFIndex", "CFIndex", "Int", 8, 8, false);
    add_type_entry(ps, "CFOptionFlags", "CFOptionFlags", "UInt", 8, 8, false);
    add_type_entry(ps, "CGFloat", "CGFloat", "Double", 8, 8, false);
    add_type_entry(ps, "id", "id", "AnyObject", 8, 8, false);
    add_type_entry(ps, "instancetype", "instancetype", "Self", 8, 8, false);
    add_type_entry(ps, "SEL", "SEL", "Selector", 8, 8, false);
    add_type_entry(ps, "Class", "Class", "AnyClass", 8, 8, false);
    add_type_entry(ps, "IMP", "IMP", "OpaquePointer", 8, 8, true);
    add_type_entry(ps, "va_list", "va_list", "CVaListPointer", 8, 8, false);
    add_type_entry(ps, "__builtin_va_list", "__builtin_va_list", "CVaListPointer", 8, 8, false);
    add_type_entry(ps, "float_t", "float_t", "Float", 4, 4, false);
    add_type_entry(ps, "double_t", "double_t", "Double", 8, 8, false);
}

static const ClangType *lookup_type(const Parser *ps, StrView name) {
    uint32_t i = index_get(ps->mod, IDX_TYPE, name);
    if (i >= ps->type_count) return NULL;
    const ClangType *t = &ps->types[i];
    /* An alias may predate its tag's complete definition. */
    if (t->kind == CLANG_TYPE_TYPEDEF && !t->size) {
        uint32_t tag = index_get(ps->mod, IDX_TYPE, t->c_target);
        if (tag < ps->type_count && ps->types[tag].size) return &ps->types[tag];
    }
    return t;
}

static void resolve_type_layout(const Parser *ps, StrView c_type, uint32_t *out_size, uint32_t *out_align) {
    /* Pointer check */
    for (uint32_t i = 0; i < c_type.len; i++) {
        if (c_type.ptr[i] == '*') {
            *out_size = 8;
            *out_align = 8;
            return;
        }
    }
    /* Strip leading const/volatile/struct/enum/union */
    const char *p = c_type.ptr;
    const char *end = p + c_type.len;
    while (p < end) {
        while (p < end && isspace((unsigned char)*p)) p++;
        if (end - p >= 6 && memcmp(p, "const ", 6) == 0) { p += 6; continue; }
        if (end - p >= 9 && memcmp(p, "volatile ", 9) == 0) { p += 9; continue; }
        if (end - p >= 7 && memcmp(p, "struct ", 7) == 0) { p += 7; continue; }
        if (end - p >= 6 && memcmp(p, "union ", 6) == 0) { p += 6; continue; }
        if (end - p >= 5 && memcmp(p, "enum ", 5) == 0) { p += 5; continue; }
        break;
    }
    while (end > p && isspace((unsigned char)end[-1])) end--;
    StrView base = sv_make(p, (uint32_t)(end - p));

    const ClangType *te = lookup_type(ps, base);
    if (te) {
        *out_size = te->size;
        *out_align = te->align ? te->align : 1;
        return;
    }
    /* Conservative default: 8-byte pointer/opaque */
    *out_size = 8;
    *out_align = 8;
}

static StrView c_type_to_swift(Parser *ps, StrView c_type, int ptr_depth, bool is_const) {
    /* Strip qualifiers and struct/enum/union keyword */
    const char *p = c_type.ptr;
    const char *end = p + c_type.len;
    bool base_const = is_const;
    while (p < end) {
        while (p < end && isspace((unsigned char)*p)) p++;
        if (end - p >= 6 && memcmp(p, "const ", 6) == 0) { base_const = true; p += 6; continue; }
        if (end - p >= 9 && memcmp(p, "volatile ", 9) == 0) { p += 9; continue; }
        if (end - p >= 9 && memcmp(p, "restrict ", 9) == 0) { p += 9; continue; }
        if (end - p >= 7 && memcmp(p, "struct ", 7) == 0) { p += 7; continue; }
        if (end - p >= 6 && memcmp(p, "union ", 6) == 0) { p += 6; continue; }
        if (end - p >= 5 && memcmp(p, "enum ", 5) == 0) { p += 5; continue; }
        break;
    }
    while (end > p && isspace((unsigned char)end[-1])) end--;
    /* Strip trailing const */
    if (end - p >= 6 && memcmp(end - 6, " const", 6) == 0) {
        base_const = true;
        end -= 6;
        while (end > p && isspace((unsigned char)end[-1])) end--;
    }

    StrView base = sv_make(p, (uint32_t)(end - p));
    StrView sw = base;
    const ClangType *te = lookup_type(ps, base);
    if (te) sw = te->swift_name;

    if (ptr_depth && te && te->kind == CLANG_TYPE_CLASS) ptr_depth--;
    if (ptr_depth == 0) return arena_copy_sv(ps->arena, sw);

    /* Special void* */
    if (ptr_depth == 1 && (sv_eq_cstr(sw, "Void") || sv_eq_cstr(base, "void"))) {
        return sv_from_cstr(base_const ? "UnsafeRawPointer" : "UnsafeMutableRawPointer");
    }

    StrView cur = arena_copy_sv(ps->arena, sw);
    for (int d = 0; d < ptr_depth; d++) {
        bool use_const = (d == 0) ? base_const : false;
        char *wrapped = arena_printf(ps->arena, "%s<%.*s>",
                                     use_const ? "UnsafePointer" : "UnsafeMutablePointer",
                                     (int)cur.len, cur.ptr);
        cur = sv_from_cstr(wrapped);
    }
    return cur;
}

/* ============================================================================
 * Stage 3: C11 + Objective-C Declaration Parser
 * ========================================================================== */

static void p_skip_ws(Parser *ps) {
    while (ps->p < ps->end && isspace((unsigned char)*ps->p)) ps->p++;
}

static bool p_match_char(Parser *ps, char c) {
    p_skip_ws(ps);
    if (ps->p < ps->end && *ps->p == c) { ps->p++; return true; }
    return false;
}

static bool p_at_char(Parser *ps, char c) {
    p_skip_ws(ps);
    return ps->p < ps->end && *ps->p == c;
}

static StrView p_read_ident(Parser *ps) {
    p_skip_ws(ps);
    if (ps->p >= ps->end || !is_ident_start((unsigned char)*ps->p)) return sv_empty();
    const char *s = ps->p;
    while (ps->p < ps->end && is_ident_char((unsigned char)*ps->p)) ps->p++;
    return sv_make(s, (uint32_t)(ps->p - s));
}

static StrView p_peek_ident(Parser *ps) {
    const char *save = ps->p;
    StrView r = p_read_ident(ps);
    ps->p = save;
    return r;
}

static void p_skip_balanced(Parser *ps, char open, char close) {
    p_skip_ws(ps);
    if (ps->p >= ps->end || *ps->p != open) return;
    int depth = 0;
    while (ps->p < ps->end) {
        char c = *ps->p++;
        if (c == '"' || c == '\'') {
            char q = c;
            while (ps->p < ps->end && *ps->p != q) {
                if (*ps->p == '\\' && ps->p + 1 < ps->end) ps->p++;
                ps->p++;
            }
            if (ps->p < ps->end) ps->p++;
            continue;
        }
        if (c == open) depth++;
        else if (c == close) {
            depth--;
            if (depth == 0) return;
        }
    }
}

static bool is_ignored_attr_macro(Parser *ps, StrView id, bool *takes_parens) {
    *takes_parens = false;
    static const char *const k_with_parens[] = {
        "NS_HEADER_AUDIT_BEGIN", "NS_HEADER_AUDIT_END", "CF_HEADER_AUDIT_BEGIN", "CF_HEADER_AUDIT_END",
        "__import_pack", "_Pragma", "__attribute__", "__attribute", "__declspec", "__asm", "__asm__", "asm",
        "_Alignas", "API_AVAILABLE", "API_UNAVAILABLE", "API_DEPRECATED",
        "API_DEPRECATED_WITH_REPLACEMENT", "NS_AVAILABLE", "NS_AVAILABLE_IOS",
        "NS_AVAILABLE_MAC", "NS_DEPRECATED", "NS_DEPRECATED_IOS", "NS_DEPRECATED_MAC",
        "NS_ENUM_AVAILABLE", "NS_ENUM_AVAILABLE_IOS", "NS_ENUM_AVAILABLE_MAC",
        "NS_ENUM_DEPRECATED", "NS_SWIFT_NAME", "CF_SWIFT_NAME", "SWIFT_NAME",
        "CF_BRIDGED_RELATED_TYPE", "NS_SWIFT_NEWTYPE", "alignas",
        "CF_SWIFT_UNAVAILABLE", "CF_SWIFT_ASYNC_NAME", "NS_SWIFT_UNAVAILABLE_MSG",
        "NS_SWIFT_UNAVAILABLE_FROM_ASYNC", "NS_SWIFT_ASYNC_THROWS", "NS_SWIFT_UNAVAILABLE_FROM_ASYNC_MSG",
        "__asm_name", "__alloc_align", "__printflike", "__scanflike", "__swift_attr__",
        "__DARWIN_ALIAS", "__DARWIN_ALIAS_C", "__DARWIN_ALIAS_I", "__DARWIN_EXTSN",
        "__DARWIN_EXTSN_C", "__OSX_AVAILABLE", "__OSX_AVAILABLE_STARTING",
        "__OSX_AVAILABLE_BUT_DEPRECATED", "__OSX_AVAILABLE_BUT_DEPRECATED_MSG",
        "__IOS_AVAILABLE", "__TVOS_AVAILABLE", "__WATCHOS_AVAILABLE",
        "__API_AVAILABLE", "__API_UNAVAILABLE", "__API_DEPRECATED",
        "__API_DEPRECATED_WITH_REPLACEMENT", "CF_BRIDGED_TYPE", "CF_BRIDGED_MUTABLE_TYPE",
        "__swift_name__", "SWIFT_UNAVAILABLE", "NS_UNAVAILABLE",
        "NS_SWIFT_UNAVAILABLE", "NS_SWIFT_ASYNC", "NS_SWIFT_ASYNC_NAME", "NS_FORMAT_FUNCTION",
        "NS_FORMAT_ARGUMENT", "NS_REPLACES",
        "__alloc_size", "__format__", "__nonnull_arg",
        NULL
    };
    static const char *const k_bare[] = {
        "__extension__", "__restrict", "__restrict__", "restrict",
        "__inline", "__inline__", "__forceinline", "__always_inline",
        "__nonnull", "__nullable", "__null_unspecified",
        "_Nonnull", "_Nullable", "_Null_unspecified", "__nullable_result",
        "__kindof", "__autoreleasing", "__strong", "__weak", "__unsafe_unretained",
        "NS_ASSUME_NONNULL_BEGIN", "NS_ASSUME_NONNULL_END",
        "CF_ASSUME_NONNULL_BEGIN", "CF_ASSUME_NONNULL_END",
        "CF_IMPLICIT_BRIDGING_ENABLED", "CF_IMPLICIT_BRIDGING_DISABLED",
        "NS_REFINED_FOR_SWIFT", "NS_RETURNS_RETAINED", "NS_RETURNS_NOT_RETAINED",
        "NS_DESIGNATED_INITIALIZER", "NS_REQUIRES_SUPER", "NS_ROOT_CLASS",
        "CF_RETURNS_RETAINED", "CF_RETURNS_NOT_RETAINED", "CF_EXPORT", "CF_INLINE",
        "CG_EXTERN", "CG_INLINE", "CG_BOXABLE", "FOUNDATION_EXPORT", "OBJC_EXPORT",
        "OBJC_EXTERN", "OBJC_ROOT_CLASS", "UIKIT_EXTERN", "UIKIT_CLASS_AVAILABLE",
        "__BEGIN_DECLS", "__END_DECLS", "_LIBCPP_HIDE_FROM_ABI",
        "__dead2", "__pure2", "__unused", "__cold", "__const",
        "__DARWIN_NULL", "NS_TYPED_ENUM", "NS_TYPED_EXTENSIBLE_ENUM",
        "CF_TYPED_ENUM", "CF_TYPED_EXTENSIBLE_ENUM", "_Nullable_result",
        "nullable", "nonnull", "null_unspecified", "null_resettable", "NS_NOESCAPE",
        "NS_STRING_ENUM", "NS_EXTENSIBLE_STRING_ENUM", "NS_SWIFT_EXTENSIBLE_STRING_ENUM",
        "CF_REFINED_FOR_SWIFT", "NS_SWIFT_PRIVATE", "NS_OPTIONS_ENUM", "NS_SWIFT_NOTHROW",
        "NS_SWIFT_SENDING", "NS_SWIFT_UNSAFE_NONISOLATED", "NS_SWIFT_NONSENDABLE",
        "CF_SWIFT_SENDABLE", "CF_SWIFT_NONSENDABLE", "NS_SWIFT_NONISOLATED_UNSAFE",
        "NS_RETURNS_INNER_POINTER", "NS_CONSUMED", "CF_CONSUMED", "NS_CONSUMES_SELF",
        "NS_AUTOMATED_REFCOUNT_UNAVAILABLE", "NS_RETURNS_AUTORELEASED",
        "__block", "__dead", "__pure", "__result_use_check",
        "NS_SWIFT_SENDABLE", "NS_SWIFT_UI_ACTOR", "NS_SWIFT_NONISOLATED",
        "NS_REQUIRES_NIL_TERMINATION", "NS_WARN_UNUSED_RESULT",
        NULL
    };
    /* Build a spelling index once per import for the repeated declarator probes. */
    const char *const *lists[] = {k_bare, k_with_parens};
    if (!ps->attrs_ready) {
        for (unsigned k = 0; k < 2; k++) {
            for (unsigned i = 0; lists[k][i]; i++) {
                uint32_t j = sv_hash(sv_from_cstr(lists[k][i])) & 511;
                while (ps->attr_slots[j]) j = (j + 1) & 511;
                ps->attr_slots[j] = (uint16_t)(((i + 1) << 1) | k);
            }
        }
        ps->attrs_ready = true;
    }
    for (uint32_t j = sv_hash(id) & 511; ps->attr_slots[j]; j = (j + 1) & 511) {
        uint16_t slot = ps->attr_slots[j];
        if (sv_eq_cstr(id, lists[slot & 1][(slot >> 1) - 1])) {
            *takes_parens = (slot & 1) != 0;
            return true;
        }
    }
    return false;
}

typedef struct DeclAttrs {
    StrView swift_name;
    ClangNullability nullability;
    bool explicit_nullability;
    bool typed_enum, extensible;
    bool packed;
    uint32_t aligned;
    bool pointer_const;
    StrView objc_bridge;
    bool refined, mutable_bridge, options, is_extern, is_inline;
    bool vector_bytes;
    uint32_t vector;
    uint64_t nonnull_args;
} DeclAttrs;

static StrView trimmed(const char *start, const char *end) {
    trim_ws(&start, end);
    while (end > start && isspace((unsigned char)end[-1])) end--;
    return sv_make(start, (uint32_t)(end - start));
}

static void read_nullability(DeclAttrs *a, StrView id) {
    if (sv_eq_cstr(id, "nullable") || sv_eq_cstr(id, "_Nullable") ||
        sv_eq_cstr(id, "__nullable") || sv_eq_cstr(id, "_Nullable_result") ||
        sv_eq_cstr(id, "__nullable_result")) a->nullability = CLANG_NULLABLE;
    else if (sv_eq_cstr(id, "nonnull") || sv_eq_cstr(id, "_Nonnull") ||
             sv_eq_cstr(id, "__nonnull")) a->nullability = CLANG_NONNULL;
    else if (sv_eq_cstr(id, "_Null_unspecified") || sv_eq_cstr(id, "__null_unspecified") ||
             sv_eq_cstr(id, "null_unspecified") || sv_eq_cstr(id, "null_resettable")) a->nullability = CLANG_NULLABILITY_UNSPECIFIED;
    else return;
    a->explicit_nullability = true;
}

static bool pointer_spelling(const Parser *ps, StrView type) {
    for (uint32_t n = 0; n <= ps->typedef_count; ++n) {
        if (memchr(type.ptr, '*', type.len) || sv_eq_cstr(type, "id") || sv_eq_cstr(type, "Class") ||
            sv_eq_cstr(type, "SEL") || sv_eq_cstr(type, "instancetype") || sv_eq_cstr(type, "IMP"))
            return true;
        uint32_t i = index_get(ps->mod, IDX_TYPEDEF, type);
        if (i >= ps->typedef_count || sv_eq(type, ps->typedefs[i].c_target)) break;
        type = ps->typedefs[i].c_target;
    }
    return false;
}

static ClangNullability type_nullability(Parser *ps, DeclAttrs a, StrView base, int ptrs) {
    if (a.explicit_nullability) return a.nullability;
    /* A pointer typedef can be declared outside the audited region in which
     * it is used. Follow aliases until a qualifier or pointer layer is found. */
    for (uint32_t depth = 0; !ptrs && depth < ps->typedef_count; depth++) {
        uint32_t i = index_get(ps->mod, IDX_TYPEDEF, base);
        if (i >= ps->typedef_count) break;
        const ClangTypedef *td = &ps->typedefs[i];
        if (td->nullability || td->has_explicit_nullability) return td->nullability;
        if (td->array_count || sv_eq(base, td->c_target)) break;
        base = td->c_target;
        while (base.len && base.ptr[base.len - 1] == '*') {
            base.len--;
            ptrs++;
        }
    }
    if (ps->assume_nonnull && (ptrs == 1 || sv_eq_cstr(base, "id") ||
        sv_eq_cstr(base, "instancetype") || sv_eq_cstr(base, "Class"))) return CLANG_NONNULL;
    return CLANG_NULLABILITY_UNSPECIFIED;
}

static StrView attribute_argument(Parser *ps) {
    if (!p_at_char(ps, '(')) return sv_empty();
    const char *begin = ps->p + 1;
    p_skip_balanced(ps, '(', ')');
    if (ps->p <= begin || ps->p[-1] != ')') return sv_empty();
    StrView arg = trimmed(begin, ps->p - 1);
    if (arg.len >= 2 && arg.ptr[0] == '"' && arg.ptr[arg.len - 1] == '"')
        arg = sv_make(arg.ptr + 1, arg.len - 2);
    return arg;
}

static bool eval_integer(Parser *ps, StrView expr, int64_t *value);

static StrView decl_swift_name(Parser *ps, StrView name, StrView swift, bool refined) {
    if (swift.len || !refined || !name.len || sv_starts_with_cstr(name, "__anon_")) return swift;
    if (sv_starts_with_cstr(name, "__")) return name;
    return sv_from_cstr(arena_printf(ps->arena, "__%.*s", (int)name.len, name.ptr));
}

static void record_attribute(Parser *ps, DeclAttrs *a, StrView id, StrView arg) {
    read_nullability(a, id);
    if (id.len > 4 && !memcmp(id.ptr, "__", 2) && !memcmp(id.ptr + id.len - 2, "__", 2))
        id = sv_make(id.ptr + 2, id.len - 4);
    if (sv_eq_cstr(id, "NS_SWIFT_NAME") || sv_eq_cstr(id, "CF_SWIFT_NAME") ||
        sv_eq_cstr(id, "SWIFT_NAME") || sv_eq_cstr(id, "swift_name")) {
        if (arg.len) a->swift_name = arena_copy_sv(ps->arena, arg);
    } else if (sv_eq_cstr(id, "NS_REFINED_FOR_SWIFT") || sv_eq_cstr(id, "CF_REFINED_FOR_SWIFT") ||
               sv_eq_cstr(id, "swift_private") || sv_eq_cstr(id, "NS_SWIFT_PRIVATE")) {
        a->refined = true;
    } else if (sv_eq_cstr(id, "CF_BRIDGED_TYPE") || sv_eq_cstr(id, "CF_BRIDGED_MUTABLE_TYPE") ||
               sv_eq_cstr(id, "objc_bridge") || sv_eq_cstr(id, "objc_bridge_mutable") ||
               sv_eq_cstr(id, "objc_bridge_related") || sv_eq_cstr(id, "CF_BRIDGED_RELATED_TYPE")) {
        const char *end = arg.ptr;
        while (end < arg.ptr + arg.len && is_ident_char((unsigned char)*end)) end++;
        if (end != arg.ptr) {
            a->objc_bridge = arena_copy_sv(ps->arena, sv_make(arg.ptr, (uint32_t)(end - arg.ptr)));
            a->mutable_bridge = sv_eq_cstr(id, "CF_BRIDGED_MUTABLE_TYPE") ||
                                sv_eq_cstr(id, "objc_bridge_mutable");
        }
    } else if (sv_eq_cstr(id, "NS_TYPED_ENUM") || sv_eq_cstr(id, "CF_TYPED_ENUM") ||
               sv_eq_cstr(id, "NS_TYPED_EXTENSIBLE_ENUM") || sv_eq_cstr(id, "CF_TYPED_EXTENSIBLE_ENUM") ||
               sv_eq_cstr(id, "NS_STRING_ENUM") || sv_eq_cstr(id, "NS_EXTENSIBLE_STRING_ENUM") ||
               sv_eq_cstr(id, "NS_SWIFT_EXTENSIBLE_STRING_ENUM") || sv_eq_cstr(id, "NS_SWIFT_NEWTYPE") ||
               sv_eq_cstr(id, "swift_newtype") || sv_eq_cstr(id, "swift_wrapper")) {
        a->typed_enum = true;
        a->extensible = sv_eq_cstr(id, "NS_TYPED_EXTENSIBLE_ENUM") ||
                        sv_eq_cstr(id, "CF_TYPED_EXTENSIBLE_ENUM") ||
                        sv_eq_cstr(id, "NS_SWIFT_EXTENSIBLE_STRING_ENUM") ||
                        sv_eq_cstr(id, "NS_EXTENSIBLE_STRING_ENUM") || sv_eq_cstr(arg, "struct");
    } else if (sv_eq_cstr(id, "flag_enum") || sv_eq_cstr(id, "NS_OPTIONS_ENUM")) {
        a->options = true;
    } else if (sv_eq_cstr(id, "returns_nonnull")) {
        a->explicit_nullability = true;
        a->nullability = CLANG_NONNULL;
    } else if (sv_eq_cstr(id, "packed")) {
        a->packed = true;
    } else if (sv_eq_cstr(id, "aligned") || sv_eq_cstr(id, "_Alignas") || sv_eq_cstr(id, "alignas")) {
        const ClangType *t = arg.len ? lookup_type(ps, arg) : NULL;
        int64_t align = t ? t->align : 16;
        if (arg.len && !t && !eval_integer(ps, arg, &align)) return;
        if (align <= 65536 && align > a->aligned && !(align & (align - 1))) a->aligned = (uint32_t)align;
    } else if (sv_eq_cstr(id, "ext_vector_type") || sv_eq_cstr(id, "vector_size") ||
               sv_eq_cstr(id, "neon_vector_type") || sv_eq_cstr(id, "neon_polyvector_type")) {
        int64_t n = 0;
        if (arg.len && eval_integer(ps, arg, &n) && n > 0 && n <= 65536) {
            a->vector = (uint32_t)n;
            a->vector_bytes = sv_eq_cstr(id, "vector_size");
        }
    } else if (sv_eq_cstr(id, "CF_EXPORT") || sv_eq_cstr(id, "CG_EXTERN") ||
               sv_eq_cstr(id, "FOUNDATION_EXPORT") || sv_eq_cstr(id, "UIKIT_EXTERN") ||
               sv_eq_cstr(id, "OBJC_EXPORT") || sv_eq_cstr(id, "OBJC_EXTERN")) {
        a->is_extern = true;
    } else if (sv_eq_cstr(id, "__inline") || sv_eq_cstr(id, "inline") ||
               sv_eq_cstr(id, "__forceinline") || sv_eq_cstr(id, "__always_inline") ||
               sv_eq_cstr(id, "CF_INLINE") || sv_eq_cstr(id, "CG_INLINE")) {
        a->is_inline = true;
    }
}

static void set_pack(Parser *ps, StrView arg) {
    const char *q = arg.ptr, *end = q + arg.len;
    if (sv_starts_with_cstr(arg, "push")) {
        if (ps->pack_depth < 64) ps->pack_stack[ps->pack_depth++] = ps->pack;
    } else if (sv_starts_with_cstr(arg, "pop")) {
        ps->pack = ps->pack_depth ? ps->pack_stack[--ps->pack_depth] : 0;
    } else if (!arg.len) {
        ps->pack = 0;
    }
    while (q < end && !isdigit((unsigned char)*q)) q++;
    if (q < end) {
        unsigned long n = strtoul(q, NULL, 10);
        if (n <= 16 && !(n & (n - 1))) ps->pack = (uint32_t)n;
    }
}

static bool parse_attributes(Parser *ps, DeclAttrs *attrs) {
    const char *start = ps->p;
    for (;;) {
        const char *save = ps->p;
        StrView id = p_read_ident(ps);
        bool parens = false;
        if (!id.len || !is_ignored_attr_macro(ps, id, &parens)) {
            ps->p = save;
            break;
        }
        StrView arg = parens ? attribute_argument(ps) : sv_empty();
        if (sv_eq_cstr(id, "__import_pack")) set_pack(ps, arg);
        if (sv_eq_cstr(id, "NS_ASSUME_NONNULL_BEGIN") || sv_eq_cstr(id, "CF_ASSUME_NONNULL_BEGIN") ||
            (sv_eq_cstr(id, "_Pragma") && sv_eq_cstr(arg, "clang assume_nonnull begin")))
            ps->assume_nonnull++;
        if ((sv_eq_cstr(id, "NS_ASSUME_NONNULL_END") || sv_eq_cstr(id, "CF_ASSUME_NONNULL_END") ||
             (sv_eq_cstr(id, "_Pragma") && sv_eq_cstr(arg, "clang assume_nonnull end"))) && ps->assume_nonnull)
            ps->assume_nonnull--;
        if (sv_eq_cstr(id, "NS_HEADER_AUDIT_BEGIN") || sv_eq_cstr(id, "CF_HEADER_AUDIT_BEGIN")) {
            bool audited = false;
            const char *q = arg.ptr, *end = q + arg.len;
            while (q < end) {
                const char *word = q;
                while (q < end && *q != ',') q++;
                if (sv_eq_cstr(trimmed(word, q), "nullability")) audited = true;
                if (q < end) q++;
            }
            if (ps->audit_depth < 64) {
                ps->audits[ps->audit_depth] = audited;
                if (audited) ps->assume_nonnull++;
            }
            ps->audit_depth++;
        } else if ((sv_eq_cstr(id, "NS_HEADER_AUDIT_END") || sv_eq_cstr(id, "CF_HEADER_AUDIT_END")) &&
                   ps->audit_depth && --ps->audit_depth < 64 && ps->audits[ps->audit_depth] && ps->assume_nonnull) {
            ps->assume_nonnull--;
        }
        if (!attrs) continue;
        if (sv_eq_cstr(id, "__attribute__") || sv_eq_cstr(id, "__attribute")) {
            const char *after = ps->p, *end = ps->end;
            ps->p = arg.ptr;
            ps->end = arg.ptr + arg.len;
            p_match_char(ps, '(');
            while (ps->p < ps->end) {
                StrView attr = p_read_ident(ps);
                if (!attr.len) break;
                StrView value = attribute_argument(ps);
                if (sv_eq_cstr(attr, "nonnull") || sv_eq_cstr(attr, "__nonnull__")) {
                    if (!value.len) attrs->nonnull_args = UINT64_MAX;
                    const char *q = value.ptr, *stop = q + value.len;
                    while (q < stop) {
                        trim_ws(&q, stop);
                        unsigned n = 0;
                        while (q < stop && isdigit((unsigned char)*q)) n = n * 10 + (unsigned)(*q++ - '0');
                        if (n && n <= 64) attrs->nonnull_args |= UINT64_C(1) << (n - 1);
                        trim_ws(&q, stop);
                        if (q == stop || *q++ != ',') break;
                    }
                } else record_attribute(ps, attrs, attr, value);
                if (!p_match_char(ps, ',')) break;
            }
            ps->p = after;
            ps->end = end;
        } else {
            record_attribute(ps, attrs, id, arg);
        }
    }
    return ps->p != start;
}

static void skip_to_semi_or_end(Parser *ps) {
    while (ps->p < ps->end) {
        char c = *ps->p++;
        if (c == ';') return;
        if (c == '{') { ps->p--; p_skip_balanced(ps, '{', '}'); continue; }
        if (c == '(') { ps->p--; p_skip_balanced(ps, '(', ')'); continue; }
        if (c == '"' || c == '\'') {
            char q = c;
            while (ps->p < ps->end && *ps->p != q) {
                if (*ps->p == '\\' && ps->p + 1 < ps->end) ps->p++;
                ps->p++;
            }
            if (ps->p < ps->end) ps->p++;
        }
    }
}

static bool is_storage_kw(StrView id) {
    return sv_eq_cstr(id, "extern") || sv_eq_cstr(id, "static") ||
           sv_eq_cstr(id, "inline") || sv_eq_cstr(id, "register") ||
           sv_eq_cstr(id, "auto") || sv_eq_cstr(id, "_Thread_local");
}

/* Forward decls */
static ClangStruct *parse_struct_or_union(Parser *ps, bool is_union, DeclAttrs *attrs);
static ClangEnum *parse_enum_body(Parser *ps, StrView name, StrView base_c, bool is_options);

static ClangStruct *upsert_struct(Parser *ps, ClangStruct st) {
    uint32_t i = index_get(ps->mod, IDX_STRUCT, st.name);
    if (i == UINT32_MAX) {
        i = ps->struct_count;
        index_put(ps->mod, IDX_STRUCT, st.name, i, 0);
        PUSH_VEC(ps, ps->structs, ps->struct_count, ps->struct_cap, ClangStruct, st);
    } else if (st.is_defined || !ps->structs[i].is_defined) {
        if (!st.swift_name.len) st.swift_name = ps->structs[i].swift_name;
        st.is_refined_for_swift |= ps->structs[i].is_refined_for_swift;
        ps->structs[i] = st;
    }
    st = ps->structs[i];
    register_type(ps, (ClangType){st.name, st.name, st.swift_name.len ? st.swift_name : st.name,
                                  st.size, st.align, false, st.is_union ? CLANG_TYPE_UNION : CLANG_TYPE_STRUCT});
    return &ps->structs[i];
}

static ClangEnum *upsert_enum(Parser *ps, ClangEnum en) {
    uint32_t i = index_get(ps->mod, IDX_ENUM, en.name);
    en.swift_name = decl_swift_name(ps, en.name, en.swift_name, en.is_refined_for_swift);
    if (i == UINT32_MAX) {
        i = ps->enum_count;
        index_put(ps->mod, IDX_ENUM, en.name, i, 0);
        PUSH_VEC(ps, ps->enums, ps->enum_count, ps->enum_cap, ClangEnum, en);
    } else if (en.is_defined || !ps->enums[i].is_defined) {
        if (!en.swift_name.len) en.swift_name = ps->enums[i].swift_name;
        en.is_refined_for_swift |= ps->enums[i].is_refined_for_swift;
        ps->enums[i] = en;
    }
    en = ps->enums[i];
    for (uint32_t j = 0; j < en.case_count; j++)
        index_put(ps->mod, IDX_CASE, en.cases[j].name, i, j);
    register_type(ps, (ClangType){en.name, en.name, en.swift_name.len ? en.swift_name : en.name,
                                  en.size, en.align, false, CLANG_TYPE_ENUM});
    return &ps->enums[i];
}

static void upsert_func(Parser *ps, ClangFunc fn) {
    uint32_t i = index_get(ps->mod, IDX_FUNC, fn.name);
    if (i < ps->func_count) {
        if (!fn.swift_name.len) fn.swift_name = ps->funcs[i].swift_name;
        fn.is_refined_for_swift |= ps->funcs[i].is_refined_for_swift;
        ps->funcs[i] = fn;
        return;
    }
    index_put(ps->mod, IDX_FUNC, fn.name, ps->func_count, 0);
    PUSH_VEC(ps, ps->funcs, ps->func_count, ps->func_cap, ClangFunc, fn);
}

static void upsert_const(Parser *ps, ClangConst c) {
    uint32_t i = index_get(ps->mod, IDX_CONST, c.name);
    if (i < ps->const_count) {
        ClangConst *old = &ps->consts[i];
        if (!old->swift_name.len) old->swift_name = c.swift_name;
        old->is_refined_for_swift |= c.is_refined_for_swift;
        if (c.value.len && !old->value.len) {
            c.is_refined_for_swift = old->is_refined_for_swift;
            if (!c.swift_name.len) c.swift_name = old->swift_name;
            *old = c;
        }
        return;
    }
    index_put(ps->mod, IDX_CONST, c.name, ps->const_count, 0);
    PUSH_VEC(ps, ps->consts, ps->const_count, ps->const_cap, ClangConst, c);
}

static void upsert_typedef(Parser *ps, ClangTypedef td) {
    uint32_t i = index_get(ps->mod, IDX_TYPEDEF, td.name);
    const ClangType *prior = lookup_type(ps, td.name);
    /* Runtime headers also spell the built-in object types as pointers to
     * private records. Keep the language spelling independent of include order. */
    if (prior && prior->size == td.size && !td.swift_name.len &&
        (prior->kind == CLANG_TYPE_BUILTIN || sv_eq_cstr(td.name, "id") ||
         sv_eq_cstr(td.name, "Class") || sv_eq_cstr(td.name, "SEL") || sv_eq_cstr(td.name, "BOOL")))
        td.swift_target = prior->swift_name;
    if (i < ps->typedef_count) {
        const ClangTypedef *old = &ps->typedefs[i];
        if (!td.swift_name.len) td.swift_name = old->swift_name;
        if (!td.objc_bridge.len) td.objc_bridge = old->objc_bridge;
        td.is_refined_for_swift |= old->is_refined_for_swift;
        ps->typedefs[i] = td;
    } else {
        index_put(ps->mod, IDX_TYPEDEF, td.name, ps->typedef_count, 0);
        PUSH_VEC(ps, ps->typedefs, ps->typedef_count, ps->typedef_cap, ClangTypedef, td);
    }
    if (!sv_eq(td.name, td.c_target) || !prior) {
        StrView swift = td.swift_name.len ? td.swift_name : td.swift_target;
        register_type(ps, (ClangType){td.name, td.c_target, swift, td.size, td.align,
                                      td.is_func_ptr, CLANG_TYPE_TYPEDEF});
    }
}

/* Parse a C type specifier (up to declarator name or pointer) */
static StrView parse_type_spec(Parser *ps, bool *out_const, DeclAttrs *attrs) {
    bool uns = false, sign = false, small = false, integer = false;
    unsigned longs = 0;
    StrView base = sv_empty();
    if (out_const) *out_const = false;
    for (;;) {
        parse_attributes(ps, attrs);
        StrView id = p_peek_ident(ps);
        if (!id.len) break;
        if (sv_eq_cstr(id, "const")) {
            if (out_const) *out_const = true;
        } else if (sv_eq_cstr(id, "volatile") || sv_eq_cstr(id, "_Atomic") || is_storage_kw(id)) {
            /* A qualifier can follow the base type. */
        } else if (base.len) {
            break;
        } else if (sv_eq_cstr(id, "unsigned")) uns = true;
        else if (sv_eq_cstr(id, "signed")) sign = true;
        else if (sv_eq_cstr(id, "long")) longs++;
        else if (sv_eq_cstr(id, "short")) small = true;
        else if (sv_eq_cstr(id, "int")) integer = true;
        else if (sv_eq_cstr(id, "char")) {
            base = sv_from_cstr(uns ? "unsigned char" : sign ? "signed char" : "char");
        } else if (sv_eq_cstr(id, "double")) {
            base = sv_from_cstr(longs ? "long double" : "double");
        } else if (sv_eq_cstr(id, "__int128")) {
            base = sv_from_cstr(uns ? "unsigned __int128" : "__int128");
        } else if (integer || uns || sign || small || longs) break;
        else if (sv_eq_cstr(id, "struct") || sv_eq_cstr(id, "union") || sv_eq_cstr(id, "enum")) {
            p_read_ident(ps);
            if (ps->record_depth >= 64) {
                ps->pp->skipped_errors++;
                return sv_empty();
            }
            ps->record_depth++;
            if (sv_eq_cstr(id, "enum")) {
                parse_attributes(ps, attrs);
                StrView tag = p_read_ident(ps);
                StrView raw = sv_from_cstr("int");
                parse_attributes(ps, attrs);
                if (p_match_char(ps, ':')) raw = parse_type_spec(ps, NULL, attrs);
                parse_attributes(ps, attrs);
                if (p_at_char(ps, '{')) {
                    ClangEnum *en = parse_enum_body(ps, tag, raw, attrs && attrs->options);
                    if (en) base = en->name;
                } else if (tag.len) {
                    base = arena_copy_sv(ps->arena, tag);
                }
            } else {
                ClangStruct *st = parse_struct_or_union(ps, sv_eq_cstr(id, "union"), attrs);
                if (st) base = st->name;
            }
            ps->record_depth--;
            if (!base.len) break;
            continue;
        } else {
            base = arena_copy_sv(ps->arena, p_read_ident(ps));
            if (p_at_char(ps, '<')) p_skip_balanced(ps, '<', '>');
            continue;
        }
        p_read_ident(ps);
    }
    if (base.len) return base;
    if (small) return sv_from_cstr(uns ? "unsigned short" : "short");
    if (longs > 1) return sv_from_cstr(uns ? "unsigned long long" : "long long");
    if (longs) return sv_from_cstr(uns ? "unsigned long" : "long");
    if (uns) return sv_from_cstr("unsigned int");
    return (integer || sign) ? sv_from_cstr("int") : sv_empty();
}

static int parse_pointers(Parser *ps, DeclAttrs *attrs) {
    int depth = 0;
    for (;;) {
        parse_attributes(ps, attrs);
        if (!p_match_char(ps, '*')) break;
        if (depth < 64) depth++;
        if (attrs) {
            attrs->pointer_const = false;
            if (depth > 1) attrs->explicit_nullability = false;
        }
        for (;;) {
            parse_attributes(ps, attrs);
            StrView id = p_peek_ident(ps);
            if (!sv_eq_cstr(id, "const") && !sv_eq_cstr(id, "volatile") &&
                !sv_eq_cstr(id, "restrict") && !sv_eq_cstr(id, "_Atomic")) break;
            if (attrs && sv_eq_cstr(id, "const")) attrs->pointer_const = true;
            p_read_ident(ps);
        }
    }
    return depth;
}

static StrView format_c_type_with_ptrs(Arena *a, StrView base, int ptr_depth) {
    if (ptr_depth == 0) return base;
    uint32_t len = base.len + 1 + (uint32_t)ptr_depth;
    char *copy = arena_alloc(a, (size_t)len + 1, 1);
    memcpy(copy, base.ptr, base.len);
    copy[base.len] = ' ';
    memset(copy + base.len + 1, '*', (size_t)ptr_depth);
    copy[len] = 0;
    return sv_make(copy, len);
}

static bool lookup_integer(const Parser *ps, StrView name, int64_t *value) {
    const NameSlot *slot = name_slot(ps->mod->index, IDX_CASE, name);
    if (slot->name.len && slot->pos < ps->enum_count && slot->member < ps->enums[slot->pos].case_count) {
        *value = ps->enums[slot->pos].cases[slot->member].value;
        return true;
    }
    uint32_t i = index_get(ps->mod, IDX_CONST, name);
    if (i >= ps->const_count) return false;
    const ClangConst *c = &ps->consts[i];
    if (!c->value.len || c->is_string || c->is_float) return false;
    char *end;
    *value = (int64_t)strtoull(c->value.ptr, &end, 0);
    return end == c->value.ptr + c->value.len;
}

static bool eval_integer(Parser *ps, StrView expr, int64_t *value) {
    ConstExprParser c = { .p = expr.ptr, .end = expr.ptr + expr.len, .pp = ps->pp,
                          .all_resolved = true, .decls = ps };
    *value = ce_parse_ternary(&c);
    ce_skip_ws(&c);
    return c.all_resolved && c.saw_value && c.p == c.end;
}

typedef struct ArrayShape {
    uint32_t count, rank;
    uint32_t dims[32];
} ArrayShape;

static ArrayShape parse_dimensions(Parser *ps) {
    ArrayShape shape = {.count = 1};
    while (p_at_char(ps, '[')) {
        const char *begin = ps->p + 1;
        p_skip_balanced(ps, '[', ']');
        StrView expr = trimmed(begin, ps->p > begin && ps->p[-1] == ']' ? ps->p - 1 : ps->p);
        int64_t n = 0;
        if (expr.len && (!eval_integer(ps, expr, &n) || n < 0 || n > UINT32_MAX ||
                         (n && shape.count > UINT32_MAX / (uint64_t)n))) {
            ps->pp->skipped_errors++;
            n = 0;
        }
        if (shape.rank < 32) shape.dims[shape.rank++] = (uint32_t)n;
        shape.count *= (uint32_t)n;
    }
    return shape;
}

/* Small fixed C arrays import as nested tuples. Avoid expanding large buffers
 * into unbounded type strings while preserving their exact physical size. */
static StrView array_type(Parser *ps, StrView element, const ArrayShape *shape) {
    if (!shape->rank) return element;
    if (shape->count > 256 || !shape->count) return element;
    for (uint32_t i = shape->rank; i > 0; i--) {
        uint32_t n = shape->dims[i - 1];
        if (n < 2) continue;
        if ((uint64_t)n * (element.len + 2u) > 65536) return element;
        StrBuf b;
        sb_init(&b, n * (element.len + 2u) + 1);
        sb_append_char(&b, '(');
        for (uint32_t k = 0; k < n; k++) {
            if (k) sb_append_cstr(&b, ", ");
            sb_append_bytes(&b, element.ptr, element.len);
        }
        sb_append_char(&b, ')');
        element = arena_copy_sv(ps->arena, sv_make(b.data, (uint32_t)b.len));
        sb_free(&b);
    }
    return element;
}

static StrView parse_callback(Parser *ps, DeclAttrs *attrs) {
    unsigned depth = 0;
    bool indirect = false;
    do {
        if (!p_match_char(ps, '(')) break;
        depth++;
        parse_attributes(ps, attrs);
        if (p_match_char(ps, '^')) {
            indirect = true;
            parse_attributes(ps, attrs);
        } else if (parse_pointers(ps, attrs)) indirect = true;
    } while (p_at_char(ps, '('));
    StrView name = indirect ? p_read_ident(ps) : sv_empty();
    while (depth) {
        while (ps->p < ps->end && *ps->p != ')' && *ps->p != ';') ps->p++;
        if (!p_match_char(ps, ')')) break;
        if (p_at_char(ps, '(')) p_skip_balanced(ps, '(', ')');
        depth--;
    }
    return name;
}

/* A tag can have distinct immutable and mutable object bridges. Keep both
 * while the record is incomplete and when later pointer aliases omit them. */
static ClangStruct *record_bridge(Parser *ps, ClangStruct *st, DeclAttrs rec, DeclAttrs *outer) {
    if (!rec.objc_bridge.len) return st;
    if (outer) {
        outer->objc_bridge = rec.objc_bridge;
        outer->mutable_bridge = rec.mutable_bridge;
    }
    uint32_t i = (uint32_t)(st - ps->structs);
    if (i >= ps->bridge_cap) {
        TypeBridge *next = ARENA_ALLOC_N(ps->arena, TypeBridge, ps->struct_cap);
        if (ps->bridge_cap) memcpy(next, ps->bridges, ps->bridge_cap * sizeof(*next));
        ps->bridges = next;
        ps->bridge_cap = ps->struct_cap;
    }
    if (rec.mutable_bridge) ps->bridges[i].mutable_object = rec.objc_bridge;
    else ps->bridges[i].object = rec.objc_bridge;
    return st;
}

static void vector_layout(Parser *ps, DeclAttrs a, StrView *swift, uint32_t *size, uint32_t *align) {
    if (!a.vector || !*size) return;
    uint32_t lanes = a.vector_bytes ? a.vector / *size : a.vector;
    if (!lanes || (a.vector_bytes && a.vector % *size)) return;
    uint32_t count = 1;
    while (count < lanes) count *= 2;
    if (*size > UINT32_MAX / count) return;
    *size *= count;
    *align = *size > 16 ? 16 : *size;
    if (lanes > 1 && lanes <= 64 && (lanes == 3 || lanes == count))
        *swift = sv_from_cstr(arena_printf(ps->arena, "SIMD%u<%.*s>", lanes, (int)swift->len, swift->ptr));
}

static ClangStruct *parse_struct_or_union(Parser *ps, bool is_union, DeclAttrs *attrs) {
    DeclAttrs record = {0};
    parse_attributes(ps, &record);

    StrView name = sv_empty();
    if (!p_at_char(ps, '{')) {
        name = p_peek_ident(ps);
        /* Avoid swallowing a trailing declarator if it's followed immediately by `;` or `{` */
        if (name.len) {
            name = p_read_ident(ps);
            parse_attributes(ps, &record);
        }
    }

    if (!p_at_char(ps, '{')) {
        if (!name.len) return NULL;
        uint32_t i = index_get(ps->mod, IDX_STRUCT, name);
        if (i < ps->struct_count) return record_bridge(ps, &ps->structs[i], record, attrs);
        ClangStruct fwd;
        memset(&fwd, 0, sizeof(fwd));
        fwd.name = arena_copy_sv(ps->arena, name);
        fwd.is_union = is_union;
        fwd.is_defined = false;
        fwd.is_refined_for_swift = record.refined;
        fwd.swift_name = decl_swift_name(ps, fwd.name, record.swift_name, record.refined);
        return record_bridge(ps, upsert_struct(ps, fwd), record, attrs);
    }

    if (!name.len) {
        char *an = arena_printf(ps->arena, "__anon_struct_%u", ps->anon_counter++);
        name = sv_from_cstr(an);
    }

    p_match_char(ps, '{');
    uint32_t pack = ps->pack;
    typedef struct Member {
        ClangField field;
        uint32_t aligned;
        bool packed;
    } Member;
    Member *members = NULL;
    uint32_t count = 0, capacity = 0;
    bool valid = true;
    while (ps->p < ps->end && !p_at_char(ps, '}')) {
        if (p_match_char(ps, ';')) continue;
        DeclAttrs common = {0};
        bool fconst = false;
        StrView base = parse_type_spec(ps, &fconst, &common);
        if (!base.len) {
            if (p_at_char(ps, '}')) break;
            skip_to_semi_or_end(ps);
            continue;
        }
        do {
            DeclAttrs a = common;
            int ptrs = parse_pointers(ps, &a);
            bool callback = p_at_char(ps, '(');
            StrView field_name = callback ? parse_callback(ps, &a) : p_read_ident(ps);
            ArrayShape shape = parse_dimensions(ps);
            ClangField f = {0};
            f.name = arena_copy_sv(ps->arena, field_name);
            f.is_array = shape.rank != 0;
            f.array_count = f.is_array ? shape.count : 0;
            if (p_match_char(ps, ':')) {
                f.is_bitfield = true;
                const char *start = ps->p;
                while (ps->p < ps->end && !strchr(",;}", *ps->p)) ps->p++;
                int64_t width = 0;
                if (!eval_integer(ps, trimmed(start, ps->p), &width) || width < 0 || width > 128)
                    valid = false;
                else f.bit_width = (uint32_t)width;
            }
            parse_attributes(ps, &a);
            if (!f.name.len && !f.is_bitfield && !sv_starts_with_cstr(base, "__anon_struct_")) break;
            f.c_type = callback ? sv_from_cstr("void *") : format_c_type_with_ptrs(ps->arena, base, ptrs);
            StrView swift = callback ? sv_from_cstr("OpaquePointer") : c_type_to_swift(ps, base, ptrs, fconst);

            f.nullability = type_nullability(ps, a, base, callback ? 1 : ptrs);
            resolve_type_layout(ps, f.c_type, &f.size, &f.align);
            if (!ptrs && !callback) vector_layout(ps, a, &swift, &f.size, &f.align);
            f.swift_type = array_type(ps, swift, &shape);
            if (shape.count && f.size > UINT32_MAX / shape.count) valid = false;
            else f.size *= shape.count;
            if (f.is_bitfield && f.bit_width > (uint64_t)f.size * 8) valid = false;
            Member m = {f, a.aligned, a.packed};
            PUSH_VEC(ps, members, count, capacity, Member, m);
        } while (p_match_char(ps, ','));
        if (!p_match_char(ps, ';') && !p_at_char(ps, '}')) {
            ps->pp->skipped_errors++;
            skip_to_semi_or_end(ps);
        }
    }
    if (!p_match_char(ps, '}')) valid = false;
    parse_attributes(ps, &record);

    /* Keep a bit cursor so regular fields can occupy unused bytes after a
     * bit-field. An unpacked bit-field cannot straddle its allocation unit. */
    ClangField *fields = NULL;
    uint32_t fcount = 0, fcap = 0, max_align = 1;
    uint64_t bits = 0;
    for (uint32_t i = 0; i < count; i++) {
        Member m = members[i];
        ClangField f = m.field;
        bool packed = record.packed || m.packed;
        uint32_t fa = packed ? 1 : f.align;
        if (m.aligned > fa) fa = m.aligned;
        if (pack && fa > pack) fa = pack;
        if (!fa) fa = 1;
        if (fa > max_align && (!f.is_bitfield || f.name.len || !f.bit_width)) max_align = fa;
        uint64_t start = is_union ? 0 : bits;
        uint64_t width = (uint64_t)f.size * 8;
        if (f.is_bitfield) {
            if (!f.bit_width || (!packed && width && start % width + f.bit_width > width))
                start = align_up(start, (f.align ? f.align : 1) * 8);
            width = f.bit_width;
        } else {
            start = align_up(start, fa * 8);
        }
        if (start + width > bits) bits = start + width;
        f.byte_offset = (uint32_t)(start / 8);
        f.bit_offset = (uint32_t)(start % 8);
        f.align = fa;
        if (f.name.len) {
            PUSH_VEC(ps, fields, fcount, fcap, ClangField, f);
        } else if (!f.is_bitfield) {
            uint32_t j = index_get(ps->mod, IDX_STRUCT, f.c_type);
            if (j >= ps->struct_count) continue;
            const ClangStruct *nested = &ps->structs[j];
            for (uint32_t k = 0; k < nested->field_count; k++) {
                ClangField child = nested->fields[k];
                child.byte_offset += f.byte_offset;
                if (child.align > fa) child.align = fa;
                PUSH_VEC(ps, fields, fcount, fcap, ClangField, child);
            }
        }
    }
    if (record.aligned > max_align) max_align = record.aligned;
    uint64_t total_size = align_up((bits + 7) / 8, max_align);
    if (!valid || total_size > UINT32_MAX) {
        ps->pp->skipped_errors++;
        total_size = 0;
        valid = false;
    }

    ClangStruct st;
    memset(&st, 0, sizeof(st));
    st.name = arena_copy_sv(ps->arena, name);
    st.fields = fields;
    st.field_count = fcount;
    st.size = total_size;
    st.align = max_align;
    st.stride = total_size;
    st.is_union = is_union;
    st.is_refined_for_swift = record.refined;
    st.swift_name = decl_swift_name(ps, st.name, record.swift_name, record.refined);
    st.is_defined = valid;
    return record_bridge(ps, upsert_struct(ps, st), record, attrs);
}

static ClangEnum *parse_enum_body(Parser *ps, StrView name, StrView base_c, bool is_options) {
    if (!p_match_char(ps, '{')) return NULL;
    if (!name.len) {
        name = sv_from_cstr(arena_printf(ps->arena, "__anon_enum_%u", ps->anon_counter++));
    }

    uint32_t esz = 4, eal = 4;
    if (base_c.len > 0) resolve_type_layout(ps, base_c, &esz, &eal);
    StrView base_sw = base_c.len > 0 ? c_type_to_swift(ps, base_c, 0, false) : sv_from_cstr("Int32");

    ClangEnumCase *cases = NULL;
    uint32_t ccount = 0, ccap = 0;
    int64_t next_val = 0;

    while (ps->p < ps->end && !p_at_char(ps, '}')) {
        DeclAttrs attr = {0};
        parse_attributes(ps, &attr);
        StrView cname = p_read_ident(ps);
        if (!cname.len) break;
        parse_attributes(ps, &attr);

        int64_t val = next_val;
        if (p_match_char(ps, '=')) {
            const char *vstart = ps->p;
            int pdepth = 0;
            while (ps->p < ps->end) {
                char ch = *ps->p;
                if (ch == '(') pdepth++;
                else if (ch == ')') pdepth--;
                else if (pdepth == 0 && (ch == ',' || ch == '}')) break;
                ps->p++;
            }
            ConstExprParser cep = {0};
            cep.p = vstart;
            cep.end = ps->p;
            cep.pp = ps->pp;
            cep.enum_cases = cases;
            cep.enum_case_count = ccount;
            cep.decls = ps;
            val = ce_parse_ternary(&cep);
            if (cep.p < cep.end) {
                const char *end = ps->end;
                ps->p = cep.p;
                ps->end = cep.end;
                parse_attributes(ps, &attr);
                ps->p = cep.end;
                ps->end = end;
            }
        }
        next_val = (int64_t)((uint64_t)val + 1);

        ClangEnumCase ec;
        memset(&ec, 0, sizeof(ec));
        ec.name = arena_copy_sv(ps->arena, cname);
        ec.value = val;
        ec.uvalue = (uint64_t)val;
        ec.swift_name = decl_swift_name(ps, ec.name, attr.swift_name, attr.refined);
        ec.is_unsigned = is_options || sv_starts_with_cstr(base_sw, "UInt");
        if (ec.is_unsigned && esz && esz < 8) ec.uvalue &= (UINT64_C(1) << (esz * 8)) - 1;
        ec.value = (int64_t)ec.uvalue;
        ec.raw_value_str = sv_from_cstr(ec.is_unsigned
            ? arena_printf(ps->arena, "%" PRIu64, ec.uvalue)
            : arena_printf(ps->arena, "%" PRId64, val));
        PUSH_VEC(ps, cases, ccount, ccap, ClangEnumCase, ec);

        parse_attributes(ps, NULL);
        p_match_char(ps, ',');
    }
    p_match_char(ps, '}');

    ClangEnum en;
    memset(&en, 0, sizeof(en));
    en.name = arena_copy_sv(ps->arena, name);
    en.c_underlying_type = base_c.len ? arena_copy_sv(ps->arena, base_c) : sv_from_cstr("int32_t");
    en.swift_underlying_type = base_sw;
    en.size = esz;
    en.align = eal;
    en.cases = cases;
    en.case_count = ccount;
    en.is_options = is_options;
    en.is_defined = true;

    return upsert_enum(ps, en);
}

static bool parse_ns_enum_decl(Parser *ps, DeclAttrs a) {
    StrView kw = p_peek_ident(ps);
    bool options = sv_eq_cstr(kw, "NS_OPTIONS") || sv_eq_cstr(kw, "CF_OPTIONS");
    bool error = sv_eq_cstr(kw, "NS_ERROR_ENUM") || sv_eq_cstr(kw, "CF_ERROR_ENUM");
    if (!options && !error && !sv_eq_cstr(kw, "NS_ENUM") && !sv_eq_cstr(kw, "CF_ENUM") &&
        !sv_eq_cstr(kw, "NS_CLOSED_ENUM") && !sv_eq_cstr(kw, "CF_CLOSED_ENUM")) return false;
    p_read_ident(ps);
    StrView args = attribute_argument(ps);
    if (!args.len) return true;
    const char *after = ps->p, *end = ps->end;
    ps->p = args.ptr;
    ps->end = args.ptr + args.len;
    StrView raw = parse_type_spec(ps, NULL, &a);
    StrView name = sv_empty();
    if (p_match_char(ps, ',')) {
        parse_attributes(ps, &a);
        name = p_read_ident(ps);
        parse_attributes(ps, &a);
    }
    if (error) raw = sv_from_cstr(sv_eq_cstr(kw, "CF_ERROR_ENUM") ? "CFIndex" : "NSInteger");
    ps->p = after;
    ps->end = end;
    parse_attributes(ps, &a);
    options |= a.options;
    ClangEnum *en = parse_enum_body(ps, name, raw, options);
    if (!en && name.len) {
        ClangEnum fwd = {.name = arena_copy_sv(ps->arena, name), .c_underlying_type = raw,
                         .swift_underlying_type = c_type_to_swift(ps, raw, 0, false), .is_options = options};
        resolve_type_layout(ps, raw, &fwd.size, &fwd.align);
        en = upsert_enum(ps, fwd);
    }
    parse_attributes(ps, &a);
    if (en && !name.len && !p_at_char(ps, ';')) {
        name = p_read_ident(ps);
        if (name.len) {
            en->name = arena_copy_sv(ps->arena, name);
            index_put(ps->mod, IDX_ENUM, en->name, (uint32_t)(en - ps->enums), 0);
            parse_attributes(ps, &a);
        }
    }
    if (en && name.len) {
        en->is_refined_for_swift |= a.refined;
        if (a.swift_name.len) en->swift_name = a.swift_name;
        en = upsert_enum(ps, *en);
        upsert_typedef(ps, (ClangTypedef){.name = en->name, .c_target = en->name,
            .swift_target = en->swift_name.len ? en->swift_name : en->name,
            .size = en->size, .align = en->align, .swift_name = en->swift_name,
            .is_refined_for_swift = en->is_refined_for_swift});
    }
    p_match_char(ps, ';');
    return true;
}

static ClangParam *parse_param_list(Parser *ps, uint32_t *out_count, bool *out_variadic) {
    *out_count = 0;
    *out_variadic = false;
    if (!p_match_char(ps, '(')) return NULL;

    ClangParam *params = NULL;
    uint32_t pcount = 0, pcap = 0;

    while (ps->p < ps->end && !p_at_char(ps, ')')) {
        DeclAttrs a = {0};
        parse_attributes(ps, &a);
        p_skip_ws(ps);
        if (ps->end - ps->p >= 3 && memcmp(ps->p, "...", 3) == 0) {
            ps->p += 3;
            *out_variadic = true;
            p_match_char(ps, ',');
            continue;
        }
        bool pconst = false;
        StrView base_c = parse_type_spec(ps, &pconst, &a);
        if (!base_c.len) {
            while (ps->p < ps->end && *ps->p != ',' && *ps->p != ')') ps->p++;
            p_match_char(ps, ',');
            continue;
        }
        int ptrs = parse_pointers(ps, &a);

        /* Handle `(void)` => 0 params */
        if (pcount == 0 && ptrs == 0 && sv_eq_cstr(base_c, "void") && p_at_char(ps, ')')) {
            break;
        }

        bool is_fptr = p_at_char(ps, '(');
        StrView pname = is_fptr ? parse_callback(ps, &a) : p_read_ident(ps);
        if (p_at_char(ps, '[')) {
            do p_skip_balanced(ps, '[', ']'); while (p_at_char(ps, '['));
            ptrs++;
        }
        parse_attributes(ps, &a);

        ClangParam cp;
        memset(&cp, 0, sizeof(cp));
        cp.nullability = type_nullability(ps, a, base_c, is_fptr ? 1 : ptrs);
        cp.name = pname.len ? arena_copy_sv(ps->arena, pname) : sv_from_cstr("_");
        if (is_fptr) {
            cp.c_type = sv_from_cstr("void *");
            cp.swift_type = sv_from_cstr("OpaquePointer");
        } else {
            cp.c_type = format_c_type_with_ptrs(ps->arena, base_c, ptrs);
            cp.swift_type = c_type_to_swift(ps, base_c, ptrs, pconst);
        }
        PUSH_VEC(ps, params, pcount, pcap, ClangParam, cp);

        if (!p_match_char(ps, ',')) break;
    }
    p_match_char(ps, ')');
    *out_count = pcount;
    return params;
}

/* ---- Objective-C @interface / @protocol / @property / method parser ---- */

static StrView objc_swift_type(Parser *ps, StrView base, int ptrs, bool is_const) {
    const ClangType *t = lookup_type(ps, base);
    if (ptrs == 1 && !t && sv_starts_with_cstr(base, "NS")) return base;
    return c_type_to_swift(ps, base, ptrs, is_const);
}

/* Limit the type parser to the matched parenthesis pair. A nested block
 * signature must not consume the selector component that follows it. */
static ClangParam parse_objc_type(Parser *ps) {
    ClangParam result = {.c_type = sv_from_cstr("id"), .swift_type = sv_from_cstr("AnyObject")};
    if (!p_at_char(ps, '(')) return result;
    const char *start = ps->p + 1;
    p_skip_balanced(ps, '(', ')');
    const char *after = ps->p, *end = ps->end;
    if (after <= start || after[-1] != ')') return result;
    ps->p = start;
    ps->end = after - 1;
    DeclAttrs a = {0};
    for (;;) {
        parse_attributes(ps, &a);
        StrView modifier = p_peek_ident(ps);
        if (!sv_eq_cstr(modifier, "in") && !sv_eq_cstr(modifier, "out") &&
            !sv_eq_cstr(modifier, "inout") && !sv_eq_cstr(modifier, "oneway") &&
            !sv_eq_cstr(modifier, "bycopy") && !sv_eq_cstr(modifier, "byref")) break;
        p_read_ident(ps);
    }
    bool is_const = false;
    StrView base = parse_type_spec(ps, &is_const, &a);
    int ptrs = parse_pointers(ps, &a);
    if (p_at_char(ps, '(')) {
        parse_callback(ps, &a);
        result.c_type = sv_from_cstr("void *");
        result.swift_type = sv_from_cstr("OpaquePointer");
        ptrs = 1;
    } else if (base.len) {
        result.c_type = format_c_type_with_ptrs(ps->arena, base, ptrs);
        result.swift_type = objc_swift_type(ps, base, ptrs, is_const);
    }
    result.nullability = type_nullability(ps, a, base, ptrs);
    ps->p = after;
    ps->end = end;
    return result;
}

static ClangObjCProperty parse_property(Parser *ps, bool optional, DeclAttrs a) {
    ClangObjCProperty pr = {.is_optional = optional};
    parse_attributes(ps, &a);
    if (p_match_char(ps, '(')) {
        do {
            StrView attr = p_read_ident(ps);
            read_nullability(&a, attr);
            if (sv_eq_cstr(attr, "readonly")) pr.is_readonly = true;
            else if (sv_eq_cstr(attr, "class")) pr.is_class_prop = true;
            else if (sv_eq_cstr(attr, "copy")) pr.is_copy = true;
            else if (sv_eq_cstr(attr, "weak")) pr.is_weak = true;
            else if (sv_eq_cstr(attr, "getter") && p_match_char(ps, '='))
                pr.getter_name = arena_copy_sv(ps->arena, p_read_ident(ps));
            else if (sv_eq_cstr(attr, "setter") && p_match_char(ps, '=')) {
                StrView sn = p_read_ident(ps);
                pr.setter_name = p_match_char(ps, ':')
                    ? sv_from_cstr(arena_printf(ps->arena, "%.*s:", (int)sn.len, sn.ptr))
                    : arena_copy_sv(ps->arena, sn);
            }
        } while (p_match_char(ps, ','));
        p_match_char(ps, ')');
    }
    bool is_const = false;
    StrView base = parse_type_spec(ps, &is_const, &a);
    int ptrs = parse_pointers(ps, &a);
    bool callback = p_at_char(ps, '(');
    StrView name = callback ? parse_callback(ps, &a) : p_read_ident(ps);
    parse_attributes(ps, &a);
    pr.name = arena_copy_sv(ps->arena, name);
    pr.c_type = callback ? sv_from_cstr("void *") : format_c_type_with_ptrs(ps->arena, base, ptrs);
    pr.swift_type = callback ? sv_from_cstr("OpaquePointer") : objc_swift_type(ps, base, ptrs, is_const);
    pr.is_refined_for_swift = a.refined;
    pr.swift_name = decl_swift_name(ps, pr.name, a.swift_name, a.refined);
    pr.nullability = type_nullability(ps, a, base, callback ? 1 : ptrs);
    pr.is_nullable = pr.nullability == CLANG_NULLABLE;
    p_match_char(ps, ';');
    return pr;
}

static StrView refined_selector(Parser *ps, StrView selector) {
    const char *colon = memchr(selector.ptr, ':', selector.len);
    if (!colon) return decl_swift_name(ps, selector, sv_empty(), true);
    StrView first = sv_make(selector.ptr, (uint32_t)(colon - selector.ptr));
    const char *end = selector.ptr + selector.len;
    StrBuf buf;
    sb_init(&buf, selector.len + 16);
    if (sv_starts_with_cstr(first, "initWith") && first.len > 8 &&
        isupper((unsigned char)first.ptr[8])) {
        sb_append_cstr(&buf, "init(__");
        sb_append_char(&buf, (char)tolower((unsigned char)first.ptr[8]));
        sb_append_bytes(&buf, first.ptr + 9, first.len - 9);
        sb_append_char(&buf, ':');
    } else {
        if (!sv_starts_with_cstr(first, "__")) sb_append_cstr(&buf, "__");
        sb_append_bytes(&buf, first.ptr, first.len);
        sb_append_cstr(&buf, "(_:");
    }
    for (const char *q = colon + 1; q < end; q++) {
        if (*q == ':' && q[-1] == ':') sb_append_char(&buf, '_');
        sb_append_char(&buf, *q);
    }
    sb_append_char(&buf, ')');
    StrView name = arena_copy_sv(ps->arena, sv_make(buf.data, (uint32_t)buf.len));
    sb_free(&buf);
    return name;
}

static ClangObjCMethod parse_method(Parser *ps, bool optional, DeclAttrs a) {
    ClangObjCMethod method = {.is_optional = optional, .is_class_method = *ps->p++ == '+'};
    parse_attributes(ps, &a);
    ClangParam ret = parse_objc_type(ps);
    method.c_return_type = ret.c_type;
    method.swift_return_type = ret.swift_type;
    method.return_nullability = ret.nullability;
    StrBuf selector;
    sb_init(&selector, 64);
    uint32_t cap = 0;
    for (;;) {
        const char *save = ps->p;
        StrView part = p_read_ident(ps);
        bool colon = p_match_char(ps, ':');
        if (!colon && method.param_count) {
            ps->p = save;
            break;
        }
        sb_append_bytes(&selector, part.ptr, part.len);
        if (!colon) break;
        sb_append_char(&selector, ':');
        ClangParam arg = parse_objc_type(ps);
        parse_attributes(ps, NULL);
        StrView name = p_read_ident(ps);
        arg.name = name.len ? arena_copy_sv(ps->arena, name) : sv_from_cstr("_");
        PUSH_VEC(ps, method.params, method.param_count, cap, ClangParam, arg);
    }
    if (p_match_char(ps, ',')) {
        p_skip_ws(ps);
        if (ps->end - ps->p >= 3 && !memcmp(ps->p, "...", 3)) {
            method.is_variadic = true;
            ps->p += 3;
        }
    }
    parse_attributes(ps, &a);
    method.selector = arena_copy_sv(ps->arena, sv_make(selector.data, (uint32_t)selector.len));
    method.is_refined_for_swift = a.refined;
    method.swift_name = a.refined && !a.swift_name.len ? refined_selector(ps, method.selector) : a.swift_name;
    sb_free(&selector);
    p_match_char(ps, ';');
    return method;
}

static void register_objc_type(Parser *ps, StrView name, StrView swift, bool proto) {
    const ClangType *old = lookup_type(ps, name);
    if (proto && old && old->kind == CLANG_TYPE_CLASS) return;
    register_type(ps, (ClangType){name, name, swift.len ? swift : name, 8, 8, false,
                                  proto ? CLANG_TYPE_PROTOCOL : CLANG_TYPE_CLASS});
}

static void parse_typedef(Parser *ps, DeclAttrs attrs);
static void parse_global(Parser *ps, DeclAttrs attrs);

static void parse_objc_block(Parser *ps, bool is_protocol, DeclAttrs a) {
    parse_attributes(ps, &a);
    StrView name = arena_copy_sv(ps->arena, p_read_ident(ps));
    if (!name.len) { skip_to_semi_or_end(ps); return; }
    if (is_protocol && (p_at_char(ps, ';') || p_at_char(ps, ','))) {
        do {
            register_objc_type(ps, name, sv_empty(), true);
            if (!p_match_char(ps, ',')) break;
            name = arena_copy_sv(ps->arena, p_read_ident(ps));
        } while (name.len);
        p_match_char(ps, ';');
        return;
    }

    NameKind kind = is_protocol ? IDX_PROTOCOL : IDX_CLASS;
    uint32_t i = index_get(ps->mod, kind, name);
    if (i == UINT32_MAX) {
        i = ps->iface_count;
        ClangObjCInterface fresh = {.name = name, .is_protocol = is_protocol};
        index_put(ps->mod, kind, name, i, 0);
        PUSH_VEC(ps, ps->ifaces, ps->iface_count, ps->iface_cap, ClangObjCInterface, fresh);
        PUSH_VEC(ps, ps->iface_caps, ps->iface_caps_count, ps->iface_caps_cap, ObjCCapacity,
                 ((ObjCCapacity){0}));
    }
    ClangObjCInterface *iface = &ps->ifaces[i];
    ObjCCapacity *caps = &ps->iface_caps[i];
    /* Only a generic parameter list may precede ':' or a category name. */
    if (!is_protocol && p_at_char(ps, '<')) {
        const char *save = ps->p;
        p_skip_balanced(ps, '<', '>');
        if (!p_at_char(ps, ':') && !p_at_char(ps, '(') && !p_at_char(ps, '<')) ps->p = save;
    }
    if (!is_protocol && p_match_char(ps, '(')) {
        StrView category = arena_copy_sv(ps->arena, p_read_ident(ps));
        p_match_char(ps, ')');
        if (!iface->is_defined) iface->category = category;
        PUSH_VEC(ps, iface->categories, iface->category_count, caps->categories, StrView, category);
    } else {
        iface->category = sv_empty();
        if (!is_protocol && p_match_char(ps, ':')) {
            iface->superclass = arena_copy_sv(ps->arena, p_read_ident(ps));
            if (p_at_char(ps, '<')) {
                const char *save = ps->p;
                p_skip_balanced(ps, '<', '>');
                if (!p_at_char(ps, '<') && !memchr(save, '*', (size_t)(ps->p - save))) ps->p = save;
            }
        }
    }
    if (p_match_char(ps, '<')) {
        do {
            StrView proto = p_read_ident(ps);
            if (!proto.len) break;
            bool seen = false;
            for (uint32_t j = 0; j < iface->protocol_count; j++) seen |= sv_eq(iface->protocols[j], proto);
            if (!seen) PUSH_VEC(ps, iface->protocols, iface->protocol_count, caps->protocols, StrView,
                                arena_copy_sv(ps->arena, proto));
        } while (p_match_char(ps, ','));
        p_match_char(ps, '>');
    }
    /* An annotation on the next line can introduce the first member. */
    const char *header_end = ps->p;
    p_skip_ws(ps);
    bool next_line = memchr(header_end, '\n', (size_t)(ps->p - header_end)) != NULL;
    DeclAttrs pending = {0};
    parse_attributes(ps, next_line ? &pending : &a);
    if (next_line && !p_at_char(ps, '-') && !p_at_char(ps, '+') && !p_at_char(ps, '@')) {
        if (pending.swift_name.len) a.swift_name = pending.swift_name;
        a.refined |= pending.refined;
        pending = (DeclAttrs){0};
    }
    iface->is_refined_for_swift |= a.refined;
    if (a.swift_name.len) iface->swift_name = a.swift_name;
    iface->swift_name = decl_swift_name(ps, name, iface->swift_name, iface->is_refined_for_swift);
    iface->is_defined = true;
    register_objc_type(ps, name, iface->swift_name, is_protocol);
    if (!is_protocol && p_at_char(ps, '{')) p_skip_balanced(ps, '{', '}');

    bool optional = false;
    while (ps->p < ps->end) {
        DeclAttrs member = pending;
        pending = (DeclAttrs){0};
        parse_attributes(ps, &member);
        p_skip_ws(ps);
        if (ps->p == ps->end) break;
        if (p_match_char(ps, '@')) {
            StrView kw = p_read_ident(ps);
            if (sv_eq_cstr(kw, "end")) break;
            if (sv_eq_cstr(kw, "optional")) optional = true;
            else if (sv_eq_cstr(kw, "required")) optional = false;
            else if (sv_eq_cstr(kw, "property")) {
                ClangObjCProperty pr = parse_property(ps, optional, member);
                if (pr.name.len) PUSH_VEC(ps, iface->properties, iface->property_count, caps->properties, ClangObjCProperty, pr);
            }
        } else if (*ps->p == '-' || *ps->p == '+') {
            ClangObjCMethod method = parse_method(ps, optional, member);
            if (method.selector.len)
                PUSH_VEC(ps, iface->methods, iface->method_count, caps->methods, ClangObjCMethod, method);
        } else if (p_at_char(ps, '(')) {
            p_skip_balanced(ps, '(', ')');
        } else {
            StrView kw = p_peek_ident(ps);
            if (sv_eq_cstr(kw, "typedef")) {
                p_read_ident(ps);
                parse_attributes(ps, &member);
                if (!parse_ns_enum_decl(ps, member)) parse_typedef(ps, member);
            } else if (parse_ns_enum_decl(ps, member)) {
                continue;
            } else if (sv_eq_cstr(kw, "enum") || sv_eq_cstr(kw, "struct") ||
                       sv_eq_cstr(kw, "union") || sv_eq_cstr(kw, "const")) {
                parse_global(ps, member);
            } else if (p_at_char(ps, '{')) {
                p_skip_balanced(ps, '{', '}');
            } else if (!p_read_ident(ps).len) {
                ps->p++;
            }
        }
    }
}

/* ---- Top-level declaration parser ---- */

static void parse_typedef(Parser *ps, DeclAttrs attrs) {
    bool is_const;
    StrView base = parse_type_spec(ps, &is_const, &attrs);
    if (!base.len) { skip_to_semi_or_end(ps); return; }
    do {
        DeclAttrs a = attrs;
        int ptrs = parse_pointers(ps, &a);
        bool callback = p_at_char(ps, '(');
        StrView alias = callback ? parse_callback(ps, &a) : p_read_ident(ps);
        if (!alias.len) break;
        alias = arena_copy_sv(ps->arena, alias);
        ArrayShape shape = parse_dimensions(ps);
        parse_attributes(ps, &a);
        bool plain = !ptrs && !callback && !shape.rank;
        if (ptrs == 1 && !a.objc_bridge.len) {
            uint32_t si = index_get(ps->mod, IDX_STRUCT, base);
            if (si < ps->bridge_cap) {
                const TypeBridge *b = &ps->bridges[si];
                a.objc_bridge = !is_const && b->mutable_object.len ? b->mutable_object : b->object;
            }
        }
        bool declared_bridge = a.objc_bridge.len != 0;
        if (plain) {
            uint32_t source = index_get(ps->mod, IDX_TYPEDEF, base);
            if (source < ps->typedef_count && !a.objc_bridge.len)
                a.objc_bridge = ps->typedefs[source].objc_bridge;
            uint32_t si = index_get(ps->mod, IDX_STRUCT, base);
            uint32_t ei = index_get(ps->mod, IDX_ENUM, base);
            if (si < ps->struct_count) {
                ClangStruct *st = &ps->structs[si];
                if (sv_starts_with_cstr(base, "__anon_struct_")) st->name = base = alias;
                a.refined |= st->is_refined_for_swift;
                st->is_refined_for_swift = a.refined;
                if (a.swift_name.len) st->swift_name = a.swift_name;
                st->swift_name = decl_swift_name(ps, alias, st->swift_name, a.refined);
                if (!a.swift_name.len) a.swift_name = st->swift_name;
                index_put(ps->mod, IDX_STRUCT, alias, si, 0);
                upsert_struct(ps, *st);
            } else if (ei < ps->enum_count) {
                ClangEnum *en = &ps->enums[ei];
                if (sv_starts_with_cstr(base, "__anon_enum_")) en->name = base = alias;
                en->is_options |= a.options;
                a.refined |= en->is_refined_for_swift;
                en->is_refined_for_swift = a.refined;
                if (a.swift_name.len) en->swift_name = a.swift_name;
                en->swift_name = decl_swift_name(ps, alias, en->swift_name, a.refined);
                a.swift_name = en->swift_name;
                index_put(ps->mod, IDX_ENUM, alias, ei, 0);
                upsert_enum(ps, *en);
            }
        }
        a.swift_name = decl_swift_name(ps, alias, a.swift_name, a.refined);
        ClangTypedef td = {.name = alias, .is_func_ptr = callback, .objc_bridge = a.objc_bridge,
            .is_refined_for_swift = a.refined,
            .swift_name = a.swift_name, .is_typed_enum = a.typed_enum, .is_extensible = a.extensible,
            .array_count = shape.rank ? shape.count : 0, .has_explicit_nullability = a.explicit_nullability,
            .nullability = type_nullability(ps, a, base, callback ? 1 : ptrs)};
        td.c_target = callback ? sv_from_cstr("void *") : format_c_type_with_ptrs(ps->arena, base, ptrs);
        StrView target = callback ? sv_from_cstr("OpaquePointer") : objc_swift_type(ps, base, ptrs, is_const);
        if (declared_bridge && !callback) {
            const ClangType *bridge = lookup_type(ps, a.objc_bridge);
            target = sv_eq_cstr(a.objc_bridge, "id") ? sv_from_cstr("AnyObject") :
                     bridge ? bridge->swift_name : a.objc_bridge;
        }
        resolve_type_layout(ps, td.c_target, &td.size, &td.align);
        if (plain) vector_layout(ps, a, &target, &td.size, &td.align);
        td.swift_target = array_type(ps, target, &shape);
        if (shape.count && td.size > UINT32_MAX / shape.count) {
            ps->pp->skipped_errors++;
            td.size = 0;
        } else td.size *= shape.count;
        if (a.aligned) td.align = a.aligned;
        upsert_typedef(ps, td);
        if (a.typed_enum) {
            ClangEnum en = {.name = alias, .c_underlying_type = td.c_target,
                .swift_underlying_type = td.swift_target, .size = td.size, .align = td.align,
                .is_defined = true, .is_typed_enum = true, .is_extensible = a.extensible,
                .is_refined_for_swift = a.refined,
                .swift_name = a.swift_name};
            upsert_enum(ps, en);
        }
    } while (p_match_char(ps, ','));
    if (!p_match_char(ps, ';')) skip_to_semi_or_end(ps);
}

/* Parse a constant initializer, preserving quoted data, including escaped
 * semicolons and adjacent string literals. */
static StrView read_initializer(Parser *ps) {
    const char *begin = ps->p;
    while (ps->p < ps->end && *ps->p != ';' && *ps->p != ',') {
        char c = *ps->p;
        if (c == '(') p_skip_balanced(ps, '(', ')');
        else if (c == '{') p_skip_balanced(ps, '{', '}');
        else if (c == '"' || c == '\'') {
            ps->p++;
            while (ps->p < ps->end && *ps->p != c) {
                if (*ps->p == '\\' && ps->end - ps->p >= 2) ps->p++;
                ps->p++;
            }
            if (ps->p < ps->end) ps->p++;
        } else ps->p++;
    }
    return trimmed(begin, ps->p);
}

static bool constant_value(Parser *ps, ClangConst *c, StrView value) {
    bool macro = !c->c_type.len;
    while (value.len >= 2 && value.ptr[0] == '(' && value.ptr[value.len - 1] == ')') {
        const char *end = value.ptr + value.len;
        uint32_t depth = 0;
        const char *q = value.ptr;
        do {
            if (*q == '(') depth++;
            else if (*q == ')') depth--;
            q++;
        } while (q < end && depth);
        if (q != end || depth) break;
        value = trimmed(value.ptr + 1, end - 1);
    }
    if (sv_starts_with_cstr(value, "@\"")) value = sv_make(value.ptr + 1, value.len - 1);
    if (value.len >= 2 && value.ptr[0] == '"' && value.ptr[value.len - 1] == '"') {
        c->is_string = true;
        c->value = arena_copy_sv(ps->arena, value);
        if (macro) c->c_type = sv_from_cstr("const char *");
        if (macro || sv_eq_cstr(c->c_type, "char *") || sv_eq_cstr(c->c_type, "char"))
            c->swift_type = sv_from_cstr("String");
        return true;
    }
    if (!value.len) return false;
    int64_t iv;
    if (eval_integer(ps, value, &iv)) {
        bool uns = sv_starts_with_cstr(c->swift_type, "UInt") ||
                   (macro && iv < 0 && (memchr(value.ptr, 'U', value.len) || memchr(value.ptr, 'u', value.len)));
        if (macro) {
            c->c_type = sv_from_cstr(uns ? "uint64_t" : "int64_t");
            c->swift_type = sv_from_cstr(uns ? "UInt" : "Int");
        }
        c->value = sv_from_cstr(uns ? arena_printf(ps->arena, "%" PRIu64, (uint64_t)iv)
                                    : arena_printf(ps->arena, "%" PRId64, iv));
        c->is_float = sv_eq_cstr(c->swift_type, "Double") || sv_eq_cstr(c->swift_type, "Float");
        return true;
    }
    if (isdigit((unsigned char)value.ptr[0]) || strchr("+.-", value.ptr[0])) {
        char *tail;
        strtod(value.ptr, &tail);
        const char *end = value.ptr + value.len;
        if (tail != value.ptr && (tail == end || (tail == end - 1 && strchr("fFlL", *tail)))) {
            bool single = tail != end && (*tail == 'f' || *tail == 'F');
            c->is_float = true;
            c->value = arena_copy_sv(ps->arena, sv_make(value.ptr, (uint32_t)(tail - value.ptr)));
            if (macro) {
                c->c_type = sv_from_cstr(single ? "float" : "double");
                c->swift_type = sv_from_cstr(single ? "Float" : "Double");
            }
            return true;
        }
    }
    return false;
}

static void parse_global(Parser *ps, DeclAttrs attrs) {
    bool is_static = false, is_inline = false, is_extern = false;
    for (;;) {
        parse_attributes(ps, &attrs);
        StrView kw = p_peek_ident(ps);
        if (sv_eq_cstr(kw, "static")) is_static = true;
        else if (sv_eq_cstr(kw, "inline")) is_inline = true;
        else if (sv_eq_cstr(kw, "extern")) is_extern = true;
        else break;
        p_read_ident(ps);
        if (is_extern && p_at_char(ps, '"') && ps->end - ps->p >= 3 && !memcmp(ps->p, "\"C\"", 3)) {
            ps->p += 3;
            if (p_match_char(ps, '{')) return;
        }
    }
    if (p_match_char(ps, '@')) {
        StrView kw = p_read_ident(ps);
        if (sv_eq_cstr(kw, "interface") || sv_eq_cstr(kw, "protocol"))
            parse_objc_block(ps, sv_eq_cstr(kw, "protocol"), attrs);
        else skip_to_semi_or_end(ps);
        return;
    }
    bool is_const;
    StrView base = parse_type_spec(ps, &is_const, &attrs);
    if (!base.len) { skip_to_semi_or_end(ps); return; }
    if (p_match_char(ps, ';')) {
        uint32_t i = index_get(ps->mod, IDX_ENUM, base);
        if (i < ps->enum_count) {
            if (attrs.swift_name.len) ps->enums[i].swift_name = attrs.swift_name;
            ps->enums[i].is_refined_for_swift |= attrs.refined;
            ps->enums[i].is_options |= attrs.options;
            upsert_enum(ps, ps->enums[i]);
        } else if ((i = index_get(ps->mod, IDX_STRUCT, base)) < ps->struct_count) {
            ClangStruct *st = &ps->structs[i];
            st->is_refined_for_swift |= attrs.refined;
            if (attrs.swift_name.len) st->swift_name = attrs.swift_name;
            st->swift_name = decl_swift_name(ps, st->name, st->swift_name, st->is_refined_for_swift);
            upsert_struct(ps, *st);
        }
        return;
    }
    do {
        DeclAttrs a = attrs;
        int ptrs = parse_pointers(ps, &a);
        StrView name = arena_copy_sv(ps->arena, p_read_ident(ps));
        if (!name.len) { skip_to_semi_or_end(ps); return; }
        parse_attributes(ps, &a);
        StrView c_type = format_c_type_with_ptrs(ps->arena, base, ptrs);
        StrView swift = objc_swift_type(ps, base, ptrs, is_const);
        if (p_at_char(ps, '(')) {
            ClangFunc fn = {.name = name, .c_return_type = c_type, .swift_return_type = swift,
                .is_static = is_static, .is_inline = is_inline, .is_extern = is_extern,
                .return_nullability = type_nullability(ps, a, base, ptrs)};
            fn.params = parse_param_list(ps, &fn.param_count, &fn.is_variadic);
            parse_attributes(ps, &a);
            fn.is_refined_for_swift = a.refined;
            fn.swift_name = decl_swift_name(ps, name, a.swift_name, a.refined);
            fn.is_inline |= a.is_inline;
            fn.is_extern |= a.is_extern;
            fn.return_nullability = type_nullability(ps, a, base, ptrs);
            for (uint32_t j = 0; j < fn.param_count && j < 64 && a.nonnull_args; j++) {
                ClangParam *param = &fn.params[j];
                if ((a.nonnull_args & (UINT64_C(1) << j)) && !param->nullability &&
                    pointer_spelling(ps, param->c_type))
                    param->nullability = CLANG_NONNULL;
            }
            fn.mangled_sym = sv_from_cstr(arena_printf(ps->arena, "_%.*s", (int)name.len, name.ptr));
            if (!is_static || ps->cfg->export_static_inline) upsert_func(ps, fn);
            if (p_at_char(ps, '{')) {
                p_skip_balanced(ps, '{', '}');
                return;
            }
        } else {
            bool array = p_at_char(ps, '[');
            while (p_at_char(ps, '[')) p_skip_balanced(ps, '[', ']');
            parse_attributes(ps, &a);
            bool initialized = p_match_char(ps, '=');
            StrView val = initialized ? read_initializer(ps) : sv_empty();
            if (is_const || a.pointer_const) {
                ClangConst c = {.name = name, .c_type = c_type, .swift_type = swift,
                    .is_extern = is_extern || a.is_extern, .is_refined_for_swift = a.refined,
                    .swift_name = decl_swift_name(ps, name, a.swift_name, a.refined),
                    .nullability = type_nullability(ps, a, base, ptrs)};
                if (array && sv_eq_cstr(base, "char")) {
                    c.is_string = true;
                    c.swift_type = sv_from_cstr("String");
                }
                if (initialized && !constant_value(ps, &c, val)) c.value = arena_copy_sv(ps->arena, val);
                upsert_const(ps, c);
            }
        }
    } while (p_match_char(ps, ','));
    if (!p_match_char(ps, ';') && !p_at_char(ps, '@')) skip_to_semi_or_end(ps);
}

static void parse_top_level(Parser *ps) {
    while (ps->p < ps->end) {
        DeclAttrs attrs = {0};
        parse_attributes(ps, &attrs);
        p_skip_ws(ps);
        if (ps->p >= ps->end) break;
        if (p_match_char(ps, ';') || p_match_char(ps, '}')) continue;
        if (p_match_char(ps, '@')) {
            StrView kw = p_read_ident(ps);
            if (sv_eq_cstr(kw, "interface") || sv_eq_cstr(kw, "protocol")) {
                parse_objc_block(ps, sv_eq_cstr(kw, "protocol"), attrs);
            } else if (sv_eq_cstr(kw, "class")) {
                do {
                    StrView name = arena_copy_sv(ps->arena, p_read_ident(ps));
                    if (!name.len) break;
                    if (!lookup_type(ps, name)) register_objc_type(ps, name, sv_empty(), false);
                    if (p_at_char(ps, '<')) p_skip_balanced(ps, '<', '>');
                } while (p_match_char(ps, ','));
                p_match_char(ps, ';');
            } else if (!sv_eq_cstr(kw, "end")) skip_to_semi_or_end(ps);
            continue;
        }
        bool td = sv_eq_cstr(p_peek_ident(ps), "typedef");
        if (td) {
            p_read_ident(ps);
            parse_attributes(ps, &attrs);
        }
        if (parse_ns_enum_decl(ps, attrs)) continue;
        if (td) parse_typedef(ps, attrs);
        else parse_global(ps, attrs);
    }
}

static void export_define_constants(Parser *ps, Preproc *pp) {
    if (!ps->cfg->export_defines) return;
    for (MacroDef *m = pp->macro_list; m; m = m->next_all) {
        if (m->predefined || !m->from_user_header || m->is_func_like || !m->body_len ||
            m->name[0] == '_' || pp_find_macro(pp, m->name, m->name_len) != m) continue;
        StrBuf buf;
        sb_init(&buf, m->body_len + 1);
        m->expanding = true;
        pp_expand_line(pp, m->body, m->body_len, &buf, false);
        m->expanding = false;
        ClangConst c = {0};
        if (constant_value(ps, &c, trimmed(buf.data, buf.data + buf.len))) {
            c.name = arena_copy_sv(ps->arena, sv_make(m->name, (uint32_t)m->name_len));
            upsert_const(ps, c);
        }
        sb_free(&buf);
    }
}

/* ============================================================================
 * Public Importer Entry Points
 * ========================================================================== */

static void finalize_names(Parser *ps) {
    ClangModule *mod = ps->mod;
    for (uint32_t i = 0; i < ps->type_count; i++) {
        ClangType *t = &ps->types[i];
        if (t->kind != CLANG_TYPE_BUILTIN && t->kind != CLANG_TYPE_TYPEDEF)
            index_alias(mod, IDX_TYPE, t->swift_name, i);
    }
    for (uint32_t i = 0; i < ps->struct_count; i++)
        index_alias(mod, IDX_STRUCT, ps->structs[i].swift_name, i);
    for (uint32_t i = 0; i < ps->typedef_count; i++) {
        ClangTypedef *td = &ps->typedefs[i];
        index_alias(mod, IDX_TYPEDEF, td->swift_name, i);
        index_alias(mod, IDX_TYPE, td->swift_name, index_get(mod, IDX_TYPE, td->name));
        const ClangType *target = lookup_type(ps, td->c_target);
        if (!td->size && target && target->size && !td->array_count) {
            td->size = target->size;
            td->align = target->align;
            upsert_typedef(ps, *td);
        }
    }
    for (uint32_t i = 0; i < ps->iface_count; i++) {
        const ClangObjCInterface *iface = &ps->ifaces[i];
        index_alias(mod, iface->is_protocol ? IDX_PROTOCOL : IDX_CLASS, iface->swift_name, i);
    }
    for (uint32_t i = 0; i < ps->func_count; i++) {
        StrView name = ps->funcs[i].swift_name;
        if (!name.len) continue;
        index_alias(mod, IDX_FUNC, name, i);
        const char *paren = memchr(name.ptr, '(', name.len);
        if (paren) index_alias(mod, IDX_FUNC, trimmed(name.ptr, paren), i);
    }
    /* Typed enums acquire their cases from constants declared with the alias.
     * Count first so each case array is allocated exactly once. */
    uint32_t *counts = ARENA_ALLOC_N(ps->arena, uint32_t, ps->enum_count);
    for (uint32_t i = 0; i < ps->const_count; i++) {
        ClangConst *c = &ps->consts[i];
        index_alias(mod, IDX_CONST, c->swift_name, i);
        uint32_t j = index_get(mod, IDX_ENUM, c->c_type);
        if (j < ps->enum_count && ps->enums[j].is_typed_enum) counts[j]++;
    }
    for (uint32_t i = 0; i < ps->enum_count; i++) {
        ClangEnum *en = &ps->enums[i];
        index_alias(mod, IDX_ENUM, en->swift_name, i);
        if (counts[i]) {
            ClangEnumCase *cases = ARENA_ALLOC_N(ps->arena, ClangEnumCase, (size_t)counts[i] + en->case_count);
            if (en->case_count) memcpy(cases, en->cases, en->case_count * sizeof(*cases));
            en->cases = cases;
        }
        for (uint32_t j = 0; j < en->case_count; j++) {
            StrView name = en->cases[j].swift_name;
            if (name.len && index_get(mod, IDX_CASE, name) == UINT32_MAX)
                index_put(mod, IDX_CASE, name, i, j);
        }
    }
    for (uint32_t i = 0; i < ps->const_count; i++) {
        ClangConst *c = &ps->consts[i];
        uint32_t j = index_get(mod, IDX_ENUM, c->c_type);
        if (j >= ps->enum_count || !counts[j]) continue;
        ClangEnum *en = &ps->enums[j];
        uint32_t k = en->case_count++;
        ClangEnumCase *ec = &en->cases[k];
        ec->name = c->name;
        ec->swift_name = c->swift_name;
        ec->raw_value_str = c->value;
        if (c->value.len && !c->is_string) {
            ec->uvalue = strtoull(c->value.ptr, NULL, 0);
            ec->value = (int64_t)ec->uvalue;
            ec->is_unsigned = sv_starts_with_cstr(en->swift_underlying_type, "UInt");
        }
        index_put(mod, IDX_CASE, ec->name, j, k);
        if (ec->swift_name.len) index_put(mod, IDX_CASE, ec->swift_name, j, k);
    }
}

static void finalize_module(Parser *ps, Preproc *pp, double t0) {
    export_define_constants(ps, pp);
    finalize_names(ps);
    ps->mod->types = ps->types;
    ps->mod->type_count = ps->type_count;
    ps->mod->structs = ps->structs;
    ps->mod->struct_count = ps->struct_count;
    ps->mod->enums = ps->enums;
    ps->mod->enum_count = ps->enum_count;
    ps->mod->funcs = ps->funcs;
    ps->mod->func_count = ps->func_count;
    ps->mod->consts = ps->consts;
    ps->mod->const_count = ps->const_count;
    ps->mod->typedefs = ps->typedefs;
    ps->mod->typedef_count = ps->typedef_count;
    ps->mod->interfaces = ps->ifaces;
    ps->mod->interface_count = ps->iface_count;
    ps->mod->stats.headers_parsed = pp->headers_parsed;
    ps->mod->stats.bytes_lexed = pp->bytes_lexed;
    ps->mod->stats.macros_defined = pp->macro_count;
    ps->mod->stats.directives_processed = pp->directives_processed;
    ps->mod->stats.skipped_errors = pp->skipped_errors;
    ps->mod->stats.elapsed_ms = now_ms() - t0;
}

static void parse_preprocessed(ClangModule *mod, Preproc *pp, double t0) {
    Parser ps = {.arena = mod->arena, .mod = mod, .cfg = pp->cfg, .pp = pp,
                 .src = pp->out.data, .p = pp->out.data, .end = pp->out.data + pp->out.len};
    init_builtin_types(&ps);
    parse_top_level(&ps);
    finalize_module(&ps, pp, t0);
    pp_free(pp);
}

ClangModule *clang_import_buffer(Arena *arena, const char *virtual_name,
                                 const char *src, uint32_t len,
                                 const ClangImportConfig *cfg) {
    if (!arena || !src) return NULL;
    double t0 = now_ms();
    ClangImportConfig def;
    if (!cfg) { clang_import_config_init(&def); cfg = &def; }

    ClangModule *mod = ARENA_ALLOC(arena, ClangModule);
    mod->arena = arena;
    mod->name = sv_from_cstr(arena_copy_cstr(arena, cfg->module_name ? cfg->module_name : (virtual_name ? virtual_name : "CModule")));

    Preproc pp;
    pp_init(&pp, arena, cfg);
    pp_define_predefined(&pp);
    pp_process_buffer(&pp, virtual_name, src, len, true);

    parse_preprocessed(mod, &pp, t0);
    return mod;
}

ClangModule *clang_import_header(Arena *arena, const char *header_path,
                                 const ClangImportConfig *cfg) {
    if (!arena || !header_path) return NULL;
    double t0 = now_ms();
    ClangImportConfig def;
    if (!cfg) { clang_import_config_init(&def); cfg = &def; }

    size_t flen = 0;
    char *src = read_entire_file(header_backing(cfg, &header_path), &flen);
    if (!src) {
        ClangModule *err = ARENA_ALLOC(arena, ClangModule);
        err->arena = arena;
        snprintf(err->error_msg, sizeof(err->error_msg), "failed to open header: %s", header_path);
        return err;
    }

    ClangModule *mod = ARENA_ALLOC(arena, ClangModule);
    mod->arena = arena;
    mod->name = sv_from_cstr(arena_copy_cstr(arena, cfg->module_name ? cfg->module_name : "CHeader"));

    Preproc pp;
    pp_init(&pp, arena, cfg);
    pp_define_predefined(&pp);
    pp_process_buffer(&pp, header_path, src, flen, true);
    free(src);

    parse_preprocessed(mod, &pp, t0);
    return mod;
}

static bool clang_text_of(Preproc *pp, ClangText *out) {
    out->text = arena_copy_sv(pp->arena, sv_make(pp->out.data, (uint32_t)pp->out.len));
    ClangMacro *macros = ARENA_ALLOC_N(pp->arena, ClangMacro, pp->macro_count);
    uint32_t left = 0;
    for (const MacroDef *m = pp->macro_list; m; m = m->next_all) {
        if ((m->predefined && !strcmp(m->name, m->body)) || m->is_func_like ||
            pp_find_macro(pp, m->name, m->name_len) != m) continue;
        macros[left++] = (ClangMacro){arena_copy_cstr(pp->arena, m->name), arena_copy_cstr(pp->arena, m->body), m->file};
    }
    for (uint32_t i = 0; i < left / 2; i++) {            /* the list starts with the last one */
        const ClangMacro m = macros[i];
        macros[i] = macros[left - 1 - i];
        macros[left - 1 - i] = m;
    }
    out->macros = macros;
    out->macro_count = left;
    if (pp->include_count) {
        ClangInclude *incs = ARENA_ALLOC_N(pp->arena, ClangInclude, pp->include_count);
        memcpy(incs, pp->includes, pp->include_count * sizeof(*incs));
        out->includes = incs;
        out->include_count = pp->include_count;
    }
    out->trouble = pp->trouble;
    pp_free(pp);
    return true;
}

static bool clang_header_text(Arena *arena, const char *path, const ClangImportConfig *cfg, ClangText *out) {
    size_t size = 0;
    const char *file = header_backing(cfg, &path);
    char *source = read_entire_file(file, &size);
    if (!source) {
        out->trouble = arena_printf(arena, "%s: cannot be read", path);
        return false;
    }
    Preproc pp;
    pp_init(&pp, arena, cfg);
    pp.plain = true;
    pp_define_predefined(&pp);
    char *canon = file == path ? realpath(path, NULL) : NULL;
    pp_process_buffer(&pp, canon ? canon : path, source, size, true);
    free(canon);
    free(source);
    return clang_text_of(&pp, out);
}

/* ---- module.modulemap parser ---- */

/* A module map is parsed before resolving exports. A child may be referenced
 * before its declaration, and excluded headers may follow the umbrella. */
typedef enum MapAction {
    MAP_HEADER, MAP_UMBRELLA, MAP_DIRECTORY, MAP_EXCLUDE, MAP_PRIVATE, MAP_TEXTUAL,
    MAP_LINK, MAP_FRAMEWORK, MAP_EXPORT, MAP_USE
} MapAction;

typedef struct MapItem {
    MapAction action;
    StrView value;
    struct MapItem *next;
} MapItem;

/* A chain of files catches recursive externs, including symlink aliases. */
typedef struct MapFile {
    const struct MapFile *parent;
    const char *base;
    uint64_t device, inode;
    unsigned depth;
} MapFile;

typedef struct MapModule {
    StrView name, full_name, external_path;
    struct MapModule *parent, *next;
    MapItem *items, *last;
    const MapFile *file;
    bool framework, explicit_module, selected, unavailable;
} MapModule;

typedef struct ModuleMap {
    Arena *arena;
    Parser cursor;
    const char *src_start;
    const char *error;
    MapModule *modules, *last, *root;
    const MapFile *file;
    ClangModule *mod;
    Preproc *pp;
    uint32_t lib_cap, framework_cap, import_cap, export_cap;
} ModuleMap;

static bool mm_fail(ModuleMap *map, const char *msg) {
    if (map->error) return false;
    if (map->src_start && map->cursor.p >= map->src_start) {
        uint32_t line = 1;
        for (const char *s = map->src_start; s < map->cursor.p; s++) {
            if (*s == '\n') line++;
        }
        map->error = arena_printf(map->arena, "line %u: %s", line, msg);
    } else {
        map->error = arena_copy_cstr(map->arena, msg);
    }
    return false;
}

static bool mm_keyword(Parser *p, const char *word) {
    if (!sv_eq_cstr(p_peek_ident(p), word)) return false;
    p_read_ident(p);
    return true;
}

static StrView mm_string(Parser *p) {
    if (!p_match_char(p, '"')) return sv_empty();
    const char *start = p->p;
    while (p->p < p->end && *p->p != '"') {
        if (*p->p == '\\' && p->end - p->p > 1) p->p++;
        p->p++;
    }
    if (p->p >= p->end) return sv_empty();
    char *result = arena_alloc(p->arena, (size_t)(p->p - start) + 1, 1);
    size_t n = 0;
    for (const char *q = start; q < p->p; q++) {
        if (*q == '\\' && q + 1 < p->p) q++;
        result[n++] = *q;
    }
    result[n] = 0;
    p->p++;
    return sv_make(result, (uint32_t)n);
}

static StrView mm_name(Parser *p) {
    StrView name = sv_empty();
    do {
        StrView part = p_at_char(p, '"') ? mm_string(p) :
                       p_match_char(p, '*') ? sv_from_cstr("*") : p_read_ident(p);
        if (!part.len) return sv_empty();
        if (!name.len) name = arena_copy_sv(p->arena, part);
        else name = sv_from_cstr(arena_printf(p->arena, "%s.%.*s", name.ptr, (int)part.len, part.ptr));
    } while (p_match_char(p, '.'));
    return name;
}

static void mm_skip_token(Parser *p) {
    if (p_at_char(p, '"')) (void)mm_string(p);
    else if (p_at_char(p, '[')) p_skip_balanced(p, '[', ']');
    else if (p_at_char(p, '{')) p_skip_balanced(p, '{', '}');
    else if (!p_read_ident(p).len && p->p < p->end) p->p++;
}

/* Evaluate language and target features for a Swift import of C/ObjC. */
static bool mm_feature(const ClangImportConfig *cfg, StrView feature) {
    const char *platform = cfg->platform ? cfg->platform : "macos";
    if (sv_eq_cstr(feature, "objc") || sv_eq_cstr(feature, "objc_arc"))
        return cfg->enable_objc;
    if (sv_eq_cstr(feature, "simulator")) return strstr(platform, "simulator") != NULL;
    size_t os_len = strcspn(platform, "-");
    if (sv_eq_cstr(feature, "macosx")) return os_len == 5 && !memcmp(platform, "macos", 5);
    return sv_eq_cstr(feature, "swift") || sv_eq_cstr(feature, "blocks") ||
           sv_eq_cstr(feature, "modules") || sv_eq_cstr(feature, "tls") ||
           sv_eq_cstr(feature, "arm64") || sv_eq_cstr(feature, "aarch64") ||
           sv_eq_cstr(feature, "darwin") ||
           (feature.len == os_len && !memcmp(feature.ptr, platform, os_len));
}

static bool mm_parse_scope(ModuleMap *map, MapModule *parent, unsigned depth) {
    Parser *p = &map->cursor;
    if (depth > 64) return mm_fail(map, "module nesting exceeds limit");
    for (;;) {
        p_skip_ws(p);
        if (p->p == p->end) return !parent || mm_fail(map, "expected '}' to close module");
        if (p_match_char(p, ';')) continue;
        if (p_match_char(p, '}')) return parent != NULL || mm_fail(map, "unexpected '}'");
        bool external = false, explicit_module = false, framework = false;
        for (;;) {
            if (mm_keyword(p, "extern")) external = true;
            else if (mm_keyword(p, "explicit")) explicit_module = true;
            else if (mm_keyword(p, "framework")) framework = true;
            else break;
        }
        if (mm_keyword(p, "module")) {
            StrView name = mm_name(p);
            if (!name.len) return mm_fail(map, "expected module name");
            while (p_at_char(p, '[')) p_skip_balanced(p, '[', ']');
            if (!external && !p_match_char(p, '{')) return mm_fail(map, "expected '{' after module declaration");
            MapModule *m = ARENA_ALLOC(map->arena, MapModule);
            m->parent = parent;
            m->file = map->file;
            m->name = name;
            m->full_name = parent ? sv_from_cstr(arena_printf(map->arena, "%s.%s",
                                             parent->full_name.ptr, name.ptr)) : name;
            m->explicit_module = explicit_module;
            m->framework = framework || (parent && parent->framework);
            if (map->last) map->last->next = m;
            else map->modules = m;
            map->last = m;
            if (external) {
                m->external_path = mm_string(p);
                if (!m->external_path.len) return mm_fail(map, "expected file path string after extern module");
            } else if (!mm_parse_scope(map, m, depth + 1)) return false;
            continue;
        }
        if (!parent || external || explicit_module || framework)
            return mm_fail(map, "expected 'module' declaration");
        if (mm_keyword(p, "requires")) {
            bool first = true;
            do {
                bool negated = p_match_char(p, '!');
                StrView feature = p_read_ident(p);
                if (!feature.len)
                    return mm_fail(map, first ? "expected feature name after 'requires'" : "expected feature name after ',' in 'requires'");
                if (mm_feature(p->cfg, feature) == negated) parent->unavailable = true;
                first = false;
            } while (p_match_char(p, ','));
            continue;
        }
        MapAction action;
        StrView value;
        if (mm_keyword(p, "link")) {
            action = mm_keyword(p, "framework") ? MAP_FRAMEWORK : MAP_LINK;
            value = mm_string(p);
            if (!value.len) return mm_fail(map, "expected library or framework name string after 'link'");
        } else if (mm_keyword(p, "export")) {
            action = MAP_EXPORT;
            value = mm_name(p);
            if (!value.len) return mm_fail(map, "expected module name or '*' after 'export'");
        } else if (mm_keyword(p, "use")) {
            action = MAP_USE;
            value = mm_name(p);
            if (!value.len) return mm_fail(map, "expected module name after 'use'");
        } else if (mm_keyword(p, "umbrella")) {
            action = mm_keyword(p, "header") ? MAP_UMBRELLA : MAP_DIRECTORY;
            value = mm_string(p);
            if (!value.len) return mm_fail(map, "expected path string after 'umbrella'");
        } else {
            bool exclude = false, priv = false, textual = false;
            for (;;) {
                if (mm_keyword(p, "exclude")) exclude = true;
                else if (mm_keyword(p, "private")) priv = true;
                else if (mm_keyword(p, "textual")) textual = true;
                else break;
            }
            bool umbrella = (exclude || priv || textual) && mm_keyword(p, "umbrella");
            if (!mm_keyword(p, "header")) {
                if (exclude || priv || textual || umbrella)
                    return mm_fail(map, "expected 'header' after header modifier");
                mm_skip_token(p);
                continue;
            }
            action = exclude ? MAP_EXCLUDE : priv ? MAP_PRIVATE : textual ? MAP_TEXTUAL : MAP_HEADER;
            value = mm_string(p);
            if (!value.len) return mm_fail(map, "expected header path string after 'header'");
        }
        if (p_at_char(p, '{')) p_skip_balanced(p, '{', '}'); /* size / mtime */
        MapItem *item = ARENA_ALLOC(map->arena, MapItem);
        item->action = action;
        item->value = value;
        if (parent->last) parent->last->next = item;
        else parent->items = item;
        parent->last = item;
    }
}

static MapModule *mm_find(ModuleMap *map, MapModule *parent, StrView name);

static bool mm_is_descendant(const MapModule *node, const MapModule *anc) {
    for (const MapModule *p = node->parent; p; p = p->parent)
        if (p == anc) return true;
    return false;
}

/* Top-level dotted declarations such as `module Foo.Swift` define submodules
 * of `Foo`. Attach them to their enclosing module in the same map so
 * selection, framework header lookup, and header ownership treat them alike. */
static void mm_attach_dotted_parents(ModuleMap *map) {
    bool changed;
    do {
        changed = false;
        MapModule *prev = NULL;
        for (MapModule *m = map->modules; m; ) {
            const char *dot = NULL;
            if (!m->parent) {
                for (uint32_t i = m->full_name.len; i > 0; i--) {
                    if (m->full_name.ptr[i - 1] == '.') { dot = m->full_name.ptr + i - 1; break; }
                }
            }
            MapModule *parent = NULL;
            if (dot) {
                StrView parent_name = sv_make(m->full_name.ptr, (uint32_t)(dot - m->full_name.ptr));
                parent = mm_find(map, NULL, parent_name);
                if (parent == m || (parent && (parent->external_path.len || mm_is_descendant(parent, m))))
                    parent = NULL;
            }
            if (!parent) {
                prev = m;
                m = m->next;
                continue;
            }
            m->parent = parent;
            m->name = sv_make(dot + 1, (uint32_t)((m->full_name.ptr + m->full_name.len) - (dot + 1)));
            m->framework |= parent->framework;
            MapModule *sub_end = m;
            while (sub_end->next && mm_is_descendant(sub_end->next, m)) {
                sub_end = sub_end->next;
                sub_end->framework |= m->framework;
            }
            MapModule *after_parent = parent;
            while (after_parent->next && mm_is_descendant(after_parent->next, parent))
                after_parent = after_parent->next;
            if (after_parent != sub_end) {
                MapModule *after_sub = sub_end->next;
                if (prev) prev->next = after_sub;
                else map->modules = after_sub;
                if (map->last == sub_end) map->last = prev;
                sub_end->next = after_parent->next;
                after_parent->next = m;
                if (!sub_end->next) map->last = sub_end;
            }
            changed = true;
            break;
        }
    } while (changed);
}

static bool mm_parse_file(ModuleMap *map, const char *path) {
    struct stat st;
    /* Framework headers are relative to the logical module map location. */
    const char *backing = external_path(map->cursor.cfg, path);
    if (stat(backing, &st) || !S_ISREG(st.st_mode)) return mm_fail(map, "cannot be read as a regular file");
    if (map->file && map->file->depth >= 32) return mm_fail(map, "extern module nesting exceeds limit");
    for (const MapFile *f = map->file; f; f = f->parent)
        if (f->device == (uint64_t)st.st_dev && f->inode == (uint64_t)st.st_ino)
            return mm_fail(map, "extern module cycle detected");
    size_t len;
    char *src = read_entire_file(backing, &len);
    if (!src) return mm_fail(map, "cannot be read");
    if (len > UINT32_MAX || memchr(src, 0, len)) {
        free(src);
        return mm_fail(map, "file contains invalid binary data");
    }
    char *clean = pp_strip_comments_and_continuations(src, len, &len);
    free(src);
    char *base = path_dirname_malloc(path);
    MapFile *file = ARENA_ALLOC(map->arena, MapFile);
    *file = (MapFile){.parent = map->file, .base = arena_copy_cstr(map->arena, base),
                      .device = (uint64_t)st.st_dev, .inode = (uint64_t)st.st_ino,
                      .depth = map->file ? map->file->depth + 1 : 0};
    map->file = file;
    free(base);
    const char *start = clean;
    if (len >= 3 && (unsigned char)start[0] == 0xEF && (unsigned char)start[1] == 0xBB && (unsigned char)start[2] == 0xBF) {
        start += 3;
        len -= 3;
    }
    map->src_start = start;
    map->cursor.arena = map->arena;
    map->cursor.p = start;
    map->cursor.end = start + len;
    bool ok = mm_parse_scope(map, NULL, 0);
    if (ok && map->modules) mm_attach_dotted_parents(map);
    free(clean);
    map->src_start = NULL;
    map->cursor.p = map->cursor.end = NULL;
    return ok;
}

static MapModule *mm_find(ModuleMap *map, MapModule *parent, StrView name) {
    for (MapModule *m = map->modules; m; m = m->next) {
        if (parent ? m->parent == parent && sv_eq(m->name, name) : sv_eq(m->full_name, name))
            return m;
    }
    return NULL;
}

/* Resolve only requested externs. An external file may define several roots,
 * and a nested extern may spell its definition with the full parent prefix.
 * Graft the matching subtree in place, preserving header bases and order. */
static bool mm_expand(ModuleMap *map, MapModule *m) {
    while (m->external_path.len) {
        ModuleMap tmp = {.arena = map->arena, .file = m->file,
                         .cursor = {.cfg = map->cursor.cfg}};
        char *path = join_path(m->file->base, m->external_path.ptr);
        bool parsed = mm_parse_file(&tmp, path);
        free(path);
        MapModule *src = parsed ? mm_find(&tmp, NULL, m->full_name) : NULL;
        if (!src && parsed) src = mm_find(&tmp, NULL, m->name);
        if (!src || src->parent) {
            m->external_path = sv_empty();
            m->unavailable = true;
            return false;
        }
        m->external_path = src->external_path;
        m->items = src->items;
        m->last = src->last;
        m->file = src->file;
        m->framework |= src->framework;
        m->explicit_module |= src->explicit_module;
        m->unavailable |= src->unavailable;
        MapModule *tail = m, *after = m->next;
        for (MapModule *n = src->next; n && n->parent; n = n->next) {
            if (n->parent == src) n->parent = m;
            if (!sv_eq(src->full_name, m->full_name))
                n->full_name = sv_from_cstr(arena_printf(map->arena, "%s.%s",
                                            n->parent->full_name.ptr, n->name.ptr));
            n->framework |= m->framework;
            tail->next = n;
            tail = n;
        }
        tail->next = after;
        if (!after) map->last = tail;
    }
    return true;
}

static bool mm_available(const MapModule *m) {
    for (; m; m = m->parent) if (m->unavailable) return false;
    return true;
}

static MapModule *mm_resolve(ModuleMap *map, StrView full) {
    /* Expanding a prefix inserts its children immediately after that node. */
    for (MapModule *m = map->modules; m; m = m->next) {
        size_t n = m->full_name.len;
        if (n > full.len || (n < full.len && full.ptr[n] != '.') ||
            memcmp(m->full_name.ptr, full.ptr, n)) continue;
        if (!mm_expand(map, m)) return NULL;
        if (n == full.len) return m;
    }
    return NULL;
}

static MapModule *mm_export_target(ModuleMap *map, MapModule *owner, StrView name) {
    if (name.len > 2 && name.ptr[name.len - 1] == '*' && name.ptr[name.len - 2] == '.')
        name.len -= 2;
    for (MapModule *p = owner; p; p = p->parent) {
        MapModule *m = mm_find(map, p, name);
        if (m) return m;
        if (memchr(name.ptr, '.', name.len)) {
            StrView qualified = sv_from_cstr(arena_printf(map->arena, "%s.%.*s",
                                               p->full_name.ptr, (int)name.len, name.ptr));
            m = mm_resolve(map, qualified);
            if (m) return m;
        }
    }
    return mm_resolve(map, name);
}

static void mm_select(ModuleMap *map, MapModule *root) {
    root->selected = true;
    bool changed;
    do {
        changed = false;
        for (MapModule *m = map->modules; m; m = m->next) {
            if (m->parent && m->parent->selected && !m->explicit_module &&
                !m->selected && !m->unavailable) {
                if (!mm_expand(map, m)) map->pp->skipped_errors++;
                if (!m->explicit_module && !m->unavailable) {
                    m->selected = true;
                    changed = true;
                }
            }
            if (!m->selected) continue;
            for (MapItem *a = m->items; a; a = a->next) {
                if (a->action != MAP_EXPORT || sv_eq_cstr(a->value, "*")) continue;
                MapModule *child = mm_export_target(map, m, a->value);
                if (child && !child->selected && mm_expand(map, child) && mm_available(child)) {
                    child->selected = true;
                    changed = true;
                }
            }
        }
    } while (changed);
}

static void mm_append(ClangModule *mod, StrView **list, uint32_t *n, uint32_t *cap, StrView value) {
    for (uint32_t i = 0; i < *n; i++) if (sv_eq((*list)[i], value)) return;
    PUSH_VEC(mod, *list, *n, *cap, StrView, arena_copy_sv(mod->arena, value));
}

static void mm_links(ModuleMap *map, MapModule *m) {
    ClangModule *mod = map->mod;
    for (MapItem *a = m->items; a; a = a->next) {
        if (a->action == MAP_LINK)
            mm_append(mod, &mod->link_libs, &mod->link_lib_count, &map->lib_cap, a->value);
        if (a->action == MAP_FRAMEWORK)
            mm_append(mod, &mod->link_frameworks, &mod->link_framework_count, &map->framework_cap, a->value);
        if (!m->selected) continue;
        if (a->action == MAP_EXPORT) {
            if (sv_eq_cstr(a->value, "*")) { mod->export_all = true; continue; }
            mm_append(mod, &mod->exports, &mod->export_count, &map->export_cap, a->value);
            if (mm_export_target(map, m, a->value)) continue;
        }
        if (a->action == MAP_USE || a->action == MAP_EXPORT)
            mm_append(mod, &mod->imports, &mod->import_count, &map->import_cap, a->value);
    }
}

static bool mm_excluded(ModuleMap *map, const char *relative) {
    const char *leaf = strrchr(relative, '/');
    leaf = leaf ? leaf + 1 : relative;
    for (MapModule *m = map->modules; m; m = m->next) {
        MapModule *root = m;
        while (root->parent) root = root->parent;
        if (root != map->root && !m->selected) continue;
        for (MapItem *a = m->items; a; a = a->next) {
            if (a->action != MAP_EXCLUDE && a->action != MAP_PRIVATE &&
                a->action != MAP_TEXTUAL &&
                (m->selected || (a->action != MAP_HEADER && a->action != MAP_UMBRELLA))) continue;
            if (sv_eq_cstr(a->value, relative) || sv_eq_cstr(a->value, leaf)) return true;
        }
    }
    return false;
}

static void mm_read_header(ModuleMap *map, const char *path) {
    Preproc *pp = map->pp;
    struct ClangFileCache *cache = pp->cfg ? pp->cfg->file_cache : NULL;
    const char *use_path = path, *file;
    char *canon_owned;
    const char *key = pp_header_key(pp, &use_path, &file, &canon_owned);
    if (!pp_set_contains(pp, key)) {
        size_t len = 0;
        if (cache) {
            const char *clean = cf_file_exists(cache, file) ? cf_read_clean(cache, key, file, &len) : NULL;
            if (clean) {
                pp_set_add(pp, key);
                pp_process_buffer_ex(pp, use_path, clean, len, true, true);
            } else pp->skipped_errors++;
        } else {
            char *src = file_exists(file) ? read_entire_file(file, &len) : NULL;
            if (src) {
                pp_set_add(pp, key);
                pp_process_buffer_ex(pp, use_path, src, len, true, false);
                free(src);
            } else pp->skipped_errors++;
        }
    }
    free(canon_owned);
}

static int cmp_str_off(const void *a, const void *b);

static void mm_walk(ModuleMap *map, const char *dir, const char *rel, unsigned depth) {
    if (depth > 64) { map->pp->skipped_errors++; return; }
    DIR *dp = opendir(dir);
    if (!dp) { map->pp->skipped_errors++; return; }
    const char **names = NULL;
    uint32_t count = 0, cap = 0;
    struct dirent *de;
    while ((de = readdir(dp))) {
        if (de->d_name[0] == '.') continue;
        PUSH_VEC(map, names, count, cap, const char *, arena_copy_cstr(map->arena, de->d_name));
    }
    closedir(dp);
    if (count > 1) qsort(names, count, sizeof(*names), cmp_str_off);
    for (uint32_t i = 0; i < count; i++) {
        const char *name = names[i];
        const char *path = arena_printf(map->arena, "%s/%s", dir, name);
        const char *relative = !strcmp(rel, ".") ? name : arena_printf(map->arena, "%s/%s", rel, name);
        struct stat st;
        if (lstat(path, &st) || mm_excluded(map, relative)) continue;
        if (S_ISDIR(st.st_mode)) mm_walk(map, path, relative, depth + 1);
        else {
            const char *ext = strrchr(name, '.');
            if (ext && (!strcmp(ext, ".h") || !strcmp(ext, ".hpp") || !strcmp(ext, ".hh")) &&
                file_exists(path)) mm_read_header(map, path);
        }
    }
}

static bool mm_is_dir(const char *path) {
    struct stat st;
    return !stat(path, &st) && S_ISDIR(st.st_mode);
}

static const char *mm_header_dir(ModuleMap *map, const MapModule *m) {
    const char *base = m->file->base;
    if (!m->framework) return base;
    const char *slash = strrchr(base, '/');
    const char *dir = slash && !strcmp(slash, "/Modules")
                    ? arena_printf(map->arena, "%.*s/Headers", (int)(slash - base), base)
                    : arena_printf(map->arena, "%s/../Headers", base);
    if (mm_is_dir(dir) || (map->cursor.cfg && map->cursor.cfg->external && slash && !strcmp(slash, "/Modules"))) return dir;
    dir = arena_printf(map->arena, "%s/Headers", base);
    return mm_is_dir(dir) ? dir : base;
}

static char *mm_header_path(ModuleMap *map, const MapModule *m, const char *dir, const char *name) {
    char *path = join_path(dir, name);
    if (dir != m->file->base && !file_exists(external_path(map->cursor.cfg, path)) && !mm_is_dir(path)) {
        free(path);
        path = join_path(m->file->base, name);
    }
    return path;
}

/* An explicit exclusion also applies when the umbrella includes that file
 * transitively. Private and textual headers may still supply dependencies. */
static void mm_exclude_headers(ModuleMap *map, MapModule *m) {
    for (MapItem *a = m->items; a; a = a->next) {
        if (a->action != MAP_EXCLUDE) continue;
        char *path = mm_header_path(map, m, mm_header_dir(map, m), a->value.ptr);
        char *canonical = realpath(external_path(map->cursor.cfg, path), NULL);
        if (canonical) pp_set_add(map->pp, canonical);
        free(canonical);
        free(path);
    }
}

static void mm_import(ModuleMap *map, MapModule *selected) {
    MapModule *root = selected;
    while (root->parent) root = root->parent;
    map->root = root;
    mm_select(map, selected);
    ClangModule *mod = map->mod;
    mod->is_framework = selected->framework;
    mod->name = arena_copy_sv(mod->arena, selected->full_name);
    for (MapModule *m = selected->parent; m; m = m->parent) {
        mm_links(map, m);
        mm_exclude_headers(map, m);
    }
    for (MapModule *m = map->modules; m; m = m->next) {
        if (!m->selected) continue;
        mm_links(map, m);
        mm_exclude_headers(map, m);
    }
    if (root->framework && !mod->link_lib_count && !mod->link_framework_count &&
        strstr(root->file->base, ".framework/"))
        mm_append(mod, &mod->link_frameworks, &mod->link_framework_count,
                  &map->framework_cap, root->name);

    for (MapModule *m = map->modules; m; m = m->next) {
        if (!m->selected) continue;
        const char *dir = mm_header_dir(map, m);
        map->pp->module_dir = dir;
        map->pp->module_name = root->name.ptr;
        for (MapItem *a = m->items; a; a = a->next) {
            if (a->action != MAP_HEADER && a->action != MAP_UMBRELLA &&
                a->action != MAP_DIRECTORY) continue;
            const char *rel = a->value.ptr;
            char *path = mm_header_path(map, m, dir, rel);
            if (a->action == MAP_DIRECTORY) mm_walk(map, path, rel, 0);
            else mm_read_header(map, path);
            free(path);
        }
    }
}

/* 'module *' infers a child from a public header under the umbrella.
 * A direct child import must not pull in its parent's other declarations. */
static MapModule *mm_infer(ModuleMap *map, StrView full) {
    const char *dot = strrchr(full.ptr, '.');
    if (!dot || !dot[1]) return NULL;
    for (const char *q = dot + 1; *q; q++) if (!is_ident_char((unsigned char)*q)) return NULL;
    MapModule *owner = mm_resolve(map, sv_make(full.ptr, (uint32_t)(dot - full.ptr)));
    if (!owner) return NULL;
    MapModule *pattern = mm_find(map, owner, sv_from_cstr("*"));
    if (!pattern) return NULL;
    map->root = owner;
    while (map->root->parent) map->root = map->root->parent;
    const char *dir = mm_header_dir(map, owner);
    const char *rel = arena_printf(map->arena, "%s.h", dot + 1);
    for (MapItem *a = owner->items; a; a = a->next) {
        if (a->action == MAP_DIRECTORY) {
            rel = arena_printf(map->arena, "%s/%s", a->value.ptr, rel);
            break;
        }
        if (a->action == MAP_UMBRELLA) {
            const char *slash = strrchr(a->value.ptr, '/');
            if (slash)
                rel = arena_printf(map->arena, "%.*s/%s", (int)(slash - a->value.ptr),
                                   a->value.ptr, rel);
            break;
        }
    }
    if (mm_excluded(map, rel)) return NULL;
    char *path = mm_header_path(map, owner, dir, rel);
    bool exists = file_exists(external_path(map->cursor.cfg, path));
    free(path);
    if (!exists) return NULL;
    MapModule *child = ARENA_ALLOC(map->arena, MapModule);
    *child = *pattern;
    child->name = arena_copy_sv(map->arena, sv_from_cstr(dot + 1));
    child->full_name = arena_copy_sv(map->arena, full);
    child->next = NULL;
    MapItem *header = ARENA_ALLOC(map->arena, MapItem);
    *header = (MapItem){MAP_HEADER, sv_from_cstr(rel), pattern->items};
    child->items = header;
    map->last->next = child;
    map->last = child;
    return child;
}

static ClangModule *mm_error(Arena *arena, const char *reason, const char *name) {
    ClangModule *mod = ARENA_ALLOC(arena, ClangModule);
    mod->arena = arena;
    snprintf(mod->error_msg, sizeof(mod->error_msg), "%s: %s", reason, name);
    return mod;
}

/* During SDK discovery a generic include map may not own the requested name. */
static ClangModule *import_map(Arena *arena, const char *path, const char *name,
                               const ClangImportConfig *cfg, bool probe) {
    double t0 = now_ms();
    if (!file_exists(external_path(cfg, path)))
        return probe ? NULL : mm_error(arena, "failed to open modulemap", path);
    Arena scratch;
    arena_init(&scratch, 8192);
    Preproc pp;
    ModuleMap map = {.arena = &scratch, .pp = &pp, .cursor = {.cfg = cfg}};
    ClangModule *mod = NULL;
    if (!mm_parse_file(&map, path)) {
        mod = mm_error(arena, "invalid module map", path);
    } else if (!name && !map.modules) {
        if (!probe) mod = mm_error(arena, "module not found", path);
    } else {
        StrView full = name ? sv_from_cstr(name) : map.modules->full_name;
        MapModule *m = mm_resolve(&map, full);
        if (!m && name) m = mm_infer(&map, full);
        if (!m) {
            if (!probe) mod = mm_error(arena, "module not found", full.ptr);
        } else if (!mm_available(m)) {
            mod = mm_error(arena, "module unavailable", full.ptr);
        } else {
            map.mod = mod = ARENA_ALLOC(arena, ClangModule);
            mod->arena = arena;
            pp_init(&pp, arena, cfg);
            pp_define_predefined(&pp);
            mm_import(&map, m);
            parse_preprocessed(mod, &pp, t0);
        }
    }
    arena_free(&scratch);
    return mod;
}

static bool clang_map_text(Arena *arena, const char *path, const char *name, const ClangImportConfig *cfg,
                           ClangText *out) {
    Arena scratch;
    arena_init(&scratch, 8192);
    Preproc pp;
    ModuleMap map = {.arena = &scratch, .pp = &pp, .cursor = {.cfg = cfg}};
    const char *why = NULL;
    MapModule *m = NULL;
    if (!file_exists(external_path(cfg, path))) why = "cannot be read";
    else if (!mm_parse_file(&map, path)) why = map.error ? map.error : "invalid module map syntax";
    else if (!(m = mm_resolve(&map, sv_from_cstr(name)))) why = "does not have the module";
    else if (!mm_available(m)) why = "has the module for other platforms only";
    if (why) {
        out->trouble = arena_printf(arena, "%s: %s", path, why);
    } else {
        map.mod = ARENA_ALLOC(arena, ClangModule);
        map.mod->arena = arena;
        pp_init(&pp, arena, cfg);
        pp.plain = true;
        pp_define_predefined(&pp);
        mm_import(&map, m);
        if (pp.skipped_errors) pp_trouble(&pp, "a part of the module map is not understood", "", 0);
        (void)clang_text_of(&pp, out);
    }
    arena_free(&scratch);
    return !why;
}

/* `out` NULL: only counts. */
static uint32_t mm_owned_headers(ModuleMap *map, Arena *arena, ClangMapHeader *out) {
    uint32_t count = 0;
    for (MapModule *m = map->modules; m; m = m->next) {
        const MapModule *root = m;
        while (root->parent) root = root->parent;
        for (const MapItem *a = m->items; a; a = a->next) {
            const bool header = a->action == MAP_HEADER || a->action == MAP_PRIVATE;
            if (!header && a->action != MAP_UMBRELLA && a->action != MAP_DIRECTORY) continue;
            char *path = mm_header_path(map, m, mm_header_dir(map, m), a->value.ptr);
            char *real = realpath(external_path(map->cursor.cfg, path), NULL);
            free(path);
            if (!real) continue;
            char *slash = a->action == MAP_UMBRELLA ? strrchr(real, '/') : NULL;
            if (slash) *slash = '\0';
            if (out) out[count] = (ClangMapHeader){arena_printf(arena, "%s", real), arena_copy_sv(arena, root->name).ptr, !header};
            count++;
            free(real);
        }
    }
    return count;
}

uint32_t clang_map_headers(Arena *arena, const char *map_path, const ClangImportConfig *cfg, const ClangMapHeader **out,
                           const char **trouble) {
    Arena scratch;
    arena_init(&scratch, 8192);
    ModuleMap map = {.arena = &scratch, .cursor = {.cfg = cfg}};
    uint32_t count = 0;
    *trouble = NULL;
    if (!file_exists(external_path(cfg, map_path))) {
        *trouble = arena_printf(arena, "%s: cannot be read", map_path);
    } else if (!mm_parse_file(&map, map_path)) {
        *trouble = arena_printf(arena, "%s: %s", map_path, map.error ? map.error : "invalid module map syntax");
    } else if ((count = mm_owned_headers(&map, arena, NULL)) != 0) {
        ClangMapHeader *list = ARENA_ALLOC_N(arena, ClangMapHeader, count);
        (void)mm_owned_headers(&map, arena, list);
        *out = list;
    }
    arena_free(&scratch);
    return count;
}

bool clang_import_text(Arena *arena, const char *path, const char *map_module, const ClangImportConfig *cfg,
                       ClangText *out) {
    *out = (ClangText){0};
    return map_module ? clang_map_text(arena, path, map_module, cfg, out) : clang_header_text(arena, path, cfg, out);
}

ClangModule *clang_import_modulemap(Arena *arena, const char *modulemap_path,
                                    const char *module_name, const ClangImportConfig *cfg) {
    if (!arena || !modulemap_path) return NULL;
    ClangImportConfig def;
    if (!cfg) { clang_import_config_init(&def); cfg = &def; }
    return import_map(arena, modulemap_path, module_name, cfg, false);
}

static const char **mm_prepend(Arena *a, const char *first, const char *second,
                               const char *const *paths, uint32_t *count) {
    uint32_t extra = second ? 2 : 1;
    const char **result = ARENA_ALLOC_N(a, const char *, (*count + extra));
    result[0] = first;
    if (second) result[1] = second;
    if (*count) memcpy(result + extra, paths, *count * sizeof(*paths));
    *count += extra;
    return result;
}

ClangModule *clang_import_sdk(Arena *arena, const char *sdk_root, const char *module_name,
                              const ClangImportConfig *cfg) {
    if (!arena || !sdk_root || !*sdk_root || !module_name || !*module_name) return NULL;
    const char *p = module_name;
    for (;;) {
        if (!is_ident_start((unsigned char)*p))
            return mm_error(arena, "invalid module name", module_name);
        while (is_ident_char((unsigned char)*p)) p++;
        if (!*p) break;
        if (*p++ != '.') return mm_error(arena, "invalid module name", module_name);
    }

    ClangImportConfig opts;
    if (cfg) opts = *cfg;
    else clang_import_config_init(&opts);
    if (!cfg || !opts.platform)
        opts.platform = strstr(sdk_root, "Simulator") ? "ios-simulator" : "ios";
    opts.module_name = module_name;
    if (opts.define_count == UINT32_MAX || (opts.define_count && !opts.defines) ||
        opts.include_dir_count == UINT32_MAX || opts.framework_dir_count > UINT32_MAX - 2 ||
        (opts.include_dir_count && !opts.include_dirs) ||
        (opts.framework_dir_count && !opts.framework_dirs)) return NULL;

    Arena scratch;
    arena_init(&scratch, 4096);
    /* Match the SDK's default Swift 5.10 import mode. User defines are
     * processed last so a caller can select a different language version. */
    opts.defines = mm_prepend(&scratch, "__swift__=51000", NULL, opts.defines, &opts.define_count);
    opts.include_dirs = mm_prepend(&scratch,
        arena_printf(&scratch, "%s/usr/include", sdk_root), NULL,
        opts.include_dirs, &opts.include_dir_count);
    opts.framework_dirs = mm_prepend(&scratch,
        arena_printf(&scratch, "%s/System/Library/Frameworks", sdk_root),
        arena_printf(&scratch, "%s/System/Library/SubFrameworks", sdk_root),
        opts.framework_dirs, &opts.framework_dir_count);

    size_t len = strcspn(module_name, ".");
    const char *root = arena_copy_sv(&scratch, sv_make(module_name, (uint32_t)len)).ptr;
    ClangModule *mod = NULL;
    for (uint32_t i = 0; !mod && i < opts.framework_dir_count; i++) {
        const char *dir = opts.framework_dirs[i];
        if (!dir) continue;
        const char *path = arena_printf(&scratch, "%s/%s.framework/Modules/module.modulemap",
                                        dir, root);
        mod = import_map(arena, path, module_name, &opts, true);
    }

    /* The include root usually redirects to per-module maps. Standalone SDK
     * layouts also place a map alongside the headers or under a lowercase name. */
    char *lower = arena_printf(&scratch, "%s", root);
    for (char *q = lower; *q; q++) *q = (char)tolower((unsigned char)*q);
    for (uint32_t i = 0; !mod && i < opts.include_dir_count; i++) {
        const char *dir = opts.include_dirs[i];
        if (!dir) continue;
        const char *path = arena_printf(&scratch, "%s/module.modulemap", dir);
        mod = import_map(arena, path, module_name, &opts, true);
        const char *names[] = {root, lower};
        for (unsigned j = 0; !mod && j < 2; j++) {
            if (j && !strcmp(root, lower)) break;
            path = arena_printf(&scratch, "%s/%s.modulemap", dir, names[j]);
            mod = import_map(arena, path, module_name, &opts, true);
            if (mod) break;
            path = arena_printf(&scratch, "%s/%s/module.modulemap", dir, names[j]);
            mod = import_map(arena, path, module_name, &opts, true);
        }
    }
    arena_free(&scratch);
    return mod ? mod : mm_error(arena, "SDK module not found", module_name);
}

/* ============================================================================
 * RMOD1 .rapidmod Exporter (deterministic, mmap-loadable)
 * ========================================================================== */

static int cmp_str_off(const void *a, const void *b) {
    const char *sa = *(const char *const *)a;
    const char *sb = *(const char *const *)b;
    return strcmp(sa ? sa : "", sb ? sb : "");
}

static int cmp_struct_spec(const void *a, const void *b) {
    return cmp_str_off(&((const RModStructSpec *)a)->name, &((const RModStructSpec *)b)->name);
}

static int cmp_enum_spec(const void *a, const void *b) {
    return cmp_str_off(&((const RModEnumSpec *)a)->name, &((const RModEnumSpec *)b)->name);
}

static int cmp_func_spec(const void *a, const void *b) {
    return cmp_str_off(&((const RModFuncSpec *)a)->name, &((const RModFuncSpec *)b)->name);
}

static int cmp_const_spec(const void *a, const void *b) {
    return cmp_str_off(&((const RModConstSpec *)a)->name, &((const RModConstSpec *)b)->name);
}

static const char *export_name(Arena *arena, StrView original, StrView swift) {
    StrView name = swift.len ? swift : original;
    return arena_copy_bytes(arena, name.ptr, name.len);
}

static const char *export_type(Arena *arena, StrView type, ClangNullability nullability) {
    if (nullability == CLANG_NULLABLE && type.len && type.ptr[type.len - 1] != '?')
        return arena_printf(arena, "%.*s?", (int)type.len, type.ptr);
    return arena_copy_bytes(arena, type.ptr, type.len);
}

/* Keep C symbols and runtime selectors intact while splitting a Swift
 * signature into the base name and external argument labels. */
static const char *export_signature(Arena *a, RModFuncSpec *dst, StrView fallback, StrView swift,
                                    const ClangParam *params, uint32_t count) {
    StrView name = swift.len ? swift : fallback;
    const char *labels = swift.len ? memchr(swift.ptr, '(', swift.len) : NULL;
    const char *end = name.ptr + name.len;
    if (labels) name = trimmed(name.ptr, labels++);
    RModParamSpec *out = count ? ARENA_ALLOC_N(a, RModParamSpec, count) : NULL;
    for (uint32_t i = 0; i < count; i++) {
        out[i].label = "_";
        if (labels && labels < end) {
            const char *colon = memchr(labels, ':', (size_t)(end - labels));
            if (colon) {
                StrView label = trimmed(labels, colon);
                out[i].label = arena_copy_bytes(a, label.ptr, label.len);
                labels = colon + 1;
            }
        }
        out[i].name = arena_copy_bytes(a, params[i].name.ptr, params[i].name.len);
        out[i].type = export_type(a, params[i].swift_type, params[i].nullability);
    }
    dst->params = out;
    dst->param_count = count;
    return arena_copy_bytes(a, name.ptr, name.len);
}

int clang_import_write_rapidmod(const ClangModule *mod, const char *out_path,
                                const char *platform, const char *minos) {
    if (!mod || !out_path) return -1;

    Arena a;
    arena_init(&a, 64 * 1024);

    /* Count total structs (C structs + ObjC interfaces/protocols) */
    uint32_t nstructs = 0;
    for (uint32_t i = 0; i < mod->struct_count; i++) {
        if (mod->structs[i].name.len > 0 && mod->structs[i].is_defined) nstructs++;
    }
    nstructs += mod->interface_count;

    RModStructSpec *sspecs = nstructs ? ARENA_ALLOC_N(&a, RModStructSpec, nstructs) : NULL;
    uint32_t si = 0;
    for (uint32_t i = 0; i < mod->struct_count; i++) {
        const ClangStruct *st = &mod->structs[i];
        if (!st->name.len || !st->is_defined) continue;
        RModStructSpec *dst = &sspecs[si++];
        dst->name = export_name(&a, st->name, st->swift_name);
        dst->size = st->size;
        dst->align = st->align ? st->align : 1;
        dst->stride = st->stride;
        dst->flags = st->is_union ? 1u : 0u;
        dst->vwt_sym = "";
        dst->nominal_sym = "";
        dst->metadata_sym = "";
        dst->conformances = "";
        if (st->field_count > 0) {
            RModFieldSpec *fs = ARENA_ALLOC_N(&a, RModFieldSpec, st->field_count);
            for (uint32_t j = 0; j < st->field_count; j++) {
                const ClangField *cf = &st->fields[j];
                fs[j].name = arena_copy_bytes(&a, cf->name.ptr, cf->name.len);
                fs[j].type = export_type(&a, cf->swift_type, cf->nullability);
                fs[j].byte_offset = cf->byte_offset;
                fs[j].size = cf->size;
                fs[j].align = cf->align ? cf->align : 1;
                fs[j].is_let = false;
            }
            dst->fields = fs;
            dst->field_count = st->field_count;
        }
    }
    for (uint32_t i = 0; i < mod->interface_count; i++) {
        const ClangObjCInterface *ifc = &mod->interfaces[i];
        RModStructSpec *dst = &sspecs[si++];
        dst->name = export_name(&a, ifc->name, ifc->swift_name);
        dst->size = 8;
        dst->align = 8;
        dst->stride = 8;
        dst->flags = ifc->is_protocol ? 4u : 2u; /* 2=objc class, 4=objc protocol */
        dst->vwt_sym = "";
        dst->nominal_sym = ifc->superclass.len ? arena_copy_bytes(&a, ifc->superclass.ptr, ifc->superclass.len) : "";
        dst->metadata_sym = ifc->is_protocol ? "" : arena_printf(&a, "_OBJC_CLASS_$_%.*s", (int)ifc->name.len, ifc->name.ptr);
        StrBuf conf;
        sb_init(&conf, 64);
        for (uint32_t p = 0; p < ifc->protocol_count; p++) {
            if (p) sb_append_char(&conf, ',');
            sb_append_bytes(&conf, ifc->protocols[p].ptr, ifc->protocols[p].len);
        }
        dst->conformances = arena_copy_bytes(&a, conf.data, conf.len);
        sb_free(&conf);
        if (ifc->property_count > 0) {
            RModFieldSpec *fs = ARENA_ALLOC_N(&a, RModFieldSpec, ifc->property_count);
            for (uint32_t j = 0; j < ifc->property_count; j++) {
                const ClangObjCProperty *pr = &ifc->properties[j];
                fs[j].name = export_name(&a, pr->name, pr->swift_name);
                fs[j].type = export_type(&a, pr->swift_type, pr->nullability);
                fs[j].byte_offset = j * 8u;
                fs[j].size = 8;
                fs[j].align = 8;
                fs[j].is_let = pr->is_readonly;
            }
            dst->fields = fs;
            dst->field_count = ifc->property_count;
        }
    }
    if (si > 1) qsort(sspecs, si, sizeof(*sspecs), cmp_struct_spec);

    /* Enums */
    uint32_t nenums = mod->enum_count;
    RModEnumSpec *especs = nenums ? ARENA_ALLOC_N(&a, RModEnumSpec, nenums) : NULL;
    for (uint32_t i = 0; i < nenums; i++) {
        const ClangEnum *en = &mod->enums[i];
        RModEnumSpec *de = &especs[i];
        de->name = export_name(&a, en->name, en->swift_name);
        de->raw_type = arena_copy_bytes(&a, en->swift_underlying_type.ptr, en->swift_underlying_type.len);
        de->size = en->size ? en->size : 4;
        de->align = en->align ? en->align : 4;
        de->stride = de->size;
        de->tag_kind = RMOD_TAG_NO_PAYLOAD;
        de->tag_size = de->size;
        de->num_empty_cases = en->case_count;
        de->flags = RMOD_ENUM_FLAG_HAS_RAW_TYPE;
        de->vwt_sym = "";
        de->nominal_sym = "";
        de->metadata_sym = "";
        de->conformances = en->is_options ? "OptionSet" : "RawRepresentable";
        if (en->case_count > 0) {
            RModEnumCaseSpec *cs = ARENA_ALLOC_N(&a, RModEnumCaseSpec, en->case_count);
            for (uint32_t j = 0; j < en->case_count; j++) {
                const ClangEnumCase *ec = &en->cases[j];
                cs[j].name = export_name(&a, ec->name, ec->swift_name);
                cs[j].payload_type = "";
                cs[j].raw_value = arena_copy_bytes(&a, ec->raw_value_str.ptr, ec->raw_value_str.len);
                cs[j].tag = (uint32_t)ec->uvalue;
                cs[j].has_payload = false;
                cs[j].payload_size = 0;
            }
            de->cases = cs;
            de->case_count = en->case_count;
        }
    }
    if (nenums > 1) qsort(especs, nenums, sizeof(*especs), cmp_enum_spec);

    /* Functions (C funcs + ObjC method selectors) */
    uint32_t nfuncs = mod->func_count;
    for (uint32_t i = 0; i < mod->interface_count; i++) nfuncs += mod->interfaces[i].method_count;
    RModFuncSpec *fspecs = nfuncs ? ARENA_ALLOC_N(&a, RModFuncSpec, nfuncs) : NULL;
    uint32_t fi = 0;
    for (uint32_t i = 0; i < mod->func_count; i++) {
        const ClangFunc *fn = &mod->funcs[i];
        RModFuncSpec *df = &fspecs[fi++];
        df->name = export_signature(&a, df, fn->name, fn->swift_name, fn->params, fn->param_count);
        df->return_type = export_type(&a, fn->swift_return_type, fn->return_nullability);
        df->mangled_sym = arena_copy_bytes(&a, fn->mangled_sym.ptr, fn->mangled_sym.len);
        df->flags = fn->is_static ? RMOD_FUNC_STATIC : 0u;
    }
    for (uint32_t i = 0; i < mod->interface_count; i++) {
        const ClangObjCInterface *ifc = &mod->interfaces[i];
        for (uint32_t m = 0; m < ifc->method_count; m++) {
            const ClangObjCMethod *om = &ifc->methods[m];
            RModFuncSpec *df = &fspecs[fi++];
            const char *method = export_signature(&a, df, om->selector, om->swift_name, om->params, om->param_count);
            StrView owner = ifc->swift_name.len ? ifc->swift_name : ifc->name;
            df->name = arena_printf(&a, "%c%.*s.%s", om->is_class_method ? '+' : '-',
                                    (int)owner.len, owner.ptr, method);
            df->return_type = export_type(&a, om->swift_return_type, om->return_nullability);
            df->mangled_sym = arena_copy_bytes(&a, om->selector.ptr, om->selector.len);
            df->flags = om->is_class_method ? RMOD_FUNC_STATIC : 0u;
        }
    }
    if (fi > 1) qsort(fspecs, fi, sizeof(*fspecs), cmp_func_spec);

    /* Constants */
    uint32_t nconsts = mod->const_count;
    RModConstSpec *cspecs = nconsts ? ARENA_ALLOC_N(&a, RModConstSpec, nconsts) : NULL;
    for (uint32_t i = 0; i < nconsts; i++) {
        const ClangConst *cc = &mod->consts[i];
        cspecs[i].name = export_name(&a, cc->name, cc->swift_name);
        cspecs[i].type = export_type(&a, cc->swift_type, cc->nullability);
        cspecs[i].value = arena_copy_bytes(&a, cc->value.ptr, cc->value.len);
        cspecs[i].mangled_sym = cc->is_extern
            ? arena_printf(&a, "_%.*s", (int)cc->name.len, cc->name.ptr) : "";
        cspecs[i].flags = cc->is_string ? 1u : (cc->is_float ? 2u : 0u);
    }
    if (nconsts > 1) qsort(cspecs, nconsts, sizeof(*cspecs), cmp_const_spec);

    RModSpec spec;
    memset(&spec, 0, sizeof(spec));
    spec.module_name = arena_copy_bytes(&a, mod->name.ptr, mod->name.len);
    spec.platform = platform ? platform : "macos";
    spec.minos = minos ? minos : "17.0";
    if (mod->import_count) {
        const char **imports = ARENA_ALLOC_N(&a, const char *, mod->import_count);
        for (uint32_t i = 0; i < mod->import_count; i++)
            imports[i] = arena_copy_bytes(&a, mod->imports[i].ptr, mod->imports[i].len);
        spec.imports = imports;
        spec.import_count = mod->import_count;
    }
    spec.structs = sspecs;
    spec.struct_count = si;
    spec.enums = especs;
    spec.enum_count = nenums;
    spec.funcs = fspecs;
    spec.func_count = fi;
    spec.consts = cspecs;
    spec.const_count = nconsts;

    int rc = rmod_write(out_path, &spec);
    arena_free(&a);
    return rc;
}
