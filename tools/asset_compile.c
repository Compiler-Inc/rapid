#define _POSIX_C_SOURCE 200809L
#ifdef __APPLE__
#define _DARWIN_C_SOURCE        /* O_NOFOLLOW and NAME_MAX, which it hides otherwise */
#endif
#include "asset_compile.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

/*
 * Every input becomes a tree of Nodes in one arena, and one writer turns a tree
 * into bplist00. The writer reproduces the platform converter byte for byte, so
 * two of its habits show up here: dictionaries come out in the bucket order of
 * its hash table, and which equal leaves share an object depends on how the
 * source parser represented them. String catalogs instead follow the build
 * system, which sorts every dictionary.
 */

#define MAX_DEPTH 512
#define INPUT_LIMIT ((size_t)UINT32_MAX - 64)
#define NO_OFFSET SIZE_MAX
#define COUNT(array) (sizeof(array) / sizeof((array)[0]))

typedef struct Chunk {
    struct Chunk *next;
    size_t size, used;
} Chunk;

/* Strings are UTF-8, except that a lone surrogate from old-style text or a
 * binary plist is kept as its three-byte form. Pairs are always joined, so
 * equal bytes and equal UTF-16 mean the same thing. */
typedef struct Sym {
    const uint8_t *bytes;
    struct Sym *altered;        /* XML: what this raw text turns into, when that differs */
    struct Sym *same;           /* the Sym that stands for all equal text, once known */
    uint32_t size, units;
    uint64_t hash;              /* the reference's string hash, once `hashed` */
    uint32_t epoch, object;     /* writer: number + 1 in the current output */
    const void *owner;          /* sorted output: the key that is its first use, if any */
    uint32_t stamp, index;      /* duplicate detection within one dictionary */
    uint32_t language;          /* catalog language index + 1 */
    uint32_t mark;              /* taken as a variable name, when a current stamp */
    bool ascii, hashed;
} Sym;

typedef enum {
    N_NULL, N_STRING, N_INT, N_WIDE /* 16 bytes in the input */, N_REAL, N_FLOAT, N_BOOL, N_DATE, N_DATA, N_UID,
    N_ARRAY, N_DICT, N_LINK
} Kind;

enum {
    F_SHARED = 1,               /* equal strings may use one object */
    F_PRIVATE = 2,              /* a real that never shares */
    F_NEGATIVE = 4,
    F_ORDERED = 8,
    F_BLANK = 16                /* an empty string of the second kind, see json_string */
};

typedef struct Node {
    uint8_t kind, flags;
    uint32_t extra;             /* JSON: source offset, or members before deduplication */
    union {
        Sym *string;
        uint64_t integer;
        double real;
        uint32_t link;
        struct { const uint8_t *bytes; size_t size; } data;
        struct { struct Node *items; size_t count; } list;  /* a dictionary holds 2 * count */
    } as;
} Node;

typedef struct {
    AcError error;
    size_t offset;
    const uint8_t *text;
    size_t length;
} Failure;

typedef struct {
    uint64_t hash;
    Sym *sym;
} Slot;

typedef struct {
    const uint8_t *bytes;
    size_t size;
} Slice;

typedef struct {
    Chunk *chunks;
    Failure failure;
    const uint8_t *text;
    size_t length, at;
    bool surrogates;            /* the text was UTF-16 and holds lone surrogates */
    size_t first_surrogate;     /* where the first one is */
    bool strict;                /* catalog JSON rather than what the converter reads */
    Slot *slots;
    size_t slot_count, sym_count;
    Node *stack;
    size_t depth, stack_cap;
    uint8_t *scratch;
    size_t scratch_size, scratch_cap;
    uint8_t *order;
    size_t order_cap;
    uint32_t stamp, epoch;
    Slice *recent;              /* the converter's cache of JSON string literals */
    const uint8_t *file;        /* binary input */
    uint64_t file_table;
    size_t file_used;
    unsigned offset_size, ref_size;
    Node *objects;
    uint32_t *object_refs;
    uint32_t *aliases;          /* first object at the same offset, when some share one */
    uint32_t object_count;
} Ctx;

/* MEMORY AND ERRORS */

static bool fail(Ctx *c, AcStatus status, size_t offset, const char *format, ...)
    __attribute__((format(printf, 4, 5)));

static bool fail(Ctx *c, AcStatus status, size_t offset, const char *format, ...) {
    if (c->failure.error.status == AC_ERR_MEMORY) return false;
    c->failure.error.status = status;
    c->failure.offset = offset;
    c->failure.text = c->text;
    c->failure.length = c->length;
    va_list args;
    va_start(args, format);
    vsnprintf(c->failure.error.message, sizeof c->failure.error.message, format, args);
    va_end(args);
    return false;
}

static bool no_memory(Ctx *c) {
    return fail(c, AC_ERR_MEMORY, NO_OFFSET, "out of memory");
}

static bool failed(const Ctx *c) { return c->failure.error.status != AC_OK; }

/* Old-style text recovers from some errors, but never from this one. */
static bool recover(Ctx *c) {
    if (c->failure.error.status == AC_ERR_MEMORY) return false;
    c->failure.error.status = AC_OK;
    return true;
}

static bool set_error(AcError *err, AcStatus status, const char *format, ...)
    __attribute__((format(printf, 3, 4)));

static bool set_error(AcError *err, AcStatus status, const char *format, ...) {
    if (!err) return false;
    memset(err, 0, sizeof *err);
    err->status = status;
    va_list args;
    va_start(args, format);
    vsnprintf(err->message, sizeof err->message, format, args);
    va_end(args);
    return false;
}

static void report(const Ctx *c, AcError *err) {
    if (!err) return;
    const Failure *f = &c->failure;
    *err = f->error;
    err->line = err->column = 0;
    if (f->offset == NO_OFFSET || !f->text) return;
    size_t end = f->offset < f->length ? f->offset : f->length, start = 0;
    uint32_t line = 1;
    for (size_t i = 0; i < end; i++) {
        if (f->text[i] != '\n' && f->text[i] != '\r') continue;
        if (f->text[i] == '\r' && i + 1 < f->length && f->text[i + 1] == '\n') {
            if (i + 1 >= end) break;
            i++;
        }
        line++;
        start = i + 1;
    }
    err->line = line;
    err->column = (uint32_t)(end - start) + 1;
}

static bool grow(void **buffer, size_t *cap, size_t size, size_t need) {
    if (need <= *cap) return true;
    size_t n = *cap ? *cap : 16;
    while (n < need) {
        if (n > SIZE_MAX / 2) return false;
        n *= 2;
    }
    if (n > SIZE_MAX / size) return false;
    void *p = realloc(*buffer, n * size);
    if (!p) return false;
    *buffer = p;
    *cap = n;
    return true;
}

static void *arena(Ctx *c, size_t size) {
    if (size > SIZE_MAX / 2) {
        no_memory(c);
        return NULL;
    }
    size = (size + 7) & ~(size_t)7;
    Chunk *k = c->chunks;
    if (!k || k->size - k->used < size) {
        size_t n = k ? k->size : 8192;
        if (n < (size_t)4 << 20) n *= 2;
        if (n < size) n = size;
        k = malloc(sizeof *k + n);
        if (!k) {
            no_memory(c);
            return NULL;
        }
        k->next = c->chunks;
        k->size = n;
        k->used = 0;
        c->chunks = k;
    }
    void *p = (uint8_t *)(k + 1) + k->used;
    k->used += size;
    return p;
}

/* Give back the unused tail of the most recent allocation. */
static void arena_trim(Ctx *c, const void *p, size_t used) {
    c->chunks->used = (size_t)((const uint8_t *)p - (const uint8_t *)(c->chunks + 1)) +
                      ((used + 7) & ~(size_t)7);
}

static void ctx_free(Ctx *c) {
    while (c->chunks) {
        Chunk *next = c->chunks->next;
        free(c->chunks);
        c->chunks = next;
    }
    free(c->slots);
    free(c->stack);
    free(c->scratch);
    free(c->order);
}

static bool push(Ctx *c, const Node *n) {
    if (c->depth == c->stack_cap &&
        !grow((void **)&c->stack, &c->stack_cap, sizeof *c->stack, c->depth + 1))
        return no_memory(c);
    c->stack[c->depth++] = *n;
    return true;
}

static bool scratch(Ctx *c, const void *bytes, size_t size) {
    if (!size) return true;
    if (size > SIZE_MAX - c->scratch_size ||
        !grow((void **)&c->scratch, &c->scratch_cap, 1, c->scratch_size + size))
        return no_memory(c);
    memcpy(c->scratch + c->scratch_size, bytes, size);
    c->scratch_size += size;
    return true;
}

/* STRINGS */

static size_t encode_utf8(uint32_t v, uint8_t out[4]) {
    if (v < 0x80) {
        out[0] = (uint8_t)v;
        return 1;
    }
    if (v < 0x800) {
        out[0] = (uint8_t)(0xc0 | v >> 6);
        out[1] = (uint8_t)(0x80 | (v & 0x3f));
        return 2;
    }
    if (v < 0x10000) {
        out[0] = (uint8_t)(0xe0 | v >> 12);
        out[1] = (uint8_t)(0x80 | (v >> 6 & 0x3f));
        out[2] = (uint8_t)(0x80 | (v & 0x3f));
        return 3;
    }
    out[0] = (uint8_t)(0xf0 | v >> 18);
    out[1] = (uint8_t)(0x80 | (v >> 12 & 0x3f));
    out[2] = (uint8_t)(0x80 | (v >> 6 & 0x3f));
    out[3] = (uint8_t)(0x80 | (v & 0x3f));
    return 4;
}

static bool scratch_scalar(Ctx *c, uint32_t v) {
    uint8_t b[4];
    return scratch(c, b, encode_utf8(v, b));
}

/* Decode text that utf8_valid has accepted. */
static uint32_t next_scalar(const uint8_t **p) {
    const uint8_t *s = *p;
    if (s[0] < 0x80) {
        *p += 1;
        return s[0];
    }
    if (s[0] < 0xe0) {
        *p += 2;
        return (s[0] & 0x1fu) << 6 | (s[1] & 0x3fu);
    }
    if (s[0] < 0xf0) {
        *p += 3;
        return (s[0] & 0xfu) << 12 | (s[1] & 0x3fu) << 6 | (s[2] & 0x3fu);
    }
    *p += 4;
    return (s[0] & 7u) << 18 | (s[1] & 0x3fu) << 12 | (s[2] & 0x3fu) << 6 | (s[3] & 0x3fu);
}

/* Offset of the first malformed byte, or n. */
static size_t utf8_valid(const uint8_t *p, size_t n, bool surrogates, bool *ascii) {
    size_t i = 0;
    *ascii = true;
    while (i < n) {
        uint64_t word;
        while (n - i >= 8 && (memcpy(&word, p + i, 8), !(word & 0x8080808080808080u))) i += 8;
        while (i < n && p[i] < 0x80) i++;
        if (i == n) break;
        *ascii = false;
        unsigned lead = p[i];
        size_t len = lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
        if (lead < 0xc2 || lead > 0xf4 || n - i < len) return i;
        for (size_t k = 1; k < len; k++)
            if ((p[i + k] & 0xc0) != 0x80) return i;
        unsigned second = p[i + 1];
        if ((lead == 0xe0 && second < 0xa0) || (lead == 0xf0 && second < 0x90) ||
            (lead == 0xf4 && second > 0x8f) || (lead == 0xed && second > 0x9f && !surrogates))
            return i;
        i += len;
    }
    return n;
}

static uint32_t count_units(const uint8_t *p, size_t n) {
    uint32_t units = 0;
    for (size_t i = 0; i < n; i++) units += ((p[i] & 0xc0) != 0x80) + (p[i] >= 0xf0);
    return units;
}

static Sym *new_sym(Ctx *c, const uint8_t *bytes, size_t size, bool ascii) {
    if (size > INPUT_LIMIT) {
        fail(c, AC_ERR_LIMIT, NO_OFFSET, "string is too long");
        return NULL;
    }
    Sym *s = arena(c, sizeof *s);
    if (!s) return NULL;
    memset(s, 0, sizeof *s);
    s->bytes = bytes;
    s->size = (uint32_t)size;
    s->ascii = ascii;
    s->units = ascii ? s->size : count_units(bytes, size);
    return s;
}

static uint64_t mix(uint64_t h) {
    h *= 0x9e3779b97f4a7c15u;
    return h ^ h >> 32;
}

/* One Sym per distinct text. The hash is salted with an address so that input
 * cannot be built to collide; no output depends on it. */
static Sym *intern(Ctx *c, const uint8_t *bytes, size_t size, bool ascii) {
    if (c->sym_count * 4 >= c->slot_count * 3) {
        size_t n = c->slot_count ? c->slot_count * 2 : 256;
        Slot *slots = calloc(n, sizeof *slots);
        if (!slots) {
            no_memory(c);
            return NULL;
        }
        for (size_t i = 0; i < c->slot_count; i++) {
            if (!c->slots[i].sym) continue;
            size_t p = c->slots[i].hash & (n - 1);
            while (slots[p].sym) p = (p + 1) & (n - 1);
            slots[p] = c->slots[i];
        }
        free(c->slots);
        c->slots = slots;
        c->slot_count = n;
    }
    uint64_t h = mix((uint64_t)(uintptr_t)c ^ size), word;
    size_t i = 0;
    for (; size - i >= 8; i += 8) {
        memcpy(&word, bytes + i, 8);
        h = mix(h ^ word);
    }
    if (i < size) {
        word = 0;
        memcpy(&word, bytes + i, size - i);
        h = mix(h ^ word);
    }
    h = mix(h);
    size_t p = h & (c->slot_count - 1);
    for (; c->slots[p].sym; p = (p + 1) & (c->slot_count - 1)) {
        Sym *s = c->slots[p].sym;
        if (c->slots[p].hash == h && s->size == size && !memcmp(s->bytes, bytes, size)) return s;
    }
    Sym *s = new_sym(c, bytes, size, ascii);
    if (!s) return NULL;
    c->slots[p] = (Slot){h, s};
    c->sym_count++;
    return s;
}

/* Move scratch[base..] into the arena. */
static const uint8_t *scratch_take(Ctx *c, size_t base, size_t *size) {
    *size = c->scratch_size - base;
    uint8_t *p = arena(c, *size ? *size : 1);
    if (p && *size) memcpy(p, c->scratch + base, *size);
    c->scratch_size = base;
    return p;
}

/* Check finished text. The reference's decoder turns a stray byte A9 into
 * U+FFFD, alone among malformed input. Returns the offset of an error, or the
 * original size. */
static size_t repair_text(Ctx *c, Slice *text, bool surrogates, bool *ascii) {
    const uint8_t *p = text->bytes;
    size_t n = text->size, base = c->scratch_size, from = 0, at = utf8_valid(p, n, surrogates, ascii);
    if (at == n || p[at] != 0xa9) return at;
    while (at < n && p[at] == 0xa9) {
        if (!scratch(c, p + from, at - from) || !scratch(c, "\xef\xbf\xbd", 3)) return at;
        from = at + 1;
        at = from + utf8_valid(p + from, n - from, surrogates, ascii);
    }
    *ascii = false;
    if (at < n || !scratch(c, p + from, n - from)) {
        c->scratch_size = base;
        return at < n ? at : 0;
    }
    text->bytes = scratch_take(c, base, &text->size);
    return text->bytes ? n : 0;
}

static Node string_node(Sym *s, uint8_t flags) {
    return (Node){.kind = N_STRING, .flags = flags, .as.string = s};
}

static bool is_text(const Sym *s, const char *text) {
    size_t n = strlen(text);
    return s->size == n && !memcmp(s->bytes, text, n);
}

/* The reference hashes UTF-16 units: all of them up to 96, else three windows. */
static uint64_t string_hash(Sym *s) {
    if (s->hashed) return s->hash;
    uint16_t u[96];
    uint32_t n = s->units, middle = n / 2 - 16, tail = n - 32;
    const uint8_t *p = s->bytes, *end = p + s->size;
    if (n <= 96) {
        for (uint32_t i = 0; p < end;) {
            uint32_t v = next_scalar(&p);
            if (v > 0xffff) {
                u[i++] = (uint16_t)(0xd7c0 + (v >> 10));
                v = 0xdc00 | (v & 0x3ff);
            }
            u[i++] = (uint16_t)v;
        }
    } else if (s->ascii) {
        for (uint32_t i = 0; i < 32; i++) {
            u[i] = p[i];
            u[32 + i] = p[middle + i];
            u[64 + i] = p[tail + i];
        }
    } else {
        for (uint32_t i = 0; p < end;) {
            uint32_t v = next_scalar(&p);
            uint16_t pair[2] = {(uint16_t)v, 0};
            unsigned count = 1;
            if (v > 0xffff) {
                pair[0] = (uint16_t)(0xd7c0 + (v >> 10));
                pair[1] = (uint16_t)(0xdc00 | (v & 0x3ff));
                count = 2;
            }
            for (unsigned k = 0; k < count; k++, i++) {
                if (i < 32) u[i] = pair[k];
                else if (i >= middle && i < middle + 32) u[32 + i - middle] = pair[k];
                else if (i >= tail) u[64 + i - tail] = pair[k];
            }
        }
    }
    uint32_t used = n < 96 ? n : 96, i = 0;
    uint64_t h = n;
    for (; i + 4 <= used; i += 4)
        h = h * 67503105u + (uint32_t)(u[i] * 16974593u + u[i + 1] * 66049u + u[i + 2] * 257u) + u[i + 3];
    for (; i < used; i++) h = h * 257u + u[i];
    s->hash = h + (h << (n & 31));
    s->hashed = true;
    return s->hash;
}

static Sym *key_sym(const Ctx *c, const Node *key) {
    return key->kind == N_LINK ? c->objects[key->as.link].as.string : key->as.string;
}

/* CANONICAL EQUIVALENCE (Unicode 15.0, without the compatibility ideographs) */

/* First and second character and what they compose to, in that order. */
static const uint32_t compositions[][3] = {
    {0x3c, 0x338, 0x226e}, {0x3d, 0x338, 0x2260}, {0x3e, 0x338, 0x226f}, {0x41, 0x300, 0xc0}, {0x41, 0x301, 0xc1},
    {0x41, 0x302, 0xc2}, {0x41, 0x303, 0xc3}, {0x41, 0x304, 0x100}, {0x41, 0x306, 0x102}, {0x41, 0x307, 0x226},
    {0x41, 0x308, 0xc4}, {0x41, 0x309, 0x1ea2}, {0x41, 0x30a, 0xc5}, {0x41, 0x30c, 0x1cd}, {0x41, 0x30f, 0x200},
    {0x41, 0x311, 0x202}, {0x41, 0x323, 0x1ea0}, {0x41, 0x325, 0x1e00}, {0x41, 0x328, 0x104}, {0x42, 0x307, 0x1e02},
    {0x42, 0x323, 0x1e04}, {0x42, 0x331, 0x1e06}, {0x43, 0x301, 0x106}, {0x43, 0x302, 0x108}, {0x43, 0x307, 0x10a},
    {0x43, 0x30c, 0x10c}, {0x43, 0x327, 0xc7}, {0x44, 0x307, 0x1e0a}, {0x44, 0x30c, 0x10e}, {0x44, 0x323, 0x1e0c},
    {0x44, 0x327, 0x1e10}, {0x44, 0x32d, 0x1e12}, {0x44, 0x331, 0x1e0e}, {0x45, 0x300, 0xc8}, {0x45, 0x301, 0xc9},
    {0x45, 0x302, 0xca}, {0x45, 0x303, 0x1ebc}, {0x45, 0x304, 0x112}, {0x45, 0x306, 0x114}, {0x45, 0x307, 0x116},
    {0x45, 0x308, 0xcb}, {0x45, 0x309, 0x1eba}, {0x45, 0x30c, 0x11a}, {0x45, 0x30f, 0x204}, {0x45, 0x311, 0x206},
    {0x45, 0x323, 0x1eb8}, {0x45, 0x327, 0x228}, {0x45, 0x328, 0x118}, {0x45, 0x32d, 0x1e18}, {0x45, 0x330, 0x1e1a},
    {0x46, 0x307, 0x1e1e}, {0x47, 0x301, 0x1f4}, {0x47, 0x302, 0x11c}, {0x47, 0x304, 0x1e20}, {0x47, 0x306, 0x11e},
    {0x47, 0x307, 0x120}, {0x47, 0x30c, 0x1e6}, {0x47, 0x327, 0x122}, {0x48, 0x302, 0x124}, {0x48, 0x307, 0x1e22},
    {0x48, 0x308, 0x1e26}, {0x48, 0x30c, 0x21e}, {0x48, 0x323, 0x1e24}, {0x48, 0x327, 0x1e28},
    {0x48, 0x32e, 0x1e2a}, {0x49, 0x300, 0xcc}, {0x49, 0x301, 0xcd}, {0x49, 0x302, 0xce}, {0x49, 0x303, 0x128},
    {0x49, 0x304, 0x12a}, {0x49, 0x306, 0x12c}, {0x49, 0x307, 0x130}, {0x49, 0x308, 0xcf}, {0x49, 0x309, 0x1ec8},
    {0x49, 0x30c, 0x1cf}, {0x49, 0x30f, 0x208}, {0x49, 0x311, 0x20a}, {0x49, 0x323, 0x1eca}, {0x49, 0x328, 0x12e},
    {0x49, 0x330, 0x1e2c}, {0x4a, 0x302, 0x134}, {0x4b, 0x301, 0x1e30}, {0x4b, 0x30c, 0x1e8}, {0x4b, 0x323, 0x1e32},
    {0x4b, 0x327, 0x136}, {0x4b, 0x331, 0x1e34}, {0x4c, 0x301, 0x139}, {0x4c, 0x30c, 0x13d}, {0x4c, 0x323, 0x1e36},
    {0x4c, 0x327, 0x13b}, {0x4c, 0x32d, 0x1e3c}, {0x4c, 0x331, 0x1e3a}, {0x4d, 0x301, 0x1e3e},
    {0x4d, 0x307, 0x1e40}, {0x4d, 0x323, 0x1e42}, {0x4e, 0x300, 0x1f8}, {0x4e, 0x301, 0x143}, {0x4e, 0x303, 0xd1},
    {0x4e, 0x307, 0x1e44}, {0x4e, 0x30c, 0x147}, {0x4e, 0x323, 0x1e46}, {0x4e, 0x327, 0x145}, {0x4e, 0x32d, 0x1e4a},
    {0x4e, 0x331, 0x1e48}, {0x4f, 0x300, 0xd2}, {0x4f, 0x301, 0xd3}, {0x4f, 0x302, 0xd4}, {0x4f, 0x303, 0xd5},
    {0x4f, 0x304, 0x14c}, {0x4f, 0x306, 0x14e}, {0x4f, 0x307, 0x22e}, {0x4f, 0x308, 0xd6}, {0x4f, 0x309, 0x1ece},
    {0x4f, 0x30b, 0x150}, {0x4f, 0x30c, 0x1d1}, {0x4f, 0x30f, 0x20c}, {0x4f, 0x311, 0x20e}, {0x4f, 0x31b, 0x1a0},
    {0x4f, 0x323, 0x1ecc}, {0x4f, 0x328, 0x1ea}, {0x50, 0x301, 0x1e54}, {0x50, 0x307, 0x1e56}, {0x52, 0x301, 0x154},
    {0x52, 0x307, 0x1e58}, {0x52, 0x30c, 0x158}, {0x52, 0x30f, 0x210}, {0x52, 0x311, 0x212}, {0x52, 0x323, 0x1e5a},
    {0x52, 0x327, 0x156}, {0x52, 0x331, 0x1e5e}, {0x53, 0x301, 0x15a}, {0x53, 0x302, 0x15c}, {0x53, 0x307, 0x1e60},
    {0x53, 0x30c, 0x160}, {0x53, 0x323, 0x1e62}, {0x53, 0x326, 0x218}, {0x53, 0x327, 0x15e}, {0x54, 0x307, 0x1e6a},
    {0x54, 0x30c, 0x164}, {0x54, 0x323, 0x1e6c}, {0x54, 0x326, 0x21a}, {0x54, 0x327, 0x162}, {0x54, 0x32d, 0x1e70},
    {0x54, 0x331, 0x1e6e}, {0x55, 0x300, 0xd9}, {0x55, 0x301, 0xda}, {0x55, 0x302, 0xdb}, {0x55, 0x303, 0x168},
    {0x55, 0x304, 0x16a}, {0x55, 0x306, 0x16c}, {0x55, 0x308, 0xdc}, {0x55, 0x309, 0x1ee6}, {0x55, 0x30a, 0x16e},
    {0x55, 0x30b, 0x170}, {0x55, 0x30c, 0x1d3}, {0x55, 0x30f, 0x214}, {0x55, 0x311, 0x216}, {0x55, 0x31b, 0x1af},
    {0x55, 0x323, 0x1ee4}, {0x55, 0x324, 0x1e72}, {0x55, 0x328, 0x172}, {0x55, 0x32d, 0x1e76},
    {0x55, 0x330, 0x1e74}, {0x56, 0x303, 0x1e7c}, {0x56, 0x323, 0x1e7e}, {0x57, 0x300, 0x1e80},
    {0x57, 0x301, 0x1e82}, {0x57, 0x302, 0x174}, {0x57, 0x307, 0x1e86}, {0x57, 0x308, 0x1e84},
    {0x57, 0x323, 0x1e88}, {0x58, 0x307, 0x1e8a}, {0x58, 0x308, 0x1e8c}, {0x59, 0x300, 0x1ef2}, {0x59, 0x301, 0xdd},
    {0x59, 0x302, 0x176}, {0x59, 0x303, 0x1ef8}, {0x59, 0x304, 0x232}, {0x59, 0x307, 0x1e8e}, {0x59, 0x308, 0x178},
    {0x59, 0x309, 0x1ef6}, {0x59, 0x323, 0x1ef4}, {0x5a, 0x301, 0x179}, {0x5a, 0x302, 0x1e90}, {0x5a, 0x307, 0x17b},
    {0x5a, 0x30c, 0x17d}, {0x5a, 0x323, 0x1e92}, {0x5a, 0x331, 0x1e94}, {0x61, 0x300, 0xe0}, {0x61, 0x301, 0xe1},
    {0x61, 0x302, 0xe2}, {0x61, 0x303, 0xe3}, {0x61, 0x304, 0x101}, {0x61, 0x306, 0x103}, {0x61, 0x307, 0x227},
    {0x61, 0x308, 0xe4}, {0x61, 0x309, 0x1ea3}, {0x61, 0x30a, 0xe5}, {0x61, 0x30c, 0x1ce}, {0x61, 0x30f, 0x201},
    {0x61, 0x311, 0x203}, {0x61, 0x323, 0x1ea1}, {0x61, 0x325, 0x1e01}, {0x61, 0x328, 0x105}, {0x62, 0x307, 0x1e03},
    {0x62, 0x323, 0x1e05}, {0x62, 0x331, 0x1e07}, {0x63, 0x301, 0x107}, {0x63, 0x302, 0x109}, {0x63, 0x307, 0x10b},
    {0x63, 0x30c, 0x10d}, {0x63, 0x327, 0xe7}, {0x64, 0x307, 0x1e0b}, {0x64, 0x30c, 0x10f}, {0x64, 0x323, 0x1e0d},
    {0x64, 0x327, 0x1e11}, {0x64, 0x32d, 0x1e13}, {0x64, 0x331, 0x1e0f}, {0x65, 0x300, 0xe8}, {0x65, 0x301, 0xe9},
    {0x65, 0x302, 0xea}, {0x65, 0x303, 0x1ebd}, {0x65, 0x304, 0x113}, {0x65, 0x306, 0x115}, {0x65, 0x307, 0x117},
    {0x65, 0x308, 0xeb}, {0x65, 0x309, 0x1ebb}, {0x65, 0x30c, 0x11b}, {0x65, 0x30f, 0x205}, {0x65, 0x311, 0x207},
    {0x65, 0x323, 0x1eb9}, {0x65, 0x327, 0x229}, {0x65, 0x328, 0x119}, {0x65, 0x32d, 0x1e19}, {0x65, 0x330, 0x1e1b},
    {0x66, 0x307, 0x1e1f}, {0x67, 0x301, 0x1f5}, {0x67, 0x302, 0x11d}, {0x67, 0x304, 0x1e21}, {0x67, 0x306, 0x11f},
    {0x67, 0x307, 0x121}, {0x67, 0x30c, 0x1e7}, {0x67, 0x327, 0x123}, {0x68, 0x302, 0x125}, {0x68, 0x307, 0x1e23},
    {0x68, 0x308, 0x1e27}, {0x68, 0x30c, 0x21f}, {0x68, 0x323, 0x1e25}, {0x68, 0x327, 0x1e29},
    {0x68, 0x32e, 0x1e2b}, {0x68, 0x331, 0x1e96}, {0x69, 0x300, 0xec}, {0x69, 0x301, 0xed}, {0x69, 0x302, 0xee},
    {0x69, 0x303, 0x129}, {0x69, 0x304, 0x12b}, {0x69, 0x306, 0x12d}, {0x69, 0x308, 0xef}, {0x69, 0x309, 0x1ec9},
    {0x69, 0x30c, 0x1d0}, {0x69, 0x30f, 0x209}, {0x69, 0x311, 0x20b}, {0x69, 0x323, 0x1ecb}, {0x69, 0x328, 0x12f},
    {0x69, 0x330, 0x1e2d}, {0x6a, 0x302, 0x135}, {0x6a, 0x30c, 0x1f0}, {0x6b, 0x301, 0x1e31}, {0x6b, 0x30c, 0x1e9},
    {0x6b, 0x323, 0x1e33}, {0x6b, 0x327, 0x137}, {0x6b, 0x331, 0x1e35}, {0x6c, 0x301, 0x13a}, {0x6c, 0x30c, 0x13e},
    {0x6c, 0x323, 0x1e37}, {0x6c, 0x327, 0x13c}, {0x6c, 0x32d, 0x1e3d}, {0x6c, 0x331, 0x1e3b},
    {0x6d, 0x301, 0x1e3f}, {0x6d, 0x307, 0x1e41}, {0x6d, 0x323, 0x1e43}, {0x6e, 0x300, 0x1f9}, {0x6e, 0x301, 0x144},
    {0x6e, 0x303, 0xf1}, {0x6e, 0x307, 0x1e45}, {0x6e, 0x30c, 0x148}, {0x6e, 0x323, 0x1e47}, {0x6e, 0x327, 0x146},
    {0x6e, 0x32d, 0x1e4b}, {0x6e, 0x331, 0x1e49}, {0x6f, 0x300, 0xf2}, {0x6f, 0x301, 0xf3}, {0x6f, 0x302, 0xf4},
    {0x6f, 0x303, 0xf5}, {0x6f, 0x304, 0x14d}, {0x6f, 0x306, 0x14f}, {0x6f, 0x307, 0x22f}, {0x6f, 0x308, 0xf6},
    {0x6f, 0x309, 0x1ecf}, {0x6f, 0x30b, 0x151}, {0x6f, 0x30c, 0x1d2}, {0x6f, 0x30f, 0x20d}, {0x6f, 0x311, 0x20f},
    {0x6f, 0x31b, 0x1a1}, {0x6f, 0x323, 0x1ecd}, {0x6f, 0x328, 0x1eb}, {0x70, 0x301, 0x1e55}, {0x70, 0x307, 0x1e57},
    {0x72, 0x301, 0x155}, {0x72, 0x307, 0x1e59}, {0x72, 0x30c, 0x159}, {0x72, 0x30f, 0x211}, {0x72, 0x311, 0x213},
    {0x72, 0x323, 0x1e5b}, {0x72, 0x327, 0x157}, {0x72, 0x331, 0x1e5f}, {0x73, 0x301, 0x15b}, {0x73, 0x302, 0x15d},
    {0x73, 0x307, 0x1e61}, {0x73, 0x30c, 0x161}, {0x73, 0x323, 0x1e63}, {0x73, 0x326, 0x219}, {0x73, 0x327, 0x15f},
    {0x74, 0x307, 0x1e6b}, {0x74, 0x308, 0x1e97}, {0x74, 0x30c, 0x165}, {0x74, 0x323, 0x1e6d}, {0x74, 0x326, 0x21b},
    {0x74, 0x327, 0x163}, {0x74, 0x32d, 0x1e71}, {0x74, 0x331, 0x1e6f}, {0x75, 0x300, 0xf9}, {0x75, 0x301, 0xfa},
    {0x75, 0x302, 0xfb}, {0x75, 0x303, 0x169}, {0x75, 0x304, 0x16b}, {0x75, 0x306, 0x16d}, {0x75, 0x308, 0xfc},
    {0x75, 0x309, 0x1ee7}, {0x75, 0x30a, 0x16f}, {0x75, 0x30b, 0x171}, {0x75, 0x30c, 0x1d4}, {0x75, 0x30f, 0x215},
    {0x75, 0x311, 0x217}, {0x75, 0x31b, 0x1b0}, {0x75, 0x323, 0x1ee5}, {0x75, 0x324, 0x1e73}, {0x75, 0x328, 0x173},
    {0x75, 0x32d, 0x1e77}, {0x75, 0x330, 0x1e75}, {0x76, 0x303, 0x1e7d}, {0x76, 0x323, 0x1e7f},
    {0x77, 0x300, 0x1e81}, {0x77, 0x301, 0x1e83}, {0x77, 0x302, 0x175}, {0x77, 0x307, 0x1e87},
    {0x77, 0x308, 0x1e85}, {0x77, 0x30a, 0x1e98}, {0x77, 0x323, 0x1e89}, {0x78, 0x307, 0x1e8b},
    {0x78, 0x308, 0x1e8d}, {0x79, 0x300, 0x1ef3}, {0x79, 0x301, 0xfd}, {0x79, 0x302, 0x177}, {0x79, 0x303, 0x1ef9},
    {0x79, 0x304, 0x233}, {0x79, 0x307, 0x1e8f}, {0x79, 0x308, 0xff}, {0x79, 0x309, 0x1ef7}, {0x79, 0x30a, 0x1e99},
    {0x79, 0x323, 0x1ef5}, {0x7a, 0x301, 0x17a}, {0x7a, 0x302, 0x1e91}, {0x7a, 0x307, 0x17c}, {0x7a, 0x30c, 0x17e},
    {0x7a, 0x323, 0x1e93}, {0x7a, 0x331, 0x1e95}, {0xa8, 0x300, 0x1fed}, {0xa8, 0x301, 0x385},
    {0xa8, 0x342, 0x1fc1}, {0xc2, 0x300, 0x1ea6}, {0xc2, 0x301, 0x1ea4}, {0xc2, 0x303, 0x1eaa},
    {0xc2, 0x309, 0x1ea8}, {0xc4, 0x304, 0x1de}, {0xc5, 0x301, 0x1fa}, {0xc6, 0x301, 0x1fc}, {0xc6, 0x304, 0x1e2},
    {0xc7, 0x301, 0x1e08}, {0xca, 0x300, 0x1ec0}, {0xca, 0x301, 0x1ebe}, {0xca, 0x303, 0x1ec4},
    {0xca, 0x309, 0x1ec2}, {0xcf, 0x301, 0x1e2e}, {0xd4, 0x300, 0x1ed2}, {0xd4, 0x301, 0x1ed0},
    {0xd4, 0x303, 0x1ed6}, {0xd4, 0x309, 0x1ed4}, {0xd5, 0x301, 0x1e4c}, {0xd5, 0x304, 0x22c},
    {0xd5, 0x308, 0x1e4e}, {0xd6, 0x304, 0x22a}, {0xd8, 0x301, 0x1fe}, {0xdc, 0x300, 0x1db}, {0xdc, 0x301, 0x1d7},
    {0xdc, 0x304, 0x1d5}, {0xdc, 0x30c, 0x1d9}, {0xe2, 0x300, 0x1ea7}, {0xe2, 0x301, 0x1ea5}, {0xe2, 0x303, 0x1eab},
    {0xe2, 0x309, 0x1ea9}, {0xe4, 0x304, 0x1df}, {0xe5, 0x301, 0x1fb}, {0xe6, 0x301, 0x1fd}, {0xe6, 0x304, 0x1e3},
    {0xe7, 0x301, 0x1e09}, {0xea, 0x300, 0x1ec1}, {0xea, 0x301, 0x1ebf}, {0xea, 0x303, 0x1ec5},
    {0xea, 0x309, 0x1ec3}, {0xef, 0x301, 0x1e2f}, {0xf4, 0x300, 0x1ed3}, {0xf4, 0x301, 0x1ed1},
    {0xf4, 0x303, 0x1ed7}, {0xf4, 0x309, 0x1ed5}, {0xf5, 0x301, 0x1e4d}, {0xf5, 0x304, 0x22d},
    {0xf5, 0x308, 0x1e4f}, {0xf6, 0x304, 0x22b}, {0xf8, 0x301, 0x1ff}, {0xfc, 0x300, 0x1dc}, {0xfc, 0x301, 0x1d8},
    {0xfc, 0x304, 0x1d6}, {0xfc, 0x30c, 0x1da}, {0x102, 0x300, 0x1eb0}, {0x102, 0x301, 0x1eae},
    {0x102, 0x303, 0x1eb4}, {0x102, 0x309, 0x1eb2}, {0x103, 0x300, 0x1eb1}, {0x103, 0x301, 0x1eaf},
    {0x103, 0x303, 0x1eb5}, {0x103, 0x309, 0x1eb3}, {0x112, 0x300, 0x1e14}, {0x112, 0x301, 0x1e16},
    {0x113, 0x300, 0x1e15}, {0x113, 0x301, 0x1e17}, {0x14c, 0x300, 0x1e50}, {0x14c, 0x301, 0x1e52},
    {0x14d, 0x300, 0x1e51}, {0x14d, 0x301, 0x1e53}, {0x15a, 0x307, 0x1e64}, {0x15b, 0x307, 0x1e65},
    {0x160, 0x307, 0x1e66}, {0x161, 0x307, 0x1e67}, {0x168, 0x301, 0x1e78}, {0x169, 0x301, 0x1e79},
    {0x16a, 0x308, 0x1e7a}, {0x16b, 0x308, 0x1e7b}, {0x17f, 0x307, 0x1e9b}, {0x1a0, 0x300, 0x1edc},
    {0x1a0, 0x301, 0x1eda}, {0x1a0, 0x303, 0x1ee0}, {0x1a0, 0x309, 0x1ede}, {0x1a0, 0x323, 0x1ee2},
    {0x1a1, 0x300, 0x1edd}, {0x1a1, 0x301, 0x1edb}, {0x1a1, 0x303, 0x1ee1}, {0x1a1, 0x309, 0x1edf},
    {0x1a1, 0x323, 0x1ee3}, {0x1af, 0x300, 0x1eea}, {0x1af, 0x301, 0x1ee8}, {0x1af, 0x303, 0x1eee},
    {0x1af, 0x309, 0x1eec}, {0x1af, 0x323, 0x1ef0}, {0x1b0, 0x300, 0x1eeb}, {0x1b0, 0x301, 0x1ee9},
    {0x1b0, 0x303, 0x1eef}, {0x1b0, 0x309, 0x1eed}, {0x1b0, 0x323, 0x1ef1}, {0x1b7, 0x30c, 0x1ee},
    {0x1ea, 0x304, 0x1ec}, {0x1eb, 0x304, 0x1ed}, {0x226, 0x304, 0x1e0}, {0x227, 0x304, 0x1e1},
    {0x228, 0x306, 0x1e1c}, {0x229, 0x306, 0x1e1d}, {0x22e, 0x304, 0x230}, {0x22f, 0x304, 0x231},
    {0x292, 0x30c, 0x1ef}, {0x391, 0x300, 0x1fba}, {0x391, 0x301, 0x386}, {0x391, 0x304, 0x1fb9},
    {0x391, 0x306, 0x1fb8}, {0x391, 0x313, 0x1f08}, {0x391, 0x314, 0x1f09}, {0x391, 0x345, 0x1fbc},
    {0x395, 0x300, 0x1fc8}, {0x395, 0x301, 0x388}, {0x395, 0x313, 0x1f18}, {0x395, 0x314, 0x1f19},
    {0x397, 0x300, 0x1fca}, {0x397, 0x301, 0x389}, {0x397, 0x313, 0x1f28}, {0x397, 0x314, 0x1f29},
    {0x397, 0x345, 0x1fcc}, {0x399, 0x300, 0x1fda}, {0x399, 0x301, 0x38a}, {0x399, 0x304, 0x1fd9},
    {0x399, 0x306, 0x1fd8}, {0x399, 0x308, 0x3aa}, {0x399, 0x313, 0x1f38}, {0x399, 0x314, 0x1f39},
    {0x39f, 0x300, 0x1ff8}, {0x39f, 0x301, 0x38c}, {0x39f, 0x313, 0x1f48}, {0x39f, 0x314, 0x1f49},
    {0x3a1, 0x314, 0x1fec}, {0x3a5, 0x300, 0x1fea}, {0x3a5, 0x301, 0x38e}, {0x3a5, 0x304, 0x1fe9},
    {0x3a5, 0x306, 0x1fe8}, {0x3a5, 0x308, 0x3ab}, {0x3a5, 0x314, 0x1f59}, {0x3a9, 0x300, 0x1ffa},
    {0x3a9, 0x301, 0x38f}, {0x3a9, 0x313, 0x1f68}, {0x3a9, 0x314, 0x1f69}, {0x3a9, 0x345, 0x1ffc},
    {0x3ac, 0x345, 0x1fb4}, {0x3ae, 0x345, 0x1fc4}, {0x3b1, 0x300, 0x1f70}, {0x3b1, 0x301, 0x3ac},
    {0x3b1, 0x304, 0x1fb1}, {0x3b1, 0x306, 0x1fb0}, {0x3b1, 0x313, 0x1f00}, {0x3b1, 0x314, 0x1f01},
    {0x3b1, 0x342, 0x1fb6}, {0x3b1, 0x345, 0x1fb3}, {0x3b5, 0x300, 0x1f72}, {0x3b5, 0x301, 0x3ad},
    {0x3b5, 0x313, 0x1f10}, {0x3b5, 0x314, 0x1f11}, {0x3b7, 0x300, 0x1f74}, {0x3b7, 0x301, 0x3ae},
    {0x3b7, 0x313, 0x1f20}, {0x3b7, 0x314, 0x1f21}, {0x3b7, 0x342, 0x1fc6}, {0x3b7, 0x345, 0x1fc3},
    {0x3b9, 0x300, 0x1f76}, {0x3b9, 0x301, 0x3af}, {0x3b9, 0x304, 0x1fd1}, {0x3b9, 0x306, 0x1fd0},
    {0x3b9, 0x308, 0x3ca}, {0x3b9, 0x313, 0x1f30}, {0x3b9, 0x314, 0x1f31}, {0x3b9, 0x342, 0x1fd6},
    {0x3bf, 0x300, 0x1f78}, {0x3bf, 0x301, 0x3cc}, {0x3bf, 0x313, 0x1f40}, {0x3bf, 0x314, 0x1f41},
    {0x3c1, 0x313, 0x1fe4}, {0x3c1, 0x314, 0x1fe5}, {0x3c5, 0x300, 0x1f7a}, {0x3c5, 0x301, 0x3cd},
    {0x3c5, 0x304, 0x1fe1}, {0x3c5, 0x306, 0x1fe0}, {0x3c5, 0x308, 0x3cb}, {0x3c5, 0x313, 0x1f50},
    {0x3c5, 0x314, 0x1f51}, {0x3c5, 0x342, 0x1fe6}, {0x3c9, 0x300, 0x1f7c}, {0x3c9, 0x301, 0x3ce},
    {0x3c9, 0x313, 0x1f60}, {0x3c9, 0x314, 0x1f61}, {0x3c9, 0x342, 0x1ff6}, {0x3c9, 0x345, 0x1ff3},
    {0x3ca, 0x300, 0x1fd2}, {0x3ca, 0x301, 0x390}, {0x3ca, 0x342, 0x1fd7}, {0x3cb, 0x300, 0x1fe2},
    {0x3cb, 0x301, 0x3b0}, {0x3cb, 0x342, 0x1fe7}, {0x3ce, 0x345, 0x1ff4}, {0x3d2, 0x301, 0x3d3},
    {0x3d2, 0x308, 0x3d4}, {0x406, 0x308, 0x407}, {0x410, 0x306, 0x4d0}, {0x410, 0x308, 0x4d2},
    {0x413, 0x301, 0x403}, {0x415, 0x300, 0x400}, {0x415, 0x306, 0x4d6}, {0x415, 0x308, 0x401},
    {0x416, 0x306, 0x4c1}, {0x416, 0x308, 0x4dc}, {0x417, 0x308, 0x4de}, {0x418, 0x300, 0x40d},
    {0x418, 0x304, 0x4e2}, {0x418, 0x306, 0x419}, {0x418, 0x308, 0x4e4}, {0x41a, 0x301, 0x40c},
    {0x41e, 0x308, 0x4e6}, {0x423, 0x304, 0x4ee}, {0x423, 0x306, 0x40e}, {0x423, 0x308, 0x4f0},
    {0x423, 0x30b, 0x4f2}, {0x427, 0x308, 0x4f4}, {0x42b, 0x308, 0x4f8}, {0x42d, 0x308, 0x4ec},
    {0x430, 0x306, 0x4d1}, {0x430, 0x308, 0x4d3}, {0x433, 0x301, 0x453}, {0x435, 0x300, 0x450},
    {0x435, 0x306, 0x4d7}, {0x435, 0x308, 0x451}, {0x436, 0x306, 0x4c2}, {0x436, 0x308, 0x4dd},
    {0x437, 0x308, 0x4df}, {0x438, 0x300, 0x45d}, {0x438, 0x304, 0x4e3}, {0x438, 0x306, 0x439},
    {0x438, 0x308, 0x4e5}, {0x43a, 0x301, 0x45c}, {0x43e, 0x308, 0x4e7}, {0x443, 0x304, 0x4ef},
    {0x443, 0x306, 0x45e}, {0x443, 0x308, 0x4f1}, {0x443, 0x30b, 0x4f3}, {0x447, 0x308, 0x4f5},
    {0x44b, 0x308, 0x4f9}, {0x44d, 0x308, 0x4ed}, {0x456, 0x308, 0x457}, {0x474, 0x30f, 0x476},
    {0x475, 0x30f, 0x477}, {0x4d8, 0x308, 0x4da}, {0x4d9, 0x308, 0x4db}, {0x4e8, 0x308, 0x4ea},
    {0x4e9, 0x308, 0x4eb}, {0x627, 0x653, 0x622}, {0x627, 0x654, 0x623}, {0x627, 0x655, 0x625},
    {0x648, 0x654, 0x624}, {0x64a, 0x654, 0x626}, {0x6c1, 0x654, 0x6c2}, {0x6d2, 0x654, 0x6d3},
    {0x6d5, 0x654, 0x6c0}, {0x928, 0x93c, 0x929}, {0x930, 0x93c, 0x931}, {0x933, 0x93c, 0x934},
    {0x9c7, 0x9be, 0x9cb}, {0x9c7, 0x9d7, 0x9cc}, {0xb47, 0xb3e, 0xb4b}, {0xb47, 0xb56, 0xb48},
    {0xb47, 0xb57, 0xb4c}, {0xb92, 0xbd7, 0xb94}, {0xbc6, 0xbbe, 0xbca}, {0xbc6, 0xbd7, 0xbcc},
    {0xbc7, 0xbbe, 0xbcb}, {0xc46, 0xc56, 0xc48}, {0xcbf, 0xcd5, 0xcc0}, {0xcc6, 0xcc2, 0xcca},
    {0xcc6, 0xcd5, 0xcc7}, {0xcc6, 0xcd6, 0xcc8}, {0xcca, 0xcd5, 0xccb}, {0xd46, 0xd3e, 0xd4a},
    {0xd46, 0xd57, 0xd4c}, {0xd47, 0xd3e, 0xd4b}, {0xdd9, 0xdca, 0xdda}, {0xdd9, 0xdcf, 0xddc},
    {0xdd9, 0xddf, 0xdde}, {0xddc, 0xdca, 0xddd}, {0x1025, 0x102e, 0x1026}, {0x1b05, 0x1b35, 0x1b06},
    {0x1b07, 0x1b35, 0x1b08}, {0x1b09, 0x1b35, 0x1b0a}, {0x1b0b, 0x1b35, 0x1b0c}, {0x1b0d, 0x1b35, 0x1b0e},
    {0x1b11, 0x1b35, 0x1b12}, {0x1b3a, 0x1b35, 0x1b3b}, {0x1b3c, 0x1b35, 0x1b3d}, {0x1b3e, 0x1b35, 0x1b40},
    {0x1b3f, 0x1b35, 0x1b41}, {0x1b42, 0x1b35, 0x1b43}, {0x1e36, 0x304, 0x1e38}, {0x1e37, 0x304, 0x1e39},
    {0x1e5a, 0x304, 0x1e5c}, {0x1e5b, 0x304, 0x1e5d}, {0x1e62, 0x307, 0x1e68}, {0x1e63, 0x307, 0x1e69},
    {0x1ea0, 0x302, 0x1eac}, {0x1ea0, 0x306, 0x1eb6}, {0x1ea1, 0x302, 0x1ead}, {0x1ea1, 0x306, 0x1eb7},
    {0x1eb8, 0x302, 0x1ec6}, {0x1eb9, 0x302, 0x1ec7}, {0x1ecc, 0x302, 0x1ed8}, {0x1ecd, 0x302, 0x1ed9},
    {0x1f00, 0x300, 0x1f02}, {0x1f00, 0x301, 0x1f04}, {0x1f00, 0x342, 0x1f06}, {0x1f00, 0x345, 0x1f80},
    {0x1f01, 0x300, 0x1f03}, {0x1f01, 0x301, 0x1f05}, {0x1f01, 0x342, 0x1f07}, {0x1f01, 0x345, 0x1f81},
    {0x1f02, 0x345, 0x1f82}, {0x1f03, 0x345, 0x1f83}, {0x1f04, 0x345, 0x1f84}, {0x1f05, 0x345, 0x1f85},
    {0x1f06, 0x345, 0x1f86}, {0x1f07, 0x345, 0x1f87}, {0x1f08, 0x300, 0x1f0a}, {0x1f08, 0x301, 0x1f0c},
    {0x1f08, 0x342, 0x1f0e}, {0x1f08, 0x345, 0x1f88}, {0x1f09, 0x300, 0x1f0b}, {0x1f09, 0x301, 0x1f0d},
    {0x1f09, 0x342, 0x1f0f}, {0x1f09, 0x345, 0x1f89}, {0x1f0a, 0x345, 0x1f8a}, {0x1f0b, 0x345, 0x1f8b},
    {0x1f0c, 0x345, 0x1f8c}, {0x1f0d, 0x345, 0x1f8d}, {0x1f0e, 0x345, 0x1f8e}, {0x1f0f, 0x345, 0x1f8f},
    {0x1f10, 0x300, 0x1f12}, {0x1f10, 0x301, 0x1f14}, {0x1f11, 0x300, 0x1f13}, {0x1f11, 0x301, 0x1f15},
    {0x1f18, 0x300, 0x1f1a}, {0x1f18, 0x301, 0x1f1c}, {0x1f19, 0x300, 0x1f1b}, {0x1f19, 0x301, 0x1f1d},
    {0x1f20, 0x300, 0x1f22}, {0x1f20, 0x301, 0x1f24}, {0x1f20, 0x342, 0x1f26}, {0x1f20, 0x345, 0x1f90},
    {0x1f21, 0x300, 0x1f23}, {0x1f21, 0x301, 0x1f25}, {0x1f21, 0x342, 0x1f27}, {0x1f21, 0x345, 0x1f91},
    {0x1f22, 0x345, 0x1f92}, {0x1f23, 0x345, 0x1f93}, {0x1f24, 0x345, 0x1f94}, {0x1f25, 0x345, 0x1f95},
    {0x1f26, 0x345, 0x1f96}, {0x1f27, 0x345, 0x1f97}, {0x1f28, 0x300, 0x1f2a}, {0x1f28, 0x301, 0x1f2c},
    {0x1f28, 0x342, 0x1f2e}, {0x1f28, 0x345, 0x1f98}, {0x1f29, 0x300, 0x1f2b}, {0x1f29, 0x301, 0x1f2d},
    {0x1f29, 0x342, 0x1f2f}, {0x1f29, 0x345, 0x1f99}, {0x1f2a, 0x345, 0x1f9a}, {0x1f2b, 0x345, 0x1f9b},
    {0x1f2c, 0x345, 0x1f9c}, {0x1f2d, 0x345, 0x1f9d}, {0x1f2e, 0x345, 0x1f9e}, {0x1f2f, 0x345, 0x1f9f},
    {0x1f30, 0x300, 0x1f32}, {0x1f30, 0x301, 0x1f34}, {0x1f30, 0x342, 0x1f36}, {0x1f31, 0x300, 0x1f33},
    {0x1f31, 0x301, 0x1f35}, {0x1f31, 0x342, 0x1f37}, {0x1f38, 0x300, 0x1f3a}, {0x1f38, 0x301, 0x1f3c},
    {0x1f38, 0x342, 0x1f3e}, {0x1f39, 0x300, 0x1f3b}, {0x1f39, 0x301, 0x1f3d}, {0x1f39, 0x342, 0x1f3f},
    {0x1f40, 0x300, 0x1f42}, {0x1f40, 0x301, 0x1f44}, {0x1f41, 0x300, 0x1f43}, {0x1f41, 0x301, 0x1f45},
    {0x1f48, 0x300, 0x1f4a}, {0x1f48, 0x301, 0x1f4c}, {0x1f49, 0x300, 0x1f4b}, {0x1f49, 0x301, 0x1f4d},
    {0x1f50, 0x300, 0x1f52}, {0x1f50, 0x301, 0x1f54}, {0x1f50, 0x342, 0x1f56}, {0x1f51, 0x300, 0x1f53},
    {0x1f51, 0x301, 0x1f55}, {0x1f51, 0x342, 0x1f57}, {0x1f59, 0x300, 0x1f5b}, {0x1f59, 0x301, 0x1f5d},
    {0x1f59, 0x342, 0x1f5f}, {0x1f60, 0x300, 0x1f62}, {0x1f60, 0x301, 0x1f64}, {0x1f60, 0x342, 0x1f66},
    {0x1f60, 0x345, 0x1fa0}, {0x1f61, 0x300, 0x1f63}, {0x1f61, 0x301, 0x1f65}, {0x1f61, 0x342, 0x1f67},
    {0x1f61, 0x345, 0x1fa1}, {0x1f62, 0x345, 0x1fa2}, {0x1f63, 0x345, 0x1fa3}, {0x1f64, 0x345, 0x1fa4},
    {0x1f65, 0x345, 0x1fa5}, {0x1f66, 0x345, 0x1fa6}, {0x1f67, 0x345, 0x1fa7}, {0x1f68, 0x300, 0x1f6a},
    {0x1f68, 0x301, 0x1f6c}, {0x1f68, 0x342, 0x1f6e}, {0x1f68, 0x345, 0x1fa8}, {0x1f69, 0x300, 0x1f6b},
    {0x1f69, 0x301, 0x1f6d}, {0x1f69, 0x342, 0x1f6f}, {0x1f69, 0x345, 0x1fa9}, {0x1f6a, 0x345, 0x1faa},
    {0x1f6b, 0x345, 0x1fab}, {0x1f6c, 0x345, 0x1fac}, {0x1f6d, 0x345, 0x1fad}, {0x1f6e, 0x345, 0x1fae},
    {0x1f6f, 0x345, 0x1faf}, {0x1f70, 0x345, 0x1fb2}, {0x1f74, 0x345, 0x1fc2}, {0x1f7c, 0x345, 0x1ff2},
    {0x1fb6, 0x345, 0x1fb7}, {0x1fbf, 0x300, 0x1fcd}, {0x1fbf, 0x301, 0x1fce}, {0x1fbf, 0x342, 0x1fcf},
    {0x1fc6, 0x345, 0x1fc7}, {0x1ff6, 0x345, 0x1ff7}, {0x1ffe, 0x300, 0x1fdd}, {0x1ffe, 0x301, 0x1fde},
    {0x1ffe, 0x342, 0x1fdf}, {0x2190, 0x338, 0x219a}, {0x2192, 0x338, 0x219b}, {0x2194, 0x338, 0x21ae},
    {0x21d0, 0x338, 0x21cd}, {0x21d2, 0x338, 0x21cf}, {0x21d4, 0x338, 0x21ce}, {0x2203, 0x338, 0x2204},
    {0x2208, 0x338, 0x2209}, {0x220b, 0x338, 0x220c}, {0x2223, 0x338, 0x2224}, {0x2225, 0x338, 0x2226},
    {0x223c, 0x338, 0x2241}, {0x2243, 0x338, 0x2244}, {0x2245, 0x338, 0x2247}, {0x2248, 0x338, 0x2249},
    {0x224d, 0x338, 0x226d}, {0x2261, 0x338, 0x2262}, {0x2264, 0x338, 0x2270}, {0x2265, 0x338, 0x2271},
    {0x2272, 0x338, 0x2274}, {0x2273, 0x338, 0x2275}, {0x2276, 0x338, 0x2278}, {0x2277, 0x338, 0x2279},
    {0x227a, 0x338, 0x2280}, {0x227b, 0x338, 0x2281}, {0x227c, 0x338, 0x22e0}, {0x227d, 0x338, 0x22e1},
    {0x2282, 0x338, 0x2284}, {0x2283, 0x338, 0x2285}, {0x2286, 0x338, 0x2288}, {0x2287, 0x338, 0x2289},
    {0x2291, 0x338, 0x22e2}, {0x2292, 0x338, 0x22e3}, {0x22a2, 0x338, 0x22ac}, {0x22a8, 0x338, 0x22ad},
    {0x22a9, 0x338, 0x22ae}, {0x22ab, 0x338, 0x22af}, {0x22b2, 0x338, 0x22ea}, {0x22b3, 0x338, 0x22eb},
    {0x22b4, 0x338, 0x22ec}, {0x22b5, 0x338, 0x22ed}, {0x3046, 0x3099, 0x3094}, {0x304b, 0x3099, 0x304c},
    {0x304d, 0x3099, 0x304e}, {0x304f, 0x3099, 0x3050}, {0x3051, 0x3099, 0x3052}, {0x3053, 0x3099, 0x3054},
    {0x3055, 0x3099, 0x3056}, {0x3057, 0x3099, 0x3058}, {0x3059, 0x3099, 0x305a}, {0x305b, 0x3099, 0x305c},
    {0x305d, 0x3099, 0x305e}, {0x305f, 0x3099, 0x3060}, {0x3061, 0x3099, 0x3062}, {0x3064, 0x3099, 0x3065},
    {0x3066, 0x3099, 0x3067}, {0x3068, 0x3099, 0x3069}, {0x306f, 0x3099, 0x3070}, {0x306f, 0x309a, 0x3071},
    {0x3072, 0x3099, 0x3073}, {0x3072, 0x309a, 0x3074}, {0x3075, 0x3099, 0x3076}, {0x3075, 0x309a, 0x3077},
    {0x3078, 0x3099, 0x3079}, {0x3078, 0x309a, 0x307a}, {0x307b, 0x3099, 0x307c}, {0x307b, 0x309a, 0x307d},
    {0x309d, 0x3099, 0x309e}, {0x30a6, 0x3099, 0x30f4}, {0x30ab, 0x3099, 0x30ac}, {0x30ad, 0x3099, 0x30ae},
    {0x30af, 0x3099, 0x30b0}, {0x30b1, 0x3099, 0x30b2}, {0x30b3, 0x3099, 0x30b4}, {0x30b5, 0x3099, 0x30b6},
    {0x30b7, 0x3099, 0x30b8}, {0x30b9, 0x3099, 0x30ba}, {0x30bb, 0x3099, 0x30bc}, {0x30bd, 0x3099, 0x30be},
    {0x30bf, 0x3099, 0x30c0}, {0x30c1, 0x3099, 0x30c2}, {0x30c4, 0x3099, 0x30c5}, {0x30c6, 0x3099, 0x30c7},
    {0x30c8, 0x3099, 0x30c9}, {0x30cf, 0x3099, 0x30d0}, {0x30cf, 0x309a, 0x30d1}, {0x30d2, 0x3099, 0x30d3},
    {0x30d2, 0x309a, 0x30d4}, {0x30d5, 0x3099, 0x30d6}, {0x30d5, 0x309a, 0x30d7}, {0x30d8, 0x3099, 0x30d9},
    {0x30d8, 0x309a, 0x30da}, {0x30db, 0x3099, 0x30dc}, {0x30db, 0x309a, 0x30dd}, {0x30ef, 0x3099, 0x30f7},
    {0x30f0, 0x3099, 0x30f8}, {0x30f1, 0x3099, 0x30f9}, {0x30f2, 0x3099, 0x30fa}, {0x30fd, 0x3099, 0x30fe},
    {0x11099, 0x110ba, 0x1109a}, {0x1109b, 0x110ba, 0x1109c}, {0x110a5, 0x110ba, 0x110ab},
    {0x11131, 0x11127, 0x1112e}, {0x11132, 0x11127, 0x1112f}, {0x11347, 0x1133e, 0x1134b},
    {0x11347, 0x11357, 0x1134c}, {0x114b9, 0x114b0, 0x114bc}, {0x114b9, 0x114ba, 0x114bb},
    {0x114b9, 0x114bd, 0x114be}, {0x115b8, 0x115af, 0x115ba}, {0x115b9, 0x115af, 0x115bb},
    {0x11935, 0x11930, 0x11938}
};
/* The same by result: indexes into the table above. */
static const uint16_t composition_results[] = {
    3, 4, 5, 6, 10, 12, 26, 33, 34, 35, 40, 65, 66, 67, 72, 97, 104, 105, 106, 107, 111, 144, 145, 146, 150, 174,
    188, 189, 190, 191, 195, 197, 211, 218, 219, 220, 225, 251, 252, 253, 257, 283, 290, 291, 292, 293, 297, 331,
    332, 333, 337, 362, 367, 7, 192, 8, 193, 18, 203, 22, 207, 23, 208, 24, 209, 25, 210, 28, 213, 37, 222, 38, 223,
    39, 224, 47, 232, 42, 227, 52, 237, 54, 239, 55, 240, 57, 242, 58, 243, 68, 254, 69, 255, 70, 256, 78, 263, 71,
    80, 265, 84, 270, 86, 272, 89, 275, 87, 273, 96, 282, 101, 287, 99, 285, 108, 294, 109, 295, 113, 299, 122, 308,
    128, 314, 124, 310, 130, 316, 131, 317, 136, 322, 133, 319, 141, 328, 138, 325, 147, 334, 148, 335, 149, 336,
    152, 339, 153, 340, 160, 347, 167, 354, 175, 363, 179, 182, 371, 184, 373, 185, 374, 117, 303, 157, 344, 13,
    198, 74, 259, 114, 300, 154, 341, 405, 432, 404, 431, 406, 433, 403, 430, 384, 411, 482, 483, 387, 414, 56, 241,
    82, 268, 119, 305, 480, 481, 479, 488, 266, 51, 236, 95, 281, 385, 412, 386, 413, 402, 429, 14, 199, 15, 200,
    43, 228, 44, 229, 75, 260, 76, 261, 115, 301, 116, 302, 125, 311, 126, 312, 155, 342, 156, 343, 135, 321, 140,
    327, 61, 246, 9, 194, 46, 231, 401, 428, 399, 426, 110, 296, 486, 487, 177, 365, 378, 490, 497, 501, 506, 513,
    518, 524, 577, 509, 521, 531, 539, 543, 549, 580, 552, 566, 557, 563, 571, 583, 584, 589, 591, 588, 585, 599,
    595, 602, 597, 619, 611, 613, 610, 630, 621, 617, 624, 631, 632, 592, 614, 586, 608, 587, 609, 590, 612, 633,
    634, 593, 615, 594, 616, 596, 618, 598, 620, 600, 622, 635, 636, 607, 629, 601, 623, 603, 625, 604, 626, 605,
    627, 606, 628, 637, 638, 640, 639, 641, 644, 642, 643, 645, 646, 647, 648, 649, 651, 650, 652, 653, 654, 656,
    655, 657, 658, 660, 661, 659, 662, 663, 665, 664, 666, 667, 669, 668, 670, 671, 672, 673, 674, 675, 676, 677,
    678, 679, 680, 681, 17, 202, 19, 204, 20, 205, 21, 206, 388, 415, 27, 212, 29, 214, 32, 217, 30, 215, 31, 216,
    442, 444, 443, 445, 48, 233, 49, 234, 484, 485, 50, 235, 53, 238, 59, 244, 62, 247, 60, 245, 63, 248, 64, 249,
    79, 264, 393, 420, 81, 267, 83, 269, 85, 271, 88, 274, 682, 683, 91, 277, 90, 276, 92, 278, 93, 279, 94, 280,
    98, 284, 100, 286, 103, 289, 102, 288, 398, 425, 400, 427, 446, 448, 447, 449, 120, 306, 121, 307, 123, 309,
    127, 313, 684, 685, 129, 315, 132, 318, 134, 320, 450, 451, 452, 453, 686, 687, 137, 323, 139, 326, 143, 330,
    142, 329, 159, 346, 162, 349, 161, 348, 454, 455, 456, 457, 163, 350, 164, 351, 165, 352, 166, 353, 169, 356,
    168, 355, 170, 358, 171, 359, 172, 360, 178, 366, 183, 372, 186, 375, 187, 376, 250, 324, 357, 369, 458, 16,
    201, 11, 196, 381, 408, 380, 407, 383, 410, 382, 409, 688, 690, 435, 439, 434, 438, 437, 441, 436, 440, 689,
    691, 45, 230, 41, 226, 36, 221, 390, 417, 389, 416, 392, 419, 391, 418, 692, 693, 73, 258, 77, 262, 118, 304,
    112, 298, 395, 422, 394, 421, 397, 424, 396, 423, 694, 695, 460, 465, 459, 464, 462, 467, 461, 466, 463, 468,
    158, 345, 151, 338, 470, 475, 469, 474, 472, 477, 471, 476, 473, 478, 173, 361, 181, 370, 180, 368, 176, 364,
    534, 535, 696, 700, 697, 701, 698, 702, 493, 494, 710, 714, 711, 715, 712, 716, 540, 541, 724, 726, 725, 727,
    498, 499, 728, 730, 729, 731, 544, 545, 732, 736, 733, 737, 734, 738, 502, 503, 746, 750, 747, 751, 748, 752,
    553, 554, 760, 763, 761, 764, 762, 765, 510, 511, 766, 769, 767, 770, 768, 771, 558, 559, 772, 774, 773, 775,
    514, 515, 776, 778, 777, 779, 567, 568, 780, 783, 781, 784, 782, 785, 522, 786, 787, 788, 572, 573, 789, 793,
    790, 794, 791, 795, 525, 526, 803, 807, 804, 808, 805, 809, 530, 538, 542, 548, 556, 562, 570, 699, 703, 704,
    705, 706, 707, 708, 709, 713, 717, 718, 719, 720, 721, 722, 723, 735, 739, 740, 741, 742, 743, 744, 745, 749,
    753, 754, 755, 756, 757, 758, 759, 792, 796, 797, 798, 799, 800, 801, 802, 806, 810, 811, 812, 813, 814, 815,
    816, 533, 532, 817, 537, 528, 536, 820, 492, 491, 489, 495, 379, 818, 547, 529, 546, 824, 496, 500, 504, 821,
    822, 823, 551, 550, 576, 555, 578, 508, 507, 505, 826, 827, 828, 565, 564, 579, 560, 561, 569, 581, 520, 519,
    517, 516, 377, 819, 575, 582, 574, 825, 512, 523, 527, 829, 830, 831, 832, 834, 833, 835, 836, 837, 838, 839,
    840, 841, 842, 843, 1, 845, 844, 0, 2, 846, 847, 848, 849, 850, 851, 852, 853, 856, 857, 858, 859, 862, 863,
    864, 865, 854, 855, 860, 861, 866, 867, 868, 869, 871, 872, 873, 874, 875, 876, 877, 878, 879, 880, 881, 882,
    883, 884, 885, 886, 887, 888, 889, 890, 891, 892, 893, 894, 895, 870, 896, 898, 899, 900, 901, 902, 903, 904,
    905, 906, 907, 908, 909, 910, 911, 912, 913, 914, 915, 916, 917, 918, 919, 920, 921, 922, 897, 923, 924, 925,
    926, 927, 928, 929, 930, 931, 932, 933, 934, 936, 935, 937, 938, 939, 940
};
/* Characters that only come apart, into one or two others. */
static const uint32_t decompositions[][3] = {
    {0x340, 0x300}, {0x341, 0x301}, {0x343, 0x313}, {0x344, 0x308, 0x301}, {0x374, 0x2b9}, {0x37e, 0x3b},
    {0x387, 0xb7}, {0x958, 0x915, 0x93c}, {0x959, 0x916, 0x93c}, {0x95a, 0x917, 0x93c}, {0x95b, 0x91c, 0x93c},
    {0x95c, 0x921, 0x93c}, {0x95d, 0x922, 0x93c}, {0x95e, 0x92b, 0x93c}, {0x95f, 0x92f, 0x93c},
    {0x9dc, 0x9a1, 0x9bc}, {0x9dd, 0x9a2, 0x9bc}, {0x9df, 0x9af, 0x9bc}, {0xa33, 0xa32, 0xa3c},
    {0xa36, 0xa38, 0xa3c}, {0xa59, 0xa16, 0xa3c}, {0xa5a, 0xa17, 0xa3c}, {0xa5b, 0xa1c, 0xa3c},
    {0xa5e, 0xa2b, 0xa3c}, {0xb5c, 0xb21, 0xb3c}, {0xb5d, 0xb22, 0xb3c}, {0xf43, 0xf42, 0xfb7},
    {0xf4d, 0xf4c, 0xfb7}, {0xf52, 0xf51, 0xfb7}, {0xf57, 0xf56, 0xfb7}, {0xf5c, 0xf5b, 0xfb7},
    {0xf69, 0xf40, 0xfb5}, {0xf73, 0xf71, 0xf72}, {0xf75, 0xf71, 0xf74}, {0xf76, 0xfb2, 0xf80},
    {0xf78, 0xfb3, 0xf80}, {0xf81, 0xf71, 0xf80}, {0xf93, 0xf92, 0xfb7}, {0xf9d, 0xf9c, 0xfb7},
    {0xfa2, 0xfa1, 0xfb7}, {0xfa7, 0xfa6, 0xfb7}, {0xfac, 0xfab, 0xfb7}, {0xfb9, 0xf90, 0xfb5}, {0x1f71, 0x3ac},
    {0x1f73, 0x3ad}, {0x1f75, 0x3ae}, {0x1f77, 0x3af}, {0x1f79, 0x3cc}, {0x1f7b, 0x3cd}, {0x1f7d, 0x3ce},
    {0x1fbb, 0x386}, {0x1fbe, 0x3b9}, {0x1fc9, 0x388}, {0x1fcb, 0x389}, {0x1fd3, 0x390}, {0x1fdb, 0x38a},
    {0x1fe3, 0x3b0}, {0x1feb, 0x38e}, {0x1fee, 0x385}, {0x1fef, 0x60}, {0x1ff9, 0x38c}, {0x1ffb, 0x38f},
    {0x1ffd, 0xb4}, {0x2000, 0x2002}, {0x2001, 0x2003}, {0x2126, 0x3a9}, {0x212a, 0x4b}, {0x212b, 0xc5},
    {0x2329, 0x3008}, {0x232a, 0x3009}, {0x2adc, 0x2add, 0x338}, {0xfb1d, 0x5d9, 0x5b4}, {0xfb1f, 0x5f2, 0x5b7},
    {0xfb2a, 0x5e9, 0x5c1}, {0xfb2b, 0x5e9, 0x5c2}, {0xfb2c, 0xfb49, 0x5c1}, {0xfb2d, 0xfb49, 0x5c2},
    {0xfb2e, 0x5d0, 0x5b7}, {0xfb2f, 0x5d0, 0x5b8}, {0xfb30, 0x5d0, 0x5bc}, {0xfb31, 0x5d1, 0x5bc},
    {0xfb32, 0x5d2, 0x5bc}, {0xfb33, 0x5d3, 0x5bc}, {0xfb34, 0x5d4, 0x5bc}, {0xfb35, 0x5d5, 0x5bc},
    {0xfb36, 0x5d6, 0x5bc}, {0xfb38, 0x5d8, 0x5bc}, {0xfb39, 0x5d9, 0x5bc}, {0xfb3a, 0x5da, 0x5bc},
    {0xfb3b, 0x5db, 0x5bc}, {0xfb3c, 0x5dc, 0x5bc}, {0xfb3e, 0x5de, 0x5bc}, {0xfb40, 0x5e0, 0x5bc},
    {0xfb41, 0x5e1, 0x5bc}, {0xfb43, 0x5e3, 0x5bc}, {0xfb44, 0x5e4, 0x5bc}, {0xfb46, 0x5e6, 0x5bc},
    {0xfb47, 0x5e7, 0x5bc}, {0xfb48, 0x5e8, 0x5bc}, {0xfb49, 0x5e9, 0x5bc}, {0xfb4a, 0x5ea, 0x5bc},
    {0xfb4b, 0x5d5, 0x5b9}, {0xfb4c, 0x5d1, 0x5bf}, {0xfb4d, 0x5db, 0x5bf}, {0xfb4e, 0x5e4, 0x5bf},
    {0x1d15e, 0x1d157, 0x1d165}, {0x1d15f, 0x1d158, 0x1d165}, {0x1d160, 0x1d15f, 0x1d16e},
    {0x1d161, 0x1d15f, 0x1d16f}, {0x1d162, 0x1d15f, 0x1d170}, {0x1d163, 0x1d15f, 0x1d171},
    {0x1d164, 0x1d15f, 0x1d172}, {0x1d1bb, 0x1d1b9, 0x1d165}, {0x1d1bc, 0x1d1ba, 0x1d165},
    {0x1d1bd, 0x1d1bb, 0x1d16e}, {0x1d1be, 0x1d1bc, 0x1d16e}, {0x1d1bf, 0x1d1bb, 0x1d16f},
    {0x1d1c0, 0x1d1bc, 0x1d16f}
};
/* Runs of combining marks: first << 14 | (length - 1) << 8 | class. */
static const uint32_t mark_classes[] = {
    0xc014e6, 0xc540e8, 0xc583dc, 0xc680e8, 0xc6c0d8, 0xc704dc, 0xc841ca, 0xc8c3dc, 0xc9c1ca, 0xca4adc, 0xcd0401,
    0xce43dc, 0xcf47e6, 0xd140f0, 0xd180e6, 0xd1c2dc, 0xd282e6, 0xd341dc, 0xd402e6, 0xd4c3dc, 0xd5c0e6, 0xd600e8,
    0xd641dc, 0xd6c0e6, 0xd700e9, 0xd741ea, 0xd7c0e9, 0xd801ea, 0xd880e9, 0xd8cce6, 0x120c4e6, 0x16440dc, 0x16483e6,
    0x16580dc, 0x165c2e6, 0x16680de, 0x166c0dc, 0x16705e6, 0x16885dc, 0x16a01e6, 0x16a80dc, 0x16ac1e6, 0x16b40de,
    0x16b80e4, 0x16bc0e6, 0x16c000a, 0x16c400b, 0x16c800c, 0x16cc00d, 0x16d000e, 0x16d400f, 0x16d8010, 0x16dc011,
    0x16e0012, 0x16e4113, 0x16ec014, 0x16f0015, 0x16f4016, 0x16fc017, 0x1704018, 0x1708019, 0x17100e6, 0x17140dc,
    0x171c012, 0x18407e6, 0x186001e, 0x186401f, 0x1868020, 0x192c01b, 0x193001c, 0x193401d, 0x193801e, 0x193c01f,
    0x1940020, 0x1944021, 0x1948022, 0x194c1e6, 0x19541dc, 0x195c4e6, 0x19700dc, 0x19741e6, 0x197c0dc, 0x19c0023,
    0x1b586e6, 0x1b7c3e6, 0x1b8c0dc, 0x1b900e6, 0x1b9c1e6, 0x1ba80dc, 0x1bac1e6, 0x1bb40dc, 0x1c44024, 0x1cc00e6,
    0x1cc40dc, 0x1cc81e6, 0x1cd00dc, 0x1cd41e6, 0x1cdc2dc, 0x1ce80e6, 0x1cec1dc, 0x1cf40e6, 0x1cf80dc, 0x1cfc2e6,
    0x1d080dc, 0x1d0c0e6, 0x1d100dc, 0x1d140e6, 0x1d180dc, 0x1d1c0e6, 0x1d200dc, 0x1d241e6, 0x1fac6e6, 0x1fc80dc,
    0x1fcc0e6, 0x1ff40dc, 0x20583e6, 0x206c8e6, 0x20942e6, 0x20a44e6, 0x21642dc, 0x22600e6, 0x22642dc, 0x22703e6,
    0x23284e6, 0x233c4dc, 0x2350de6, 0x238c0dc, 0x23901e6, 0x23980dc, 0x239c1e6, 0x23a40dc, 0x23a82e6, 0x23b42dc,
    0x23c001b, 0x23c401c, 0x23c801d, 0x23cc2e6, 0x23d80dc, 0x23dc1e6, 0x23e41dc, 0x23ec4e6, 0x24f0007, 0x2534009,
    0x25440e6, 0x25480dc, 0x254c1e6, 0x26f0007, 0x2734009, 0x27f80e6, 0x28f0007, 0x2934009, 0x2af0007, 0x2b34009,
    0x2cf0007, 0x2d34009, 0x2f34009, 0x30f0007, 0x3134009, 0x3154054, 0x315805b, 0x32f0007, 0x3334009, 0x34ec109,
    0x3534009, 0x3728009, 0x38e0167, 0x38e8009, 0x392036b, 0x3ae0176, 0x3ae8009, 0x3b2037a, 0x3c601dc, 0x3cd40dc,
    0x3cdc0dc, 0x3ce40d8, 0x3dc4081, 0x3dc8082, 0x3dd0084, 0x3de8382, 0x3e00082, 0x3e081e6, 0x3e10009, 0x3e181e6,
    0x3f180dc, 0x40dc007, 0x40e4109, 0x42340dc, 0x4d742e6, 0x5c50109, 0x5cd0009, 0x5f48009, 0x5f740e6, 0x62a40e4,
    0x64e40de, 0x64e80e6, 0x64ec0dc, 0x685c0e6, 0x68600dc, 0x6980009, 0x69d47e6, 0x69fc0dc, 0x6ac04e6, 0x6ad45dc,
    0x6aec1e6, 0x6af40dc, 0x6afc1dc, 0x6b041e6, 0x6b0c1dc, 0x6b144e6, 0x6b280dc, 0x6b2c3e6, 0x6cd0007, 0x6d10009,
    0x6dac0e6, 0x6db00dc, 0x6db46e6, 0x6ea8109, 0x6f98007, 0x6fc8109, 0x70dc007, 0x73402e6, 0x7350001, 0x73544dc,
    0x73681e6, 0x73703dc, 0x73800e6, 0x7388601, 0x73b40dc, 0x73d00e6, 0x73e01e6, 0x77001e6, 0x77080dc, 0x770c6e6,
    0x77280dc, 0x772c1e6, 0x77340ea, 0x77380d6, 0x773c0dc, 0x77400ca, 0x77464e6, 0x77d80e8, 0x77dc1e4, 0x77e40dc,
    0x77e80da, 0x77ec0e6, 0x77f00e9, 0x77f40dc, 0x77f80e6, 0x77fc0dc, 0x83401e6, 0x8348101, 0x83503e6, 0x8360201,
    0x836c1e6, 0x83840e6, 0x8394101, 0x839c0e6, 0x83a00dc, 0x83a40e6, 0x83a8101, 0x83b03dc, 0x83c00e6, 0xb3bc2e6,
    0xb5fc009, 0xb781fe6, 0xc0a80da, 0xc0ac0e4, 0xc0b00e8, 0xc0b40de, 0xc0b81e0, 0xc264108, 0x299bc0e6, 0x299d09e6,
    0x29a781e6, 0x29bc01e6, 0x2a018009, 0x2a0b0009, 0x2a310009, 0x2a3811e6, 0x2a4ac2dc, 0x2a54c009, 0x2a6cc007,
    0x2a700009, 0x2aac00e6, 0x2aac81e6, 0x2aad00dc, 0x2aadc1e6, 0x2aaf81e6, 0x2ab040e6, 0x2abd8009, 0x2afb4009,
    0x3ec7801a, 0x3f8806e6, 0x3f89c6dc, 0x3f8b81e6, 0x407f40dc, 0x40b800dc, 0x40dd84e6, 0x428340dc, 0x4283c0e6,
    0x428e00e6, 0x428e4001, 0x428e80dc, 0x428fc009, 0x42b940e6, 0x42b980dc, 0x434903e6, 0x43aac1e6, 0x43bf42dc,
    0x43d181dc, 0x43d202e6, 0x43d2c0dc, 0x43d300e6, 0x43d343dc, 0x43e080e6, 0x43e0c0dc, 0x43e100e6, 0x43e140dc,
    0x44118009, 0x441c0009, 0x441fc009, 0x442e4009, 0x442e8007, 0x444002e6, 0x444cc109, 0x445cc007, 0x44700009,
    0x44728007, 0x448d4009, 0x448d8007, 0x44ba4007, 0x44ba8009, 0x44cec107, 0x44d34009, 0x44d986e6, 0x44dc04e6,
    0x45108009, 0x45118007, 0x451780e6, 0x45308009, 0x4530c007, 0x456fc009, 0x45700007, 0x458fc009, 0x45ad8009,
    0x45adc007, 0x45cac009, 0x460e4009, 0x460e8007, 0x464f4109, 0x4650c007, 0x46780009, 0x468d0009, 0x4691c009,
    0x46a64009, 0x470fc009, 0x47508007, 0x47510109, 0x4765c009, 0x47d04109, 0x5abc0401, 0x5acc06e6, 0x5bfc0106,
    0x6f278001, 0x745941d8, 0x7459c201, 0x745b40e2, 0x745b84d8, 0x745ec7dc, 0x746144e6, 0x746281dc, 0x746a83e6,
    0x749082e6, 0x780006e6, 0x780210e6, 0x7806c6e6, 0x7808c1e6, 0x780984e6, 0x7823c0e6, 0x784c06e6, 0x78ab80e6,
    0x78bb03e6, 0x793b01e8, 0x793b80dc, 0x793bc0e6, 0x7a3406dc, 0x7a5105e6, 0x7a528007
};

static int compare_words(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

static int compare_pairs(const void *a, const void *b) {
    int order = compare_words(a, b);
    return order ? order : compare_words((const uint32_t *)a + 1, (const uint32_t *)b + 1);
}

static int compare_results(const void *a, const void *b) {
    return compare_words(a, &compositions[*(const uint16_t *)b][2]);
}

static int compare_marks(const void *a, const void *b) {
    uint32_t v = *(const uint32_t *)a, first = *(const uint32_t *)b >> 14;
    return v < first ? -1 : v > first + (*(const uint32_t *)b >> 8 & 63);
}

/* Append the characters that `v` consists of, each below its combining class. */
static bool decompose(Ctx *c, uint32_t v) {
    uint32_t pair[2] = {v, 0};
    /* Nothing among the first letters or the plain ideographs comes apart or combines. */
    bool plain = v < 0xc0 || (v >= 0x3400 && v < 0xa000);
    if (v >= 0xac00 && v < 0xac00 + 11172) {
        v -= 0xac00;
        pair[0] = 0x1100 + v / 588;
        pair[1] = 0x1161 + v % 588 / 28;
        return scratch(c, pair, sizeof pair) && (!(v % 28) || (pair[0] = 0x11a7 + v % 28, scratch(c, pair, 4)));
    }
    if (!plain) {
        const uint32_t *d = bsearch(&v, decompositions, COUNT(decompositions), sizeof *decompositions, compare_words);
        if (d) return decompose(c, d[1]) && (!d[2] || decompose(c, d[2]));
        const uint16_t *i = bsearch(&v, composition_results, COUNT(composition_results), sizeof *composition_results,
                                    compare_results);
        if (i) return decompose(c, compositions[*i][0]) && decompose(c, compositions[*i][1]);
        const uint32_t *mark = bsearch(&v, mark_classes, COUNT(mark_classes), sizeof *mark_classes, compare_marks);
        if (mark) pair[0] |= *mark << 24;
    }
    return scratch(c, pair, 4);
}

static uint32_t compose(uint32_t a, uint32_t b) {
    if (a - 0x1100 < 19 && b - 0x1161 < 21) return 0xac00 + ((a - 0x1100) * 21 + b - 0x1161) * 28;
    if (a - 0xac00 < 11172 && (a - 0xac00) % 28 == 0 && b - 0x11a8 < 27) return a + b - 0x11a7;
    const uint32_t pair[2] = {a, b};
    const uint32_t *found = bsearch(pair, compositions, COUNT(compositions), sizeof *compositions, compare_pairs);
    return found ? found[2] : 0;
}

/* Point `s->same` to the one spelling that stands for all its equivalents. */
static bool find_same(Ctx *c, Sym *s) {
    if (s->same) return true;
    s->same = s;
    bool plain = true;
    /* Below U+0300 nothing combines. */
    for (size_t i = 0; plain && !s->ascii && i < s->size; i++) plain = s->bytes[i] < 0xcc;
    if (s->ascii || plain) return true;
    size_t base = c->scratch_size;
    /* Whole words need an aligned start. */
    while (c->scratch_size % 4) if (!scratch(c, "", 1)) return false;
    size_t start = c->scratch_size;
    for (const uint8_t *p = s->bytes, *end = p + s->size; p < end;)
        if (!decompose(c, next_scalar(&p))) return false;
    uint32_t *text = (uint32_t *)(void *)(c->scratch + start);
    size_t count = (c->scratch_size - start) / 4, out = 0;
    /* Marks after one letter go in the order of their classes; equal ones stay. */
    for (size_t i = 0; i < count;) {
        size_t n = 0, moved = 0;
        while (i + n < count && text[i + n] >> 24) n++;
        if (n > 1) {
            uint32_t *sorted = malloc(n * sizeof *sorted);
            if (!sorted) return no_memory(c);
            size_t starts[256] = {0};
            for (size_t k = 0; k < n; k++) starts[text[i + k] >> 24]++;
            for (size_t k = 0; k < 256; k++) {
                size_t length = starts[k];
                starts[k] = moved;
                moved += length;
            }
            for (size_t k = 0; k < n; k++) sorted[starts[text[i + k] >> 24]++] = text[i + k];
            memcpy(text + i, sorted, n * sizeof *sorted);
            free(sorted);
        }
        i += n + !n;
    }
    /* Join each character with the last letter unless one of its class or a
     * higher one lies between. */
    size_t letter = SIZE_MAX;
    uint32_t last = 0;
    for (size_t i = 0; i < count; i++) {
        uint32_t v = text[i] & 0xffffff, class = text[i] >> 24;
        uint32_t joined = letter != SIZE_MAX && (out == letter + 1 || last < class) ? compose(text[letter], v) : 0;
        if (joined) {
            text[letter] = joined;
            continue;
        }
        if (!class) letter = out;
        last = class;
        text[out++] = v;
    }
    size_t size = 0;
    uint8_t *bytes = arena(c, out * 4);
    if (!bytes) return false;
    for (size_t i = 0; i < out; i++) size += encode_utf8(text[i], bytes + size);
    c->scratch_size = base;
    s->same = intern(c, bytes, size, false);
    if (s->same) s->same->same = s->same;
    return s->same != NULL;
}

/* Collapse repeated keys in place. A key keeps its first position; property
 * lists take the last value, catalogs and binary input the first. */
static size_t unique_keys(Ctx *c, Node *items, size_t count, bool keep_first) {
    size_t out = 0;
    c->stamp++;
    for (size_t i = 0; i < count; i++) {
        Sym *s = key_sym(c, &items[2 * i]);
        if (s->same) s = s->same;
        if (s->stamp == c->stamp) {
            if (!keep_first) items[2 * s->index + 1] = items[2 * i + 1];
            continue;
        }
        s->stamp = c->stamp;
        s->index = (uint32_t)out;
        if (out != i) {
            items[2 * out] = items[2 * i];
            items[2 * out + 1] = items[2 * i + 1];
        }
        out++;
    }
    return out;
}

/* Turn everything pushed since `base` into a container. */
static bool finish_list(Ctx *c, Kind kind, size_t base, bool keep_first, Node *out) {
    size_t n = c->depth - base, raw = n;
    *out = (Node){.kind = (uint8_t)kind};
    if (kind == N_DICT && n) {
        raw = n / 2;
        for (size_t i = 0; c->strict && i < raw; i++)
            if (!find_same(c, c->stack[base + 2 * i].as.string)) return false;
        out->as.list.count = unique_keys(c, c->stack + base, raw, keep_first);
        n = out->as.list.count * 2;
    } else {
        out->as.list.count = n;
    }
    out->extra = (uint32_t)raw;
    if (n) {
        out->as.list.items = arena(c, n * sizeof(Node));
        if (!out->as.list.items) return false;
        memcpy(out->as.list.items, c->stack + base, n * sizeof(Node));
    }
    c->depth = base;
    return true;
}

/* INPUT ENCODINGS */

/* An incomplete last unit is ignored, as the reference does. */
static bool decode_wide(Ctx *c, const uint8_t *p, size_t size, unsigned width, bool big,
                        bool surrogates) {
    size_t n = size / width, used = 0;
    uint8_t *out = arena(c, n * (width == 2 ? 3 : 4) + 1);
    if (!out) return false;
    for (size_t i = 0; i < n; i++) {
        const uint8_t *q = p + i * width;
        uint32_t v = 0;
        for (unsigned k = 0; k < width; k++) v = v << 8 | q[big ? k : width - 1 - k];
        if (width == 2 && v >= 0xd800 && v < 0xdc00 && i + 1 < n) {
            uint32_t low = big ? (uint32_t)(q[2] << 8 | q[3]) : (uint32_t)(q[3] << 8 | q[2]);
            if (low >= 0xdc00 && low < 0xe000) {
                v = 0x10000 + ((v - 0xd800) << 10) + (low - 0xdc00);
                i++;
            }
        }
        if (v > 0x10ffff || (v >= 0xd800 && v < 0xe000 && !surrogates)) {
            c->text = out;
            c->length = used;
            return fail(c, AC_ERR_SYNTAX, used, "invalid UTF-%u in input", width * 8);
        }
        if (v >= 0xd800 && v < 0xe000 && !c->surrogates) {
            c->surrogates = true;
            c->first_surrogate = used;
        }
        used += encode_utf8(v, out + used);
    }
    arena_trim(c, out, used + 1);
    c->text = out;
    c->length = used;
    return true;
}

static bool has_prefix(const uint8_t *p, size_t n, const char *prefix, size_t size) {
    return n >= size && !memcmp(p, prefix, size);
}

/* Encodings the reference accepts for XML and old-style text. */
static bool decode_plist(Ctx *c, const uint8_t *p, size_t n, bool *marked) {
    c->text = p;
    c->length = n;
    c->at = c->depth = 0;
    c->surrogates = false;
    *marked = true;
    if (n > 3 && has_prefix(p, n, "\xef\xbb\xbf", 3)) {
        c->text += 3;
        c->length -= 3;
        return true;
    }
    bool little = has_prefix(p, n, "\xff\xfe\0\0", 4);
    if (n > 4 && (little || has_prefix(p, n, "\0\0\xfe\xff", 4)))
        return n < 8 ? fail(c, AC_ERR_SYNTAX, NO_OFFSET, "truncated UTF-32 input")
                     : decode_wide(c, p + 4, n - 4, 4, !little, false);
    if (n > 3 && has_prefix(p, n, "\xff\xfe", 2)) return decode_wide(c, p + 2, n - 2, 2, false, true);
    if (n > 3 && has_prefix(p, n, "\xfe\xff", 2)) return decode_wide(c, p + 2, n - 2, 2, true, true);
    /* Without a mark the reference drops one unit and assumes little endian. */
    if (n > 3 && (!p[0] || !p[1])) return decode_wide(c, p + 2, n - 2, 2, false, true);
    *marked = false;
    return true;
}

static bool decode_json(Ctx *c, const uint8_t *p, size_t n) {
    c->text = p;
    c->length = n;
    c->at = c->depth = 0;
    c->surrogates = false;
    unsigned width = 0;
    bool big = false;
    size_t skip = 0;
    if (has_prefix(p, n, "\xef\xbb\xbf", 3)) skip = 3;
    else if (has_prefix(p, n, "\0\0\xfe\xff", 4)) skip = width = 4, big = true;
    else if (has_prefix(p, n, "\xff\xfe", 2)) skip = width = 2;
    else if (has_prefix(p, n, "\xfe\xff", 2)) skip = width = 2, big = true;
    else if (n > 4) {
        if (!p[0] && !p[1] && !p[2] && p[3]) width = 4, big = true;
        else if (p[0] && !p[1] && !p[2] && !p[3]) width = 4;
        else if (!p[0] && p[1] && !p[2] && p[3]) width = 2, big = true;
        else if (p[0] && !p[1] && p[2] && !p[3]) width = 2;
    }
    if (!width) {
        c->text += skip;
        c->length -= skip;
        return true;
    }
    return decode_wide(c, p + skip, n - skip, width, big, false);
}

/* NUMBERS */

/* Correctly rounded value of digits[.digits][e[+-]digits], already validated.
 * Handing strtod an integer mantissa keeps the locale's decimal point out of
 * it; 768 digits and a sticky one decide any rounding. */
static double parse_real(const uint8_t *p, const uint8_t *end) {
    static const double powers[] = {1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,
                                    1e8,  1e9,  1e10, 1e11, 1e12, 1e13, 1e14, 1e15,
                                    1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};
    char digits[800];
    size_t n = 0;
    int64_t exponent = 0;
    uint64_t small = 0;
    bool point = false, sticky = false;
    for (; p < end && *p != 'e' && *p != 'E'; p++) {
        if (*p == '.') {
            point = true;
            continue;
        }
        if (n || *p != '0') {
            if (n < 768) {
                digits[n++] = (char)*p;
                if (n <= 15) small = small * 10 + (*p - '0');
            } else {
                sticky |= *p != '0';
                exponent++;
            }
        }
        exponent -= point;
    }
    if (p < end) {
        p++;
        bool negative = *p == '-';
        if (*p == '-' || *p == '+') p++;
        int64_t e = 0;
        for (; p < end; p++)
            if (e < (int64_t)1 << 40) e = e * 10 + (*p - '0');
        exponent += negative ? -e : e;
    }
    if (!n) return 0;
    if (n <= 15 && exponent >= -22 && exponent <= 22)
        return exponent < 0 ? (double)small / powers[-exponent] : (double)small * powers[exponent];
    if (sticky) {
        digits[n++] = '1';
        exponent--;
    }
    if (exponent > 99999) exponent = 99999;
    if (exponent < -99999) exponent = -99999;
    snprintf(digits + n, sizeof digits - n, "e%d", (int)exponent);
    return strtod(digits, NULL);
}

static bool is_digit(unsigned ch) { return ch - '0' < 10; }

static int hex_value(unsigned ch) {
    if (is_digit(ch)) return (int)(ch - '0');
    ch |= 0x20;
    return ch >= 'a' && ch <= 'f' ? (int)(ch - 'a' + 10) : -1;
}

/* XML */

typedef enum {
    T_KEY, T_STRING, T_DICT, T_TRUE, T_FALSE, T_ARRAY, T_INTEGER, T_REAL, T_DATA, T_DATE, T_PLIST
} Tag;

static const struct { const char *name; size_t size; } tag_names[] = {
    {"key", 3}, {"string", 6}, {"dict", 4}, {"true", 4}, {"false", 5}, {"array", 5},
    {"integer", 7}, {"real", 4}, {"data", 4}, {"date", 4}, {"plist", 5}
};

typedef enum { X_FAIL = 0, X_END, X_VALUE, X_KEY } XmlEvent;

static XmlEvent xml_element(Ctx *c, unsigned depth, Node *out);
static bool taggable(const uint8_t *p, size_t n, bool ascii);

static bool xml_space(unsigned ch) { return ch == ' ' || ch == '\n' || ch == '\t' || ch == '\r'; }

static void xml_skip(Ctx *c) {
    while (c->at < c->length && xml_space(c->text[c->at])) c->at++;
}

static bool at_text(const Ctx *c, const char *text, size_t size) {
    return c->length - c->at >= size && !memcmp(c->text + c->at, text, size);
}

static const uint8_t *find(const uint8_t *p, const uint8_t *end, const char *text, size_t size) {
    while ((size_t)(end - p) >= size) {
        p = memchr(p, text[0], (size_t)(end - p) - size + 1);
        if (!p || !memcmp(p, text, size)) return p;
        p++;
    }
    return NULL;
}

static bool xml_skip_to(Ctx *c, size_t start, const char *close, size_t size, const char *what) {
    const uint8_t *p = c->at < c->length
        ? find(c->text + c->at, c->text + c->length, close, size) : NULL;
    if (!p) return fail(c, AC_ERR_SYNTAX, start, "unterminated %s", what);
    c->at = (size_t)(p - c->text) + size;
    return true;
}

static bool xml_close(Ctx *c, Tag tag) {
    size_t start = c->at, n = tag_names[tag].size;
    if (at_text(c, "</", 2)) {
        c->at += 2;
        if (at_text(c, tag_names[tag].name, n)) {
            c->at += n;
            xml_skip(c);
            if (c->at < c->length && c->text[c->at] == '>') {
                c->at++;
                return true;
            }
        }
    }
    return fail(c, AC_ERR_SYNTAX, start, "expected </%s>", tag_names[tag].name);
}

static bool xml_entity(Ctx *c) {
    static const struct { const char *name; size_t size; char value; } named[] = {
        {"&lt;", 4, '<'}, {"&gt;", 4, '>'}, {"&amp;", 5, '&'}, {"&apos;", 6, '\''}, {"&quot;", 6, '"'}
    };
    size_t start = c->at;
    for (size_t i = 0; i < COUNT(named); i++) {
        if (!at_text(c, named[i].name, named[i].size)) continue;
        c->at += named[i].size;
        return scratch(c, &named[i].value, 1);
    }
    if (!at_text(c, "&#", 2)) return fail(c, AC_ERR_SYNTAX, start, "unknown entity");
    c->at += 2;
    unsigned base = 10, digits = 0;
    if (c->at < c->length && c->text[c->at] == 'x') {
        base = 16;
        c->at++;
    }
    uint32_t v = 0;
    for (; c->at < c->length; c->at++, digits++) {
        int d = hex_value(c->text[c->at]);
        if (d < 0 || d >= (int)base) break;
        if (digits == 8) return fail(c, AC_ERR_SYNTAX, start, "character reference is too long");
        v = v * base + (uint32_t)d;
    }
    if (c->at >= c->length || c->text[c->at] != ';')
        return fail(c, AC_ERR_SYNTAX, start, "malformed character reference");
    c->at++;
    if (v > 0x10ffff || (v >= 0xd800 && v < 0xe000))
        return fail(c, AC_ERR_SYNTAX, start, "character reference is not a Unicode scalar");
    return scratch_scalar(c, v);
}

/* Contents of <string>, <key> and <real>, up to the closing tag. `raw` is what
 * the reference uniques strings by: the text before the last corrections. */
static bool xml_text(Ctx *c, Slice *raw, Slice *out, bool *ascii) {
    size_t start = c->at, base = c->scratch_size;
    const uint8_t *end = c->text + c->length;
    const uint8_t *tag = NULL;
    bool copied = false;
    for (;;) {
        const uint8_t *p = c->text + c->at;
        if (!tag || tag < p) tag = memchr(p, '<', (size_t)(end - p));
        const uint8_t *stop = tag;
        if (!stop) return fail(c, AC_ERR_SYNTAX, start, "text runs to the end of the file");
        const uint8_t *amp = memchr(p, '&', (size_t)(stop - p));
        if (amp) stop = amp;
        bool cdata = !amp && stop + 1 < end && stop[1] == '!';
        if (!amp && !cdata && !copied) {
            *out = (Slice){p, (size_t)(stop - p)};
            c->at = (size_t)(stop - c->text);
            break;
        }
        copied = true;
        if (!scratch(c, p, (size_t)(stop - p))) return false;
        c->at = (size_t)(stop - c->text);
        if (amp) {
            if (!xml_entity(c)) return false;
        } else if (cdata) {
            size_t open = c->at;
            if (!at_text(c, "<![CDATA[", 9))
                return fail(c, AC_ERR_SYNTAX, open, "markup is not allowed inside text");
            c->at += 9;
            size_t body = c->at;
            if (!xml_skip_to(c, open, "]]>", 3, "CDATA section")) return false;
            if (!scratch(c, c->text + body, c->at - 3 - body)) return false;
        } else {
            out->bytes = scratch_take(c, base, &out->size);
            if (!out->bytes) return false;
            break;
        }
    }
    *raw = *out;
    size_t bad = repair_text(c, out, false, ascii);
    if (bad < raw->size) return fail(c, AC_ERR_SYNTAX, copied ? start : start + bad, "invalid UTF-8");
    if (has_prefix(out->bytes, out->size, "\xef\xbb\xbf", 3)) {
        out->bytes += 3;
        out->size -= 3;
        utf8_valid(out->bytes, out->size, false, ascii);
    }
    return true;
}

static bool wide_space(uint32_t v, bool real) {
    return v <= 0x20 || v == 0x7f || (v >= 0x2000 && v <= 0x200b) || v == 0x3000 ||
           (real ? v >= 0x80 && v <= 0xa0 : v == 0x205f);
}

static void xml_number_space(Ctx *c) {
    while (c->at < c->length) {
        const uint8_t *p = c->text + c->at;
        bool ascii;
        if (*p >= 0x80 && *p <= 0xa0) {     /* the reference takes a stray byte for a character */
            c->at++;
            continue;
        }
        size_t n = *p < 0x80 ? 1 : *p < 0xe0 ? 2 : 3;
        if (c->length - c->at < n || utf8_valid(p, n, false, &ascii) != n) return;
        if (!wide_space(next_scalar(&p), false)) return;
        c->at += n;
    }
}

static bool xml_integer(Ctx *c, Node *out) {
    xml_number_space(c);
    bool negative = false, any = false, overflow = false;
    if (c->at < c->length && (c->text[c->at] == '+' || c->text[c->at] == '-')) {
        negative = c->text[c->at++] == '-';
        xml_number_space(c);
    }
    unsigned base = 10;
    if (at_text(c, "0x", 2) || at_text(c, "0X", 2)) {
        base = 16;
        c->at += 2;
    }
    size_t start = c->at;
    uint64_t v = 0;
    for (; c->at < c->length; c->at++, any = true) {
        int d = hex_value(c->text[c->at]);
        if (d < 0 || d >= (int)base) break;
        if (v > (UINT64_MAX - (unsigned)d) / base) overflow = true;
        v = v * base + (unsigned)d;
    }
    if (!any || c->at >= c->length || c->text[c->at] != '<')
        return fail(c, AC_ERR_SYNTAX, c->at, "malformed <integer>");
    if (overflow || (negative && v > (uint64_t)1 << 63))
        return fail(c, AC_ERR_SYNTAX, start, "integer is out of range");
    *out = (Node){.kind = N_INT, .as.integer = negative ? 0 - v : v};
    if (negative && v) out->flags = F_NEGATIVE;
    return true;
}

static bool equal_nocase(Slice s, const char *text) {
    size_t n = strlen(text);
    if (s.size != n) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned ch = s.bytes[i];
        if (ch >= 'A' && ch <= 'Z') ch |= 0x20;
        if (ch != (unsigned char)text[i]) return false;
    }
    return true;
}

static bool xml_real(Ctx *c, Node *out) {
    size_t start = c->at;
    Slice raw, s;
    bool ascii;
    if (!xml_text(c, &raw, &s, &ascii)) return false;
    *out = (Node){.kind = N_REAL};
    if (equal_nocase(s, "nan")) {
        out->as.real = NAN;
        return true;
    }
    Slice name = s;
    if (name.size && (name.bytes[0] == '+' || name.bytes[0] == '-')) {
        name.bytes++;
        name.size--;
    }
    if (equal_nocase(name, "inf") || equal_nocase(name, "infinity")) {
        out->as.real = s.bytes[0] == '-' ? -INFINITY : INFINITY;
        return true;
    }
    const uint8_t *p = s.bytes, *end = p + s.size;
    while (p < end) {
        const uint8_t *next = p;
        if (!wide_space(next_scalar(&next), true)) break;
        p = next;
    }
    bool negative = p < end && *p == '-';
    if (p < end && (*p == '+' || *p == '-')) p++;
    const uint8_t *first = p;
    size_t digits = 0;
    for (; p < end && is_digit(*p); p++) digits++;
    if (p < end && *p == '.')
        for (p++; p < end && is_digit(*p); p++) digits++;
    bool good = digits > 0;
    if (good && p < end && (*p == 'e' || *p == 'E')) {
        p++;
        if (p < end && (*p == '+' || *p == '-')) p++;
        good = p < end;
        while (p < end && is_digit(*p)) p++;
    }
    if (!good || p != end) return fail(c, AC_ERR_SYNTAX, start, "malformed <real>");
    double v = parse_real(first, end);
    out->as.real = negative ? -v : v;
    return true;
}

static int64_t floor_div(int64_t a, int64_t b) { return a / b - (a % b < 0); }

static int64_t days_before_year(int64_t y) {
    y--;
    return y * 365 + floor_div(y, 4) - floor_div(y, 100) + floor_div(y, 400);
}

static bool xml_date(Ctx *c, Node *out) {
    size_t start = c->at;
    bool negative = at_text(c, "-", 1);
    c->at += negative;
    uint32_t year = 0;          /* wraps, like the reference */
    size_t first = c->at;
    while (c->at < c->length && is_digit(c->text[c->at])) year = year * 10 + (c->text[c->at++] - '0');
    static const char shape[] = "-00-00T00:00:00Z";
    unsigned field[5] = {0}, k = 0;
    bool good = c->at > first && c->length - c->at >= sizeof shape - 1;
    for (size_t i = 0; good && i < sizeof shape - 1; i++) {
        unsigned ch = c->text[c->at + i];
        if (shape[i] != '0') {
            good = ch == (unsigned char)shape[i];
        } else {
            good = is_digit(ch);
            field[k / 2] = field[k / 2] * 10 + (ch - '0');
            k++;
        }
    }
    if (!good) return fail(c, AC_ERR_SYNTAX, start, "malformed <date>, expected YYYY-MM-DDThh:mm:ssZ");
    c->at += sizeof shape - 1;
    if (negative) year = 0 - year;
    int64_t y = (int64_t)(int32_t)(year - 2001u) + 2001;
    static const int16_t before[] = {0, 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334, 365};
    bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    int64_t days = days_before_year(y) - days_before_year(2001) + (int64_t)field[1] - 1;
    if (field[0] < 14) days += before[field[0]] + (leap && field[0] > 2);
    *out = (Node){.kind = N_DATE};
    out->as.real = (double)(days * 86400 + field[2] * 3600 + field[3] * 60 + field[4]);
    return true;
}

static int base64_value(unsigned ch) {
    if (ch >= 'A' && ch <= 'Z') return (int)(ch - 'A');
    if (ch >= 'a' && ch <= 'z') return (int)(ch - 'a' + 26);
    if (is_digit(ch)) return (int)(ch - '0' + 52);
    return ch == '+' ? 62 : ch == '/' ? 63 : ch == '=' ? 0 : -1;
}

/* The reference skips stray characters and drops an incomplete final group. */
static bool xml_data(Ctx *c, Node *out) {
    const uint8_t *p = c->text + c->at, *end = memchr(p, '<', c->length - c->at);
    if (!end) return fail(c, AC_ERR_SYNTAX, c->at, "unterminated <data>");
    uint8_t *bytes = arena(c, (size_t)(end - p) / 4 * 3 + 3);
    if (!bytes) return false;
    size_t n = 0;
    uint32_t group = 0;
    unsigned count = 0, pad = 0;
    for (; p < end; p++) {
        if (*p > 0x7f)
            return fail(c, AC_ERR_SYNTAX, (size_t)(p - c->text), "invalid character in <data>");
        int v = base64_value(*p);
        if (*p == '=') pad++;
        else if (*p != ' ' && (*p < 9 || *p > 13)) pad = 0;
        if (v < 0) continue;
        group = group << 6 | (uint32_t)v;
        if (++count < 4) continue;
        count = 0;
        bytes[n++] = (uint8_t)(group >> 16);
        if (pad < 2) bytes[n++] = (uint8_t)(group >> 8);
        if (pad < 1) bytes[n++] = (uint8_t)group;
    }
    arena_trim(c, bytes, n);
    c->at = (size_t)(end - c->text);
    *out = (Node){.kind = N_DATA, .as.data = {bytes, n}};
    return true;
}

/* The next child, or X_END in front of a closing tag. */
static XmlEvent xml_content(Ctx *c, unsigned depth, Node *out) {
    for (;;) {
        xml_skip(c);
        if (c->at >= c->length) return X_END;
        size_t start = c->at;
        if (c->text[c->at] != '<' || c->at + 1 >= c->length) {
            fail(c, AC_ERR_SYNTAX, start, "expected a tag");
            return X_FAIL;
        }
        unsigned next = c->text[c->at + 1];
        if (next == '/') return X_END;
        if (next == '?') {
            c->at++;            /* `<?>` is complete here, unlike before the root */
            if (!xml_skip_to(c, start, "?>", 2, "processing instruction")) return X_FAIL;
        } else if (next == '!') {
            if (!at_text(c, "<!--", 4)) {
                fail(c, AC_ERR_SYNTAX, start, "unexpected markup declaration");
                return X_FAIL;
            }
            c->at += 4;
            if (!xml_skip_to(c, start, "-->", 3, "comment")) return X_FAIL;
        } else {
            c->at++;
            return xml_element(c, depth, out);
        }
    }
}

/* Archives write object references as a dictionary with this single key. */
static void xml_uid(Node *dict) {
    if (dict->as.list.count != 1 || !is_text(dict->as.list.items[0].as.string, "CF$UID")) return;
    const Node *v = &dict->as.list.items[1];
    uint32_t uid;
    if (v->kind == N_INT) {
        uid = (uint32_t)v->as.integer;
    } else if (v->kind == N_REAL) {
        /* Small whole reals are stored as integers by the runtime and wrap;
         * all others go through a saturating conversion. */
        double d = v->as.real;
        if (d == trunc(d) && fabs(d) < 0x1p55) uid = (uint32_t)(int64_t)d;
        else uid = isnan(d) ? 0 : d >= INT32_MAX ? INT32_MAX
                 : d <= INT32_MIN ? (uint32_t)INT32_MIN : (uint32_t)(int32_t)d;
    } else {
        return;
    }
    *dict = (Node){.kind = N_UID, .as.integer = uid};
}

static bool xml_container(Ctx *c, Tag tag, unsigned depth, size_t open, Node *out) {
    size_t base = c->depth;
    if (depth >= MAX_DEPTH) return fail(c, AC_ERR_LIMIT, open, "containers are nested too deeply");
    for (;;) {
        Node n;
        xml_skip(c);
        size_t start = c->at;
        XmlEvent e = xml_content(c, depth + 1, &n);
        if (e == X_FAIL) return false;
        if (e == X_END) break;
        if (tag == T_DICT) {
            if (e != X_KEY) return fail(c, AC_ERR_SYNTAX, start, "expected <key> inside <dict>");
            if (!push(c, &n)) return false;
            xml_skip(c);
            start = c->at;
            e = xml_content(c, depth + 1, &n);
            if (e == X_FAIL) return false;
            if (e == X_END) return fail(c, AC_ERR_SYNTAX, start, "missing value for key");
        }
        if (!push(c, &n)) return false;
    }
    if (!xml_close(c, tag) || !finish_list(c, tag == T_DICT ? N_DICT : N_ARRAY, base, false, out))
        return false;
    if (tag == T_DICT) xml_uid(out);
    return true;
}

/* The reference uniques strings of up to 1023 bytes by their raw text. When
 * that is not the final text, the result is an object of its own, except that
 * the runtime has only one instance of a string it can tag. */
static bool xml_string(Ctx *c, Slice raw, Slice text, bool ascii, bool key, Node *out) {
    bool shared = raw.size <= 1023, altered = raw.bytes != text.bytes;
    Sym *same = shared || key ? intern(c, text.bytes, text.size, ascii) : NULL, *s = same;
    if (!same && (shared || key)) return false;
    if (altered && shared && !(text.size && taggable(text.bytes, text.size, ascii))) {
        Sym *source = intern(c, raw.bytes, raw.size, false);
        if (!source) return false;
        s = source->altered;
    }
    if (!s) {
        s = new_sym(c, text.bytes, text.size, ascii);
        if (!s) return false;
        s->same = same;
        if (altered && shared) intern(c, raw.bytes, raw.size, false)->altered = s;
    }
    *out = string_node(s, shared ? F_SHARED : 0);
    return true;
}

static XmlEvent xml_element(Ctx *c, unsigned depth, Node *out) {
    size_t open = c->at - 1, name = c->at;
    const uint8_t *close = memchr(c->text + c->at, '>', c->length - c->at);
    if (!close) {
        fail(c, AC_ERR_SYNTAX, open, "unterminated tag");
        return X_FAIL;
    }
    size_t end = (size_t)(close - c->text), stop = name;
    bool empty = c->text[end - 1] == '/';
    while (stop < end && !xml_space(c->text[stop])) stop++;
    if (stop == end && empty) stop--;
    size_t n = stop - name, tag = 0;
    while (tag < COUNT(tag_names) &&
           (n != tag_names[tag].size || memcmp(c->text + name, tag_names[tag].name, n))) tag++;
    if (tag == COUNT(tag_names)) {
        fail(c, AC_ERR_SYNTAX, open, "unknown tag <%.*s>", (int)(n < 40 ? n : 40), c->text + name);
        return X_FAIL;
    }
    c->at = end + 1;
    if (empty && tag >= T_INTEGER) {
        fail(c, AC_ERR_SYNTAX, open, "empty <%s>", tag_names[tag].name);
        return X_FAIL;
    }
    bool good = true;
    switch ((Tag)tag) {
    case T_KEY:
    case T_STRING: {
        Slice raw = {c->text, 0}, text = raw;
        bool ascii = true;
        if (!empty && (!xml_text(c, &raw, &text, &ascii) || !xml_close(c, (Tag)tag))) return X_FAIL;
        if (!xml_string(c, raw, text, ascii, tag == T_KEY, out)) return X_FAIL;
        return tag == T_KEY ? X_KEY : X_VALUE;
    }
    case T_TRUE:
    case T_FALSE:
        *out = (Node){.kind = N_BOOL, .as.integer = tag == T_TRUE};
        return empty || xml_close(c, (Tag)tag) ? X_VALUE : X_FAIL;
    case T_DICT:
    case T_ARRAY:
        /* The reference turns every <array/> into one constant, but not <dict/>. */
        *out = (Node){.kind = tag == T_DICT ? N_DICT : N_ARRAY, .flags = tag == T_ARRAY && empty ? F_SHARED : 0};
        return empty || xml_container(c, (Tag)tag, depth, open, out) ? X_VALUE : X_FAIL;
    case T_PLIST: {
        Node extra;
        if (depth >= MAX_DEPTH) {
            fail(c, AC_ERR_LIMIT, open, "containers are nested too deeply");
            return X_FAIL;
        }
        XmlEvent e = xml_content(c, depth + 1, out);
        if (e == X_FAIL) return X_FAIL;
        xml_skip(c);
        size_t start = c->at;
        if (e == X_END) {
            fail(c, AC_ERR_SYNTAX, open, "empty <plist>");
            return X_FAIL;
        }
        e = xml_content(c, depth + 1, &extra);
        if (e != X_END) {
            if (e != X_FAIL) fail(c, AC_ERR_SYNTAX, start, "<plist> can only hold one value");
            return X_FAIL;
        }
        return xml_close(c, T_PLIST) ? X_VALUE : X_FAIL;
    }
    case T_INTEGER: good = xml_integer(c, out); break;
    case T_REAL: good = xml_real(c, out); break;
    case T_DATA: good = xml_data(c, out); break;
    case T_DATE: good = xml_date(c, out); break;
    }
    return good && xml_close(c, (Tag)tag) ? X_VALUE : X_FAIL;
}

/* Names the converter knows, in lower case and without punctuation. */
static const char latin1_names[] =
    " 646 ansix341968 ansix341986 ascii ascii7 cp367 cp819 csascii csisolatin1 ibm367 ibm819 iso646irv1991 iso646us "
    "iso88591 iso885911987 isoir100 isoir6 l1 latin1 us usascii windows20127 ";
static const char other_encodings[] =
    " 437 775 850 852 855 857 860 861 862 863 865 866 869 949 950 asmo708 big5 big5hkscs chinese cp1089 cp1250 "
    "cp1251 cp1253 cp1254 cp1255 cp1256 cp1257 cp1258 cp1383 cp437 cp51932 cp737 cp775 cp850 cp851 cp852 cp855 "
    "cp857 cp860 cp861 cp862 cp863 cp864 cp865 cp866 cp866u cp869 cp874 cp878 cp912 cp913 cp914 cp915 cp920 cp921 "
    "cp923 cp932 cp936 cp949 cp950 cp970 cpgr cpis csbig5 csibm855 csibm857 csibm860 csibm861 csibm863 csibm864 "
    "csibm865 csibm866 csibm869 csiso2022jp csiso2022kr csiso58gb231280 csisolatin0 csisolatin2 csisolatin3 "
    "csisolatin4 csisolatin5 csisolatin6 csisolatin9 csisolatinarabic csisolatincyrillic csisolatingreek "
    "csisolatinhebrew cskoi8r cspc775baltic cspc850multilingual cspc862latinhebrew cspc8codepage437 cspcp852 "
    "csshiftjis cyrillic dos862 ecma114 ecma118 elot928 euccn eucjp euckr euctw gb18030 gb2312 gbk greek greek8 "
    "hzgb2312 ibm437 ibm737 ibm775 ibm850 ibm852 ibm855 ibm857 ibm860 ibm861 ibm862 ibm863 ibm864 ibm865 ibm866 "
    "ibm869 ibm874 ibm949 ibm950 iso2022cn iso2022jp iso2022jp1 iso2022jp2 iso2022kr iso885910 iso8859101992 "
    "iso885913 iso885915 iso88592 iso885921987 iso88593 iso885931988 iso88594 iso885941988 iso88595 iso885951988 "
    "iso88596 iso885961987 iso88597 iso885971987 iso88598 iso885981988 iso88599 iso885991989 isoir101 isoir109 "
    "isoir110 isoir126 isoir127 isoir138 isoir144 isoir148 isoir157 johab koi8r koi8u korean ksc5601 ksc56011987 "
    "l10 l2 l3 l4 l5 l6 l9 latin0 latin10 latin2 latin3 latin4 latin5 latin6 latin9 maccentraleurope maccyrillic "
    "ms932 ms936 ms949 ms950 mskanji shiftjis sjis thai tis620 ujis unicode11utf7 utf7 windows10006 windows10007 "
    "windows10029 windows10081 windows1250 windows1251 windows1253 windows1254 windows1255 windows1256 windows1257 "
    "windows1258 windows20866 windows21866 windows28592 windows28593 windows28594 windows28595 windows28596 "
    "windows28597 windows28598 windows28599 windows28603 windows28605 windows437 windows51932 windows51949 "
    "windows54936 windows65000 windows737 windows775 windows850 windows852 windows855 windows857 windows861 "
    "windows862 windows866 windows869 windows874 windows932 windows936 windows949 windows950 xcp1250 xcp1251 "
    "xmacceltic xmaccentraleurroman xmaccroatian xmaccyrillic xmacdevanagari xmacfarsi xmacgaelic xmacgreek "
    "xmacgujarati xmacgurmukhi xmacicelandic xmacinuit xmacjapanese xmackorean xmacromanian xmacromanlatin1 "
    "xmacsimpchinese xmacthai xmactibetan xmactradchinese xmacturkish xmacukrainian xnextstep ";

/* Code pages by number, other than those that are converted. */
static const char other_pages[] =
    " 437 737 775 850 851 852 855 857 860 861 862 863 864 865 866 869 874 932 936 949 950 1250 1251 1253 1254 1255 "
    "1256 1257 1258 1361 10001 10002 10003 10006 10007 10008 10010 10017 10021 10029 10079 10081 10082 20866 21866 "
    "28592 28593 28594 28595 28596 28597 28598 28599 28600 28601 28602 28603 28604 28605 28606 50221 50225 50227 "
    "51932 51936 51949 51950 52936 54936 65000 65973 ";

static bool in_list(const char *list, const char *name) {
    size_t n = strlen(name);
    for (const char *p = list; n && (p = strstr(p, name)); p++)
        if (p[-1] == ' ' && p[n] == ' ') return true;
    return false;
}

/* UTF-8 and Latin-1 with its Windows variant are converted. The others are
 * accepted while the content stays ASCII. */
static bool xml_declared_encoding(Ctx *c) {
    static const uint16_t cp1252[32] = {
        0x20ac, 0, 0x201a, 0x192, 0x201e, 0x2026, 0x2020, 0x2021, 0x2c6, 0x2030, 0x160, 0x2039,
        0x152, 0, 0x17d, 0, 0, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014, 0x2dc,
        0x2122, 0x161, 0x203a, 0x153, 0, 0x17e, 0x178
    };
    const uint8_t *p = c->text + 5, *end = c->text + c->length;
    for (;; p++) {
        if (end - p < 10 || *p == '?' || *p == '>') return true;
        if (!memcmp(p, "encoding=", 9)) break;
    }
    p += 9;
    if (*p != '"' && *p != '\'') return true;
    const uint8_t *close = memchr(p + 1, *p, (size_t)(end - p) - 1);
    if (!close) return true;
    size_t offset = (size_t)(p - c->text), n = 0;
    char name[32];
    bool fits = true;
    for (p++; p < close; p++) {
        unsigned ch = *p;
        if (ch >= 'A' && ch <= 'Z') ch |= 0x20;
        if (n + 1 == sizeof name || ch >= 0x80 || !ch) {
            fits = false;
            break;
        }
        if (!is_digit(ch) && !(ch >= 'a' && ch <= 'z')) continue;
        if (ch == '0' && !(n && is_digit((uint8_t)name[n - 1])) && is_digit(p[1])) continue;
        name[n++] = (char)ch;
    }
    name[n] = 0;
    bool latin1 = in_list(latin1_names, name);
    bool windows = !strcmp(name, "windows1252") || !strcmp(name, "cp1252");
    bool utf8 = in_list(" utf8 unicode11utf8 unicode20utf8 cp1208 windows65001 ", name);
    bool known = latin1 || windows || utf8 || in_list(other_encodings, name);
    const uint8_t *number = c->text + offset + 10;
    if (fits && close >= number && equal_nocase((Slice){number - 9, 9}, "iso-8859-")) {
        /* This prefix makes the reference read just the number that follows. */
        unsigned part = 0;
        while (part < 100 && is_digit(*number)) part = part * 10 + (*number++ - '0');
        known = part && part <= 16;
        latin1 = part == 1;
    }
    const uint8_t *page = c->text + offset + 1;
    size_t prefix = close - page < 8 ? 2 : equal_nocase((Slice){page, 8}, "windows-") ? 8 : 2;
    if (close - page > 2 && (prefix == 8 || equal_nocase((Slice){page, 2}, "cp"))) {
        /* So do these, whatever comes after it, as long as there is such a code page. */
        size_t digits = 0;
        for (page += prefix; *page == ' ' || *page == '\t' || *page == '0';) page++;
        while (digits < 6 && is_digit(page[digits])) digits++;
        memcpy(name, page, digits);
        name[digits] = 0;
        latin1 |= in_list(" 20127 28591 ", name);
        windows |= !strcmp(name, "1252");
        utf8 |= !strcmp(name, "65001");
        known |= latin1 || windows || utf8 || in_list(other_pages, name);
    }
    if (!fits || !known) return fail(c, AC_ERR_SYNTAX, offset, "unsupported encoding");
    if (utf8) return true;
    bool ascii;
    size_t first = utf8_valid(c->text, c->length, false, &ascii);
    if (ascii) return true;
    for (first = 0; c->text[first] < 0x80;) first++;
    if (!latin1 && !windows)
        return fail(c, AC_ERR_SYNTAX, first, "non-ASCII text in an unsupported encoding");
    if (c->length > SIZE_MAX / 3) return no_memory(c);
    uint8_t *out = arena(c, c->length * 3);
    if (!out) return false;
    size_t used = 0;
    for (size_t i = 0; i < c->length; i++) {
        uint32_t v = c->text[i];
        if (windows && v >= 0x80 && v < 0xa0 && !(v = cp1252[v - 0x80]))
            return fail(c, AC_ERR_SYNTAX, i, "byte is undefined in the declared encoding");
        used += encode_utf8(v, out + used);
    }
    arena_trim(c, out, used);
    c->text = out;
    c->length = used;
    return true;
}

static bool parse_xml(Ctx *c, bool marked, Node *out) {
    if (!marked && at_text(c, "<?xml", 5) && !xml_declared_encoding(c)) return false;
    for (;;) {
        xml_skip(c);
        size_t start = c->at;
        if (c->length - c->at < 2 || c->text[c->at] != '<')
            return fail(c, AC_ERR_SYNTAX, start, "expected an XML element");
        c->at++;
        if (c->text[c->at] == '?') {
            c->at++;
            if (!xml_skip_to(c, start, "?>", 2, "processing instruction")) return false;
        } else if (c->text[c->at] == '!') {
            c->at++;
            if (at_text(c, "--", 2)) {
                c->at += 3;     /* one byte further than inside elements, like the reference */
                if (!xml_skip_to(c, start, "-->", 3, "comment")) return false;
                continue;
            }
            if (!at_text(c, "DOCTYPE", 7))
                return fail(c, AC_ERR_SYNTAX, start, "unexpected markup declaration");
            while (c->at < c->length && c->text[c->at] != '>' && c->text[c->at] != '[') c->at++;
            if (c->at >= c->length) return fail(c, AC_ERR_SYNTAX, start, "unterminated DOCTYPE");
            if (c->text[c->at] == '[')
                return fail(c, AC_ERR_SYNTAX, c->at, "internal DTD subsets are not supported");
            c->at++;
        } else {
            /* Whatever follows the root is ignored, malformed or not. */
            if (xml_element(c, 0, out) == X_FAIL) return false;
            return !c->surrogates || c->first_surrogate >= c->at ||
                   fail(c, AC_ERR_SYNTAX, c->first_surrogate, "lone surrogate in UTF-16 input");
        }
    }
}

/* OLD-STYLE TEXT AND .STRINGS */

/* An array forgives an element that fails right in front of ')', so where the
 * cursor stops after a failure is part of the grammar. */

static bool text_line_break(const Ctx *c, size_t at) {
    return c->length - at >= 3 && c->text[at] == 0xe2 && c->text[at + 1] == 0x80 &&
           (c->text[at + 2] == 0xa8 || c->text[at + 2] == 0xa9);
}

/* Skip space and comments; false at the end of the input. */
static bool text_skip(Ctx *c) {
    const uint8_t *t = c->text;
    while (c->at < c->length) {
        unsigned ch = t[c->at];
        if (ch == ' ' || (ch >= 9 && ch <= 13)) {
            c->at++;
        } else if (ch == 0xe2 && text_line_break(c, c->at)) {
            c->at += 3;
        } else if (ch != '/' || c->at + 1 >= c->length) {
            return true;
        } else if (t[c->at + 1] == '/') {
            c->at += 2;
            while (c->at < c->length && t[c->at] != '\n' && t[c->at] != '\r' && !text_line_break(c, c->at))
                c->at++;
        } else if (t[c->at + 1] == '*') {
            const uint8_t *p = find(t + c->at + 2, t + c->length, "*/", 2);
            c->at = p ? (size_t)(p - t) + 2 : c->length;
        } else {
            return true;
        }
    }
    return false;
}

static bool text_at(Ctx *c, unsigned ch) { return text_skip(c) && c->text[c->at] == ch; }

static bool text_plain(unsigned ch) {
    return is_digit(ch) || ((ch | 0x20) >= 'a' && (ch | 0x20) <= 'z') || ch == '_' || ch == '$' ||
           (ch >= '-' && ch <= ':');
}

/* Join surrogate pairs that escapes placed next to each other. */
static size_t join_surrogates(uint8_t *p, size_t n) {
    size_t out = 0;
    for (size_t i = 0; i < n;) {
        if (n - i >= 6 && p[i] == 0xed && p[i + 1] >= 0xa0 && p[i + 1] < 0xb0 &&
            p[i + 3] == 0xed && p[i + 4] >= 0xb0) {
            const uint8_t *q = p + i;
            uint32_t high = next_scalar(&q), low = next_scalar(&q);
            uint8_t joined[4];
            encode_utf8(0x10000 + ((high - 0xd800) << 10) + (low - 0xdc00), joined);
            memcpy(p + out, joined, 4);
            out += 4;
            i += 6;
        } else {
            p[out++] = p[i++];
        }
    }
    return out;
}

static bool text_escape(Ctx *c, bool *surrogate) {
    /* Octal escapes above 177 name characters of a legacy 8-bit encoding. */
    static const uint16_t legacy[] = {
        0xa0, 0xc0, 0xc1, 0xc2, 0xc3, 0xc4, 0xc5, 0xc7, 0xc8, 0xc9, 0xca, 0xcb, 0xcc, 0xcd, 0xce, 0xcf,
        0xd0, 0xd1, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd9, 0xda, 0xdb, 0xdc, 0xdd, 0xde, 0xb5, 0xd7, 0xf7,
        0xa9, 0xa1, 0xa2, 0xa3, 0x2044, 0xa5, 0x192, 0xa7, 0xa4, 0x2019, 0x201c, 0xab, 0x2039, 0x203a,
        0xfb01, 0xfb02, 0xae, 0x2013, 0x2020, 0x2021, 0xb7, 0xa6, 0xb6, 0x2022, 0x201a, 0x201e, 0x201d,
        0xbb, 0x2026, 0x2030, 0xac, 0xbf, 0xb9, 0x2cb, 0xb4, 0x2c6, 0x2dc, 0xaf, 0x2d8, 0x2d9, 0xa8,
        0xb2, 0x2da, 0xb8, 0xb3, 0x2dd, 0x2db, 0x2c7, 0x2014, 0xb1, 0xbc, 0xbd, 0xbe, 0xe0, 0xe1, 0xe2,
        0xe3, 0xe4, 0xe5, 0xe7, 0xe8, 0xe9, 0xea, 0xeb, 0xec, 0xc6, 0xed, 0xaa, 0xee, 0xef, 0xf0, 0xf1,
        0x141, 0xd8, 0x152, 0xba, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xe6, 0xf9, 0xfa, 0xfb, 0x131, 0xfc,
        0xfd, 0x142, 0xf8, 0x153, 0xdf, 0xfe, 0xff
    };
    size_t start = c->at - 1;
    unsigned ch = c->text[c->at++];
    if (ch >= '0' && ch <= '7') {
        unsigned v = ch - '0';
        for (int k = 1; k < 3 && c->at < c->length && (c->text[c->at] & 0xf8) == '0'; k++)
            v = v * 8 + (c->text[c->at++] - '0');
        v &= 0xff;
        if (v >= 0x80 + COUNT(legacy)) return fail(c, AC_ERR_SYNTAX, start, "octal escape has no character");
        return scratch_scalar(c, v < 0x80 ? v : legacy[v - 0x80]);
    }
    if (ch == 'U') {
        uint32_t v = 0;
        int digits = 0, d;
        while (digits < 4 && c->at < c->length && (d = hex_value(c->text[c->at])) >= 0) {
            v = v << 4 | (uint32_t)d;
            c->at++;
            digits++;
        }
        if (!digits) return fail(c, AC_ERR_SYNTAX, start, "\\U needs hexadecimal digits");
        *surrogate |= v >= 0xd800 && v < 0xe000;
        return scratch_scalar(c, v);
    }
    static const char from[] = "abfnrtv", to[] = "\a\b\f\n\r\t\v";
    const char *p = memchr(from, (int)ch, sizeof from - 1);
    uint8_t b = p ? (uint8_t)to[p - from] : (uint8_t)ch;
    return scratch(c, &b, 1);
}

/* A key or string value. Without one here, returns false and records nothing. */
static bool text_string(Ctx *c, Node *out) {
    if (!text_skip(c)) return false;
    const uint8_t *t = c->text;
    size_t start = c->at, base = c->scratch_size, size;
    unsigned quote = t[start];
    const uint8_t *bytes;
    if (quote == '"' || quote == '\'') {
        size_t from = ++c->at;
        bool copied = false, surrogate = c->surrogates;
        for (;;) {
            while (c->at < c->length && t[c->at] != quote && t[c->at] != '\\') c->at++;
            if (c->at + (c->at < c->length && t[c->at] == '\\') >= c->length) {
                /* The search starts over behind the quote, unless a backslash ends the input. */
                c->at = c->at < c->length ? c->length : start + 1;
                c->scratch_size = base;
                return fail(c, AC_ERR_SYNTAX, start, "unterminated string");
            }
            bool done = t[c->at] == quote;
            if (done && !copied) break;
            copied = true;
            if (!scratch(c, t + from, c->at - from)) return false;
            c->at++;
            if (done) break;
            if (!text_escape(c, &surrogate)) {
                c->scratch_size = base;
                return false;
            }
            from = c->at;
        }
        if (copied) {
            if (surrogate) c->scratch_size = base + join_surrogates(c->scratch + base, c->scratch_size - base);
            bytes = scratch_take(c, base, &size);
            if (!bytes) return false;
        } else {
            bytes = t + from;
            size = c->at++ - from;
        }
    } else {
        while (c->at < c->length && text_plain(t[c->at])) c->at++;
        bytes = t + start;
        size = c->at - start;
        if (!size) return false;
    }
    bool ascii;
    utf8_valid(bytes, size, true, &ascii);
    Sym *s = intern(c, bytes, size, ascii);
    if (!s) return false;
    *out = string_node(s, F_SHARED);
    return true;
}

/* The value of the digit at the cursor, which moves past it, or -1. The
 * reference looks at the low byte of a character only. */
static int text_digit(Ctx *c) {
    if (c->at >= c->length) return -1;
    const uint8_t *p = c->text + c->at;
    uint32_t v = next_scalar(&p);
    int digit = v < 0x10000 ? hex_value(v & 0xff) : -1;
    if (digit >= 0) c->at = (size_t)(p - c->text);
    return digit;
}

static bool text_data(Ctx *c, Node *out) {
    size_t base = c->scratch_size, start = c->at - 1;
    const char *message = "unterminated data";
    while (c->at < c->length) {
        unsigned ch = c->text[c->at];
        int high, low;
        if (ch == '>') {
            c->at++;
            *out = (Node){.kind = N_DATA};
            out->as.data.bytes = scratch_take(c, base, &out->as.data.size);
            return out->as.data.bytes != NULL;
        }
        if (xml_space(ch)) {
            c->at++;
        } else if (text_line_break(c, c->at)) {
            c->at += 3;
        } else if ((high = text_digit(c)) >= 0) {
            low = text_digit(c);
            if (low < 0) {
                message = "data needs pairs of hexadecimal digits";
                start = c->at;
                break;
            }
            uint8_t b = (uint8_t)(high << 4 | low);
            if (!scratch(c, &b, 1)) return false;
        } else {
            message = "invalid character in data";
            start = c->at;
            break;
        }
    }
    c->scratch_size = base;
    return fail(c, AC_ERR_SYNTAX, start, "%s", message);
}

static bool text_value(Ctx *c, unsigned depth, Node *out);

/* The entries of a dictionary, ending where no key can be read. */
static bool text_body(Ctx *c, unsigned depth, Node *out) {
    size_t base = c->depth;
    Node key, value;
    while (text_string(c, &key)) {
        bool more = text_skip(c);
        if (more && c->text[c->at] == ';') {
            value = key;
        } else if (more && c->text[c->at] == '=') {
            c->at++;
            if (!text_value(c, depth, &value)) goto bad;
        } else {
            fail(c, AC_ERR_SYNTAX, c->at, "expected '=' or ';' after key");
            goto bad;
        }
        if (!push(c, &key) || !push(c, &value)) goto bad;
        if (!text_at(c, ';')) {
            fail(c, AC_ERR_SYNTAX, c->at, "expected ';' after value");
            goto bad;
        }
        c->at++;
        recover(c);
    }
    if (c->failure.error.status == AC_ERR_MEMORY) goto bad;
    return finish_list(c, N_DICT, base, false, out);
bad:
    c->depth = base;
    return false;
}

static bool text_array(Ctx *c, unsigned depth, Node *out) {
    size_t base = c->depth;
    Node n;
    while (text_value(c, depth, &n)) {
        if (!push(c, &n)) return false;
        recover(c);
        if (!text_at(c, ',')) break;
        c->at++;
    }
    if (c->failure.error.status == AC_ERR_MEMORY) return false;
    if (text_at(c, ')')) {
        c->at++;
        recover(c);
        return finish_list(c, N_ARRAY, base, false, out);
    }
    if (!failed(c)) fail(c, AC_ERR_SYNTAX, c->at, "expected ',' or ')' in array");
    c->depth = base;
    return false;
}

static bool text_value(Ctx *c, unsigned depth, Node *out) {
    if (depth > MAX_DEPTH) return fail(c, AC_ERR_LIMIT, c->at, "values are nested too deeply");
    if (!text_skip(c)) return fail(c, AC_ERR_SYNTAX, c->at, "expected a value before the end of the file");
    size_t start = c->at;
    switch (c->text[start]) {
    case '{':
        c->at++;
        recover(c);
        if (!text_body(c, depth + 1, out)) return false;
        if (!text_at(c, '}'))
            return failed(c) ? false : fail(c, AC_ERR_SYNTAX, c->at, "expected a key or '}'");
        c->at++;
        return recover(c);
    case '(':
        c->at++;
        recover(c);
        return text_array(c, depth + 1, out);
    case '<':
        c->at++;
        return text_data(c, out);
    default:
        recover(c);
        if (text_string(c, out)) return true;
        return failed(c) ? false : fail(c, AC_ERR_SYNTAX, start, "expected a value");
    }
}

static bool parse_text(Ctx *c, Node *out) {
    bool ascii;
    Slice text = {c->text, c->length};
    size_t bad = repair_text(c, &text, c->surrogates, &ascii);
    if (bad < c->length) return fail(c, AC_ERR_SYNTAX, bad, "invalid UTF-8");
    c->text = text.bytes;
    c->length = text.size;
    if (!text_skip(c)) {
        *out = (Node){.kind = N_DICT};
        return true;
    }
    if (!text_value(c, 0, out)) return false;
    if (!text_skip(c)) return true;
    if (out->kind != N_STRING)
        return fail(c, AC_ERR_SYNTAX, c->at, "unexpected content after the root value");
    /* Not one string, so a dictionary without braces. Whatever follows its
     * last entry is ignored, as the reference does. */
    c->at = 0;
    return text_body(c, 1, out) && recover(c);
}

/* JSON */

/* Fingerprints of those constants, at the end of this file: the top byte
 * selects a range, the rest are sorted and take four digits each. */
static const uint16_t constant_index[257];
static const char constant_prints[24712 * 4 + 1];

static unsigned print_digit(char ch) {
    return ch >= 'a' ? (unsigned)(ch - 'a' + 26) : ch >= 'A' ? (unsigned)(ch - 'A') : ch == '+' ? 62 : ch == '/' ? 63
                                                                                        : (unsigned)(ch - '0' + 52);
}

/* Whether the runtime has one instance of a string however often it is made: a
 * short one that fits in a pointer, or one that the platform keeps as a
 * constant. */
static bool taggable(const uint8_t *p, size_t n, bool ascii) {
    static const char alphabet[] = "eilotrm.apdnsIc ufkMShjTRxgC4013bDNvwyUL2O856P-B79AFKEWV_zGJ/HYX";
    if (!ascii || memchr(p, 0, n)) return false;
    if (n <= 7) return true;
    if (n <= 11) {
        size_t i = 0, letters = n <= 9 ? 64 : 32;
        while (i < n && memchr(alphabet, p[i], letters)) i++;
        if (i == n) return true;
    }
    uint64_t h = 0xcbf29ce484222325u;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001b3u;
    uint32_t print = (uint32_t)(h ^ h >> 32), low = constant_index[print >> 24], high = constant_index[(print >> 24) + 1];
    while (low < high) {
        uint32_t middle = low + (high - low) / 2, v = 0;
        for (int k = 0; k < 4; k++) v = v << 6 | print_digit(constant_prints[4 * middle + k]);
        if (v == (print & 0xffffff)) return true;
        if (v > (print & 0xffffff)) high = middle;
        else low = middle + 1;
    }
    return false;
}

/* The converter keeps recent literals in a direct-mapped cache; a value found
 * there is a private copy that never shares an object. The slot also depends on
 * the character that ends the literal, so 'v' and "v" are strangers, unless that
 * is a line break. */
static bool json_cached(Ctx *c, const uint8_t *p, size_t n) {
    uint32_t h = 0x811c9dc5u;
    size_t end = p[n] == '\n' || p[n] == '\r' ? n : n + 1;
    for (size_t i = 0; i < end;) {
        h = (h ^ p[i]) * 0x01000193u;
        unsigned next = p[i] == '\\' && i + 1 < n ? p[i + 1] : 0;
        bool pair = next == '\r' && i + 2 < n && p[i + 2] == '\n';
        i += p[i] != '\\' ? 1 : next == 'u' ? 6 : next == 'x' ? 4 : pair ? 3 : 2;
    }
    Slice *slot = &c->recent[h & 255];
    if (slot->size == n && !memcmp(slot->bytes, p, n)) return true;
    *slot = (Slice){p, n};
    return false;
}

static bool json_skip(Ctx *c) {
    const uint8_t *t = c->text;
    while (c->at < c->length) {
        unsigned ch = t[c->at];
        /* The converter tests bytes, so half of some letters counts as a no-break space. */
        if (ch == ' ' || ch == '\n' || ch == '\r' || ch == '\t' ||
            (!c->strict && (ch == 11 || ch == 12 || ch == 0xa0))) {
            c->at++;
        } else if (c->strict || ch != '/' || c->at + 1 >= c->length) {
            return true;
        } else if (t[c->at + 1] == '/') {
            while (c->at < c->length && t[c->at] != '\n' && t[c->at] != '\r') c->at++;
        } else if (t[c->at + 1] == '*') {
            const uint8_t *p = find(t + c->at + 2, t + c->length, "*/", 2);
            if (!p) return fail(c, AC_ERR_SYNTAX, c->at, "unterminated comment");
            c->at = (size_t)(p - t) + 2;
        } else {
            return true;
        }
    }
    return true;
}

static int json_peek(const Ctx *c) { return c->at < c->length ? c->text[c->at] : -1; }

static bool json_hex(Ctx *c, unsigned digits, uint32_t *v) {
    *v = 0;
    for (; digits; digits--, c->at++) {
        int d = c->at < c->length ? hex_value(c->text[c->at]) : -1;
        if (d < 0) return fail(c, AC_ERR_SYNTAX, c->at, "expected a hexadecimal digit");
        *v = *v << 4 | (uint32_t)d;
    }
    return true;
}

static bool json_escape(Ctx *c) {
    static const char from[] = "\"\\/bfnrt'\n\r", to[] = "\"\\/\b\f\n\r\t'\n\n";
    size_t start = c->at++;
    int ch = json_peek(c);
    if (ch < 0) return fail(c, AC_ERR_SYNTAX, start, "unterminated string");
    c->at++;
    const char *p = memchr(from, ch, c->strict ? 8 : sizeof from - 1);
    if (p) {
        if (ch == '\r' && json_peek(c) == '\n') c->at++;
        return scratch(c, &to[p - from], 1);
    }
    uint32_t v, low;
    if (ch == 'x' && !c->strict) {
        if (!json_hex(c, 2, &v)) return false;
        if (!v) return fail(c, AC_ERR_SYNTAX, start, "escaped NUL is not allowed");
        /* A raw byte: the finished string must still be valid UTF-8. */
        uint8_t b = (uint8_t)v;
        return scratch(c, &b, 1);
    }
    if (ch != 'u') return fail(c, AC_ERR_SYNTAX, start, "invalid escape sequence");
    if (!json_hex(c, 4, &v)) return false;
    if (!v && !c->strict) return fail(c, AC_ERR_SYNTAX, start, "escaped NUL is not allowed");
    if (v >= 0xd800 && v < 0xe000) {
        low = 0;
        if (v < 0xdc00 && at_text(c, "\\u", 2)) {
            c->at += 2;
            if (!json_hex(c, 4, &low)) return false;
        }
        if (low < 0xdc00 || low >= 0xe000)
            return fail(c, AC_ERR_SYNTAX, start, "unpaired surrogate in escape sequence");
        v = 0x10000 + ((v - 0xd800) << 10) + (low - 0xdc00);
    }
    return scratch_scalar(c, v);
}

/* What an unquoted key may start with outside ASCII, which is what the platform's
 * character tables call letters and letter numbers: the distances from one end
 * of a range to the next, found by trying every code point. */
static const uint16_t letter_steps[] = {
    170, 1, 10, 1, 4, 1, 5, 23, 1, 31, 1, 458, 4, 12, 15, 4, 7, 1, 1, 1, 129, 5, 1, 2, 2, 4, 1, 1, 6, 1, 1, 3,
    1, 1, 1, 20, 1, 83, 1, 139, 8, 166, 1, 38, 2, 1, 7, 40, 71, 27, 4, 4, 46, 42, 35, 2, 1, 99, 1, 1, 15, 2, 7,
    2, 10, 3, 2, 1, 16, 1, 1, 30, 29, 89, 11, 1, 24, 33, 9, 2, 4, 1, 69, 25, 8, 10, 5, 24, 1, 7, 17, 41, 58, 54,
    3, 1, 18, 1, 7, 10, 15, 16, 4, 8, 2, 2, 2, 22, 1, 7, 1, 1, 3, 4, 3, 1, 16, 1, 13, 2, 1, 3, 14, 2, 10, 1, 8,
    6, 4, 2, 2, 22, 1, 7, 1, 2, 1, 2, 1, 2, 31, 4, 1, 1, 19, 3, 16, 9, 1, 3, 1, 22, 1, 7, 1, 2, 1, 5, 3, 1, 18,
    1, 16, 1, 23, 1, 11, 8, 2, 2, 2, 22, 1, 7, 1, 2, 1, 5, 3, 1, 30, 2, 1, 3, 15, 1, 17, 1, 1, 6, 3, 3, 1, 4, 3,
    2, 1, 1, 1, 3, 2, 2, 3, 3, 3, 12, 22, 1, 52, 8, 1, 3, 1, 23, 1, 16, 3, 1, 26, 3, 1, 2, 3, 1, 30, 1, 4, 8, 1,
    3, 1, 23, 1, 10, 1, 5, 3, 1, 30, 3, 2, 1, 15, 2, 17, 9, 1, 3, 1, 41, 2, 1, 16, 1, 5, 3, 8, 3, 24, 6, 5, 18,
    3, 24, 1, 9, 1, 1, 2, 7, 58, 48, 1, 2, 12, 7, 58, 2, 1, 1, 1, 5, 1, 24, 1, 1, 1, 10, 1, 2, 9, 1, 2, 5, 1, 1,
    21, 5, 31, 1, 63, 8, 1, 36, 27, 5, 115, 43, 20, 1, 16, 6, 4, 4, 3, 1, 3, 2, 7, 3, 4, 13, 12, 1, 18, 37, 1,
    1, 5, 1, 2, 43, 1, 333, 1, 4, 2, 7, 1, 1, 1, 4, 3, 40, 1, 4, 2, 33, 1, 4, 2, 7, 1, 1, 1, 4, 2, 15, 1, 57, 1,
    4, 2, 67, 37, 16, 17, 85, 2, 6, 3, 620, 2, 17, 1, 26, 6, 74, 3, 11, 7, 18, 13, 19, 14, 18, 15, 12, 1, 3, 15,
    52, 35, 1, 4, 1, 99, 57, 7, 5, 2, 34, 1, 1, 5, 70, 10, 31, 49, 30, 2, 5, 11, 44, 4, 26, 54, 23, 10, 52, 82,
    1, 93, 47, 17, 8, 54, 30, 13, 2, 10, 44, 26, 36, 41, 3, 10, 36, 2, 11, 5, 43, 2, 3, 41, 4, 1, 6, 1, 2, 3, 1,
    5, 192, 64, 278, 2, 6, 3, 37, 2, 6, 2, 8, 1, 1, 1, 1, 1, 1, 1, 31, 2, 53, 1, 7, 1, 1, 3, 3, 1, 7, 3, 4, 2,
    6, 5, 12, 5, 3, 1, 7, 116, 1, 13, 1, 16, 13, 101, 1, 4, 1, 2, 10, 1, 1, 3, 5, 6, 1, 1, 1, 1, 1, 1, 4, 1, 11,
    2, 4, 5, 5, 4, 1, 18, 40, 2679, 229, 6, 4, 3, 2, 12, 38, 1, 1, 5, 1, 2, 56, 7, 1, 16, 23, 10, 6, 1, 7, 1, 7,
    1, 7, 1, 7, 1, 7, 1, 7, 1, 7, 80, 1, 469, 3, 25, 9, 7, 5, 2, 5, 4, 86, 6, 94, 1, 4, 5, 43, 1, 94, 18, 31,
    48, 16, 512, 6592, 64, 22157, 67, 46, 2, 269, 3, 17, 9, 2, 20, 47, 16, 31, 3, 79, 39, 10, 1, 103, 2, 82, 20,
    131, 14, 50, 62, 6, 3, 1, 1, 2, 11, 28, 10, 23, 26, 28, 7, 47, 28, 1, 17, 4, 1, 10, 10, 5, 1, 41, 23, 3, 1,
    8, 21, 22, 3, 1, 3, 50, 1, 1, 3, 2, 2, 5, 2, 1, 1, 1, 24, 3, 3, 10, 7, 3, 12, 6, 2, 6, 2, 6, 10, 6, 1, 7, 1,
    43, 1, 14, 6, 115, 29, 11172, 12, 23, 4, 49, 8326, 1, 23, 5, 3, 6, 16, 1, 8, 22, 41, 366, 2, 106, 38, 7, 12,
    5, 5, 1, 1, 10, 1, 13, 1, 5, 1, 1, 1, 2, 1, 2, 1, 108, 33, 363, 18, 64, 2, 54, 40, 12, 116, 5, 1, 135, 36,
    26, 6, 26, 11, 89, 3, 6, 2, 6, 2, 6, 2, 3, 35, 12, 1, 26, 1, 19, 1, 2, 1, 15, 2, 14, 34, 123, 69, 53, 267,
    29, 4, 48, 47, 33, 12, 30, 5, 38, 10, 30, 3, 35, 4, 8, 1, 5, 42, 158, 18, 36, 4, 36, 4, 40, 8, 52, 12, 11,
    1, 15, 1, 7, 1, 2, 1, 11, 1, 15, 1, 7, 1, 2, 3, 52, 12, 311, 9, 22, 11, 7, 24, 6, 1, 42, 1, 9, 133, 22, 11,
    22, 9, 31, 66, 18, 1, 2, 10, 22, 11, 25, 6, 26, 38, 56, 6, 2, 64, 1, 15, 4, 1, 3, 1, 29, 43, 28, 3, 29, 35,
    8, 1, 28, 27, 54, 10, 22, 11, 18, 13, 18, 110, 73, 55, 51, 13, 51, 13, 36, 38, 28, 9, 23, 250, 42, 6, 2, 16,
    6, 56, 29, 10, 1, 8, 22, 42, 18, 46, 21, 28, 22, 12, 53, 57, 2, 2, 1, 13, 45, 32, 25, 26, 36, 29, 1, 2, 1,
    8, 35, 3, 1, 12, 48, 14, 4, 21, 1, 1, 1, 35, 18, 1, 25, 19, 2, 63, 7, 1, 1, 1, 4, 1, 15, 1, 10, 7, 47, 38,
    8, 2, 2, 2, 22, 1, 7, 1, 2, 1, 5, 3, 1, 18, 1, 12, 5, 30, 10, 1, 1, 2, 1, 1, 38, 1, 1, 25, 1, 1, 1, 44, 53,
    18, 4, 20, 3, 30, 48, 20, 2, 1, 1, 184, 47, 41, 4, 36, 48, 20, 1, 59, 43, 13, 1, 71, 27, 37, 7, 346, 64, 30,
    8, 2, 1, 2, 8, 1, 2, 1, 24, 15, 1, 1, 1, 95, 7, 2, 39, 16, 1, 1, 1, 28, 1, 10, 40, 7, 1, 21, 1, 11, 46, 19,
    1, 18, 73, 199, 33, 31, 9, 1, 37, 17, 1, 49, 30, 112, 7, 1, 2, 1, 38, 21, 1, 26, 5, 1, 2, 1, 32, 14, 1, 23,
    44, 261, 18, 15, 1, 1, 13, 1, 34, 124, 1, 79, 922, 102, 111, 17, 196, 2636, 97, 15, 1072, 17, 6, 26, 3994,
    5, 583, 6841, 30, 1826, 505, 7, 31, 17, 79, 17, 30, 18, 48, 16, 4, 31, 21, 5, 19, 432, 45, 211, 64, 33, 24,
    2, 25, 44, 75, 5, 1, 66, 14, 64, 1, 1, 1, 14, 5, 9, 7382, 41, 32, 97, 115, 8701, 4, 1, 7, 1, 2, 1, 291, 15,
    1, 29, 3, 2, 1, 14, 4, 8, 396, 2308, 107, 5, 13, 3, 9, 7, 10, 5990, 85, 1, 71, 1, 3, 1, 1, 2, 2, 2, 4, 1,
    12, 1, 1, 1, 7, 1, 65, 1, 4, 2, 8, 1, 7, 1, 28, 1, 4, 1, 5, 1, 1, 3, 7, 1, 340, 2, 25, 1, 25, 1, 31, 1, 25,
    1, 31, 1, 25, 1, 31, 1, 25, 1, 31, 1, 25, 1, 8, 1844, 31, 6, 6, 261, 62, 146, 45, 10, 7, 16, 1, 321, 30, 18,
    44, 484, 28, 228, 30, 2, 1, 207, 31, 2, 2, 1, 2, 1, 7, 2, 5, 9, 2, 225, 6, 1, 4, 1, 2, 1, 15, 65, 133, 59,
    68, 7, 1, 1204, 4, 1, 30, 1, 1, 2, 1, 1, 10, 1, 4, 1, 1, 1, 1, 6, 1, 4, 1, 1, 1, 1, 1, 1, 3, 1, 2, 1, 1, 2,
    1, 1, 1, 1, 1, 1, 1, 1, 4, 1, 1, 2, 4, 1, 7, 1, 4, 1, 4, 1, 1, 1, 10, 1, 17, 5, 3, 1, 5, 1, 17, 8516, 38625,
    31, 10158, 2, 7473, 15, 622, 2530, 478, 1506, 4939, 5, 8490
};

/* Whether `v` is inside one of the ranges that such distances make. */
static bool in_steps(const uint16_t *steps, size_t count, uint32_t v) {
    uint32_t edge = 0;
    size_t i = 0;
    while (i < count && (edge += steps[i]) <= v) i++;
    return i & 1;
}

static bool json_key_start(uint32_t v) {
    if (v < 0x80) return ((v | 0x20) >= 'a' && (v | 0x20) <= 'z') || v == '$' || v == '_' || v == '\\';
    return in_steps(letter_steps, COUNT(letter_steps), v);
}

static bool json_string(Ctx *c, bool key, Node *out) {
    const uint8_t *t = c->text;
    size_t start = c->at, base = c->scratch_size;
    int quote = json_peek(c);
    bool quoted = quote == '"' || (quote == '\'' && !c->strict), copied = false, ascii;
    if (quoted) {
        c->at++;
    } else {
        size_t n = quote < 0x80 ? 1 : quote < 0xe0 ? 2 : quote < 0xf0 ? 3 : 4;
        const uint8_t *p = t + c->at;
        if (c->strict || !key || quote < 0 || c->length - c->at < n ||
            utf8_valid(p, n, false, &ascii) != n || !json_key_start(next_scalar(&p)))
            return fail(c, AC_ERR_SYNTAX, start, key ? "expected a key" : "expected a value");
    }
    size_t raw = c->at, from = raw;
    for (;; c->at++) {
        int ch = json_peek(c);
        if (ch < 0) return fail(c, AC_ERR_SYNTAX, start, "unterminated string");
        if (quoted ? ch == quote
                   : ch == ' ' || ch == ':' || ch == '\n' || ch == '\r' || ch == 0xa0 ||
                     at_text(c, "/*", 2) || at_text(c, "//", 2)) break;
        if (ch < 0x20) return fail(c, AC_ERR_SYNTAX, c->at, "unescaped control character in string");
        if (ch != '\\') continue;
        copied = true;
        if (!scratch(c, t + from, c->at - from) || !json_escape(c)) return false;
        from = c->at--;
    }
    size_t raw_size = c->at - raw;
    Slice text = {t + raw, raw_size};
    if (copied) {
        /* A CR LF continuation is one line feed, but two at the very end. */
        bool again = from == c->at && t[from - 1] == '\n' && t[from - 2] == '\r';
        if (!scratch(c, t + from, c->at - from) || (again && !scratch(c, "\n", 1))) return false;
        text.bytes = scratch_take(c, base, &text.size);
        if (!text.bytes) return false;
    }
    c->at += quoted;
    size_t whole = text.size, bad = c->strict ? utf8_valid(text.bytes, whole, false, &ascii)
                                              : repair_text(c, &text, false, &ascii);
    if (bad < whole) return fail(c, AC_ERR_SYNTAX, copied ? start : raw + bad, "invalid UTF-8");
    const uint8_t *bytes = text.bytes;
    size_t size = text.size;
    if (!c->strict && has_prefix(bytes, size, "\xef\xbb\xbf", 3)) {
        bytes += 3;
        size -= 3;
        utf8_valid(bytes, size, false, &ascii);
    }
    bool shared = c->strict, blank = false;
    if (!c->strict) {
        bool fresh = raw_size && !json_cached(c, t + raw, raw_size);
        /* A string that is only a raw byte-order mark becomes an empty constant,
         * but not the one that keys without any text share. */
        blank = fresh && !size && !copied;
        shared = !blank && (key || (fresh && size && !copied)) && taggable(bytes, size, ascii);
    }
    Sym *s = shared || key ? intern(c, bytes, size, ascii) : new_sym(c, bytes, size, ascii);
    if (!s) return false;
    *out = string_node(s, blank ? F_BLANK : shared ? F_SHARED : 0);
    out->extra = (uint32_t)start;
    return true;
}

/* Numbers with more than 17 digits pass through the converter's 128-bit
 * decimal type, which is not correctly rounded. */
static bool json_decimal(Ctx *c, size_t start, Slice whole, Slice fraction, int exponent, bool negative,
                         Node *out) {
    uint32_t m[4] = {0};
    int64_t e = exponent - (int64_t)fraction.size;
    bool full = false, any = false;
    for (int part = 0; part < 2; part++) {
        Slice s = part ? fraction : whole;
        for (size_t i = 0; i < s.size; i++) {
            if (!full) {
                uint32_t next[4];
                uint64_t carry = (uint64_t)(s.bytes[i] - '0');
                for (int k = 0; k < 4; k++) {
                    carry += (uint64_t)m[k] * 10;
                    next[k] = (uint32_t)carry;
                    carry >>= 32;
                }
                full = carry != 0;
                if (!full) memcpy(m, next, sizeof m);
            }
            e += full;
        }
    }
    if (e < -128 || e > 127) return fail(c, AC_ERR_SYNTAX, start, "number is out of range");
    any = m[0] | m[1] | m[2] | m[3];
    while (any) {
        uint32_t next[4];
        uint64_t rest = 0;
        for (int k = 3; k >= 0; k--) {
            rest = rest << 32 | m[k];
            next[k] = (uint32_t)(rest / 10);
            rest %= 10;
        }
        if (rest) break;
        memcpy(m, next, sizeof m);
        e++;
    }
    double v = 0;
    for (int k = 7; k >= 0; k--) v = v * 65536.0 + (double)(m[k / 2] >> (k % 2 * 16) & 0xffff);
    if (any) {
        for (; e > 0; e--) v *= 10.0;
        for (; e < 0; e++) v /= 10.0;
    }
    *out = (Node){.kind = N_REAL, .flags = F_PRIVATE, .as.real = negative && any ? -v : v};
    return true;
}

static bool json_number(Ctx *c, Node *out) {
    size_t start = c->at;
    const uint8_t *t = c->text, *end = t + c->length;
    bool plus = !c->strict && json_peek(c) == '+';
    c->at += plus;
    bool negative = json_peek(c) == '-';
    c->at += negative;
    if (!c->strict && !(plus && negative)) {
        if (at_text(c, "Infinity", 8) || at_text(c, "NaN", 3)) {
            bool nan = t[c->at] == 'N';
            c->at += nan ? 3 : 8;
            *out = (Node){.kind = N_REAL, .as.real = nan ? NAN : negative ? -INFINITY : INFINITY};
            return true;
        }
        if (at_text(c, "0x", 2) || at_text(c, "0X", 2)) {
            c->at += 2;
            size_t digits = c->at;
            uint64_t v = 0;
            for (int d; c->at < c->length && (d = hex_value(t[c->at])) >= 0; c->at++) v = v << 4 | (unsigned)d;
            if (c->at == digits) return fail(c, AC_ERR_SYNTAX, start, "hexadecimal number without digits");
            /* The converter counts leading zeros too. */
            if (c->at - digits > 16 || (negative && v > (uint64_t)1 << 63))
                return fail(c, AC_ERR_SYNTAX, start, "number is out of range");
            *out = (Node){.kind = N_INT, .as.integer = negative ? 0 - v : v};
            if (negative && v) out->flags = F_NEGATIVE;
            return true;
        }
    }
    const uint8_t *first = t + c->at, *p = first;
    while (p < end && is_digit(*p)) p++;
    Slice whole = {first, (size_t)(p - first)}, fraction = {p, 0};
    bool point = p < end && *p == '.';
    if (point) {
        fraction.bytes = ++p;
        while (p < end && is_digit(*p)) p++;
        fraction.size = (size_t)(p - fraction.bytes);
    }
    if (!whole.size && (c->strict || !fraction.size))
        return fail(c, AC_ERR_SYNTAX, start, plus || negative || point ? "malformed number" : "expected a value");
    if (whole.size > 1 && *first == '0') return fail(c, AC_ERR_SYNTAX, start, "number has a leading zero");
    if (c->strict && point && !fraction.size) return fail(c, AC_ERR_SYNTAX, start, "malformed number");
    bool scientific = p < end && (*p == 'e' || *p == 'E'), negative_exponent = false;
    int exponent = 0;
    if (scientific) {
        const uint8_t *mark = ++p;
        negative_exponent = p < end && *p == '-';
        if (p < end && (*p == '-' || *p == '+')) p++;
        const uint8_t *digits = p;
        for (; p < end && is_digit(*p); p++)
            if (exponent < 100000) exponent = exponent * 10 + (*p - '0');
        if (p == digits) return fail(c, AC_ERR_SYNTAX, start, "exponent without digits");
        if (!c->strict && p - mark > 4) return fail(c, AC_ERR_SYNTAX, start, "exponent is too long");
    }
    c->at = (size_t)(p - t);
    if (!fraction.size && !scientific) {
        uint64_t v = 0;
        bool overflow = false;
        for (size_t i = 0; i < whole.size; i++) {
            unsigned d = first[i] - '0';
            overflow |= v > (UINT64_MAX - d) / 10;
            v = v * 10 + d;
        }
        if (!overflow && !(negative && v > (uint64_t)1 << 63)) {
            *out = (Node){.kind = N_INT, .as.integer = negative ? 0 - v : v};
            if (negative && v) out->flags = F_NEGATIVE;
            return true;
        }
    }
    size_t digits = whole.size == 1 && *first == '0' ? 0 : whole.size;
    if (point) digits += fraction.size ? fraction.size : 1;
    if (digits > 17 && !c->strict)
        return json_decimal(c, start, whole, fraction, negative_exponent ? -exponent : exponent, negative, out);
    double v = parse_real(first, p);
    if (negative) v = -v;
    if (v == (double)INFINITY) return fail(c, AC_ERR_SYNTAX, start, "number is out of range");
    *out = (Node){.kind = N_REAL, .as.real = v};
    return true;
}

static bool json_value(Ctx *c, unsigned depth, Node *out) {
    size_t start = c->at, base = c->depth;
    int ch = json_peek(c);
    if (ch == '{' || ch == '[') {
        bool dict = ch == '{';
        int close = dict ? '}' : ']';
        c->at++;
        for (;;) {
            Node n;
            if (!json_skip(c)) return false;
            if (json_peek(c) == close) break;
            /* An empty container may sit one level deeper than any other. */
            if (depth >= MAX_DEPTH) return fail(c, AC_ERR_LIMIT, start, "containers are nested too deeply");
            if (dict) {
                if (!json_string(c, true, &n) || !push(c, &n) || !json_skip(c)) return false;
                if (json_peek(c) != ':') return fail(c, AC_ERR_SYNTAX, c->at, "expected ':' after key");
                c->at++;
                if (!json_skip(c)) return false;
            }
            if (!json_value(c, depth + 1, &n) || !push(c, &n) || !json_skip(c)) return false;
            if (json_peek(c) == ',') c->at++;
            else if (json_peek(c) != close)
                return fail(c, AC_ERR_SYNTAX, c->at, "expected ',' or '%c'", close);
        }
        c->at++;
        if (!finish_list(c, dict ? N_DICT : N_ARRAY, base, c->strict, out)) return false;
        if (c->strict) out->extra = (uint32_t)start;
        return true;
    }
    if (ch == '"' || ch == '\'') return json_string(c, false, out);
    static const struct { const char *name; size_t size; uint8_t kind; } words[] = {
        {"true", 4, N_BOOL}, {"false", 5, N_BOOL}, {"null", 4, N_NULL}
    };
    size_t i = 0;
    while (i < COUNT(words) && !at_text(c, words[i].name, words[i].size)) i++;
    if (i < COUNT(words)) {
        c->at += words[i].size;
        *out = (Node){.kind = words[i].kind, .as.integer = i == 0};
    } else if (!json_number(c, out)) {
        return false;
    }
    out->extra = (uint32_t)start;
    return true;
}

static bool parse_json(Ctx *c, Node *out) {
    if (!c->strict) {
        c->recent = arena(c, 256 * sizeof *c->recent);
        if (!c->recent) return false;
        for (int i = 0; i < 256; i++) c->recent[i] = (Slice){c->text, 0};
    }
    if (!json_skip(c)) return false;
    if (json_peek(c) != '{' && json_peek(c) != '[')
        return fail(c, AC_ERR_SYNTAX, c->at, "expected a JSON object or array");
    if (!json_value(c, 0, out) || !json_skip(c)) return false;
    if (c->at < c->length) return fail(c, AC_ERR_SYNTAX, c->at, "unexpected content after the root value");
    return true;
}

/* BINARY INPUT */

/* Of more than eight bytes the last eight count. */
static uint64_t read_big(const uint8_t *p, unsigned n) {
    uint64_t v = 0;
    while (n--) v = v << 8 | *p++;
    return v;
}

static double float_from_bits(uint32_t bits) {
    float v;
    memcpy(&v, &bits, 4);
    return (double)v;
}

static double real_from_bits(uint64_t bits) {
    double v;
    memcpy(&v, &bits, 8);
    return v;
}

static uint64_t real_bits(double v) {
    uint64_t bits;
    memcpy(&bits, &v, 8);
    return bits;
}

static uint64_t object_offset(const Ctx *c, uint32_t index) {
    return read_big(c->file + c->file_table + (size_t)index * c->offset_size, c->offset_size);
}

typedef struct {
    uint64_t offset;
    uint32_t index;
} Placed;

static int compare_placed(const void *a, const void *b) {
    const Placed *x = a, *y = b;
    if (x->offset != y->offset) return x->offset < y->offset ? -1 : 1;
    return (x->index > y->index) - (x->index < y->index);
}

/* Entries of the offset table that name one offset are one object. */
static bool find_aliases(Ctx *c) {
    uint32_t n = c->object_count, i = 1;
    while (i < n && object_offset(c, i - 1) < object_offset(c, i)) i++;
    if (i >= n) return true;
    Placed *placed = malloc(n * sizeof *placed);
    c->aliases = arena(c, n * sizeof *c->aliases);
    if (!placed || !c->aliases) {
        free(placed);
        return no_memory(c);
    }
    for (i = 0; i < n; i++) placed[i] = (Placed){object_offset(c, i), i};
    qsort(placed, n, sizeof *placed, compare_placed);
    for (i = 0; i < n; i++)
        c->aliases[placed[i].index] = i && placed[i].offset == placed[i - 1].offset
            ? c->aliases[placed[i - 1].index] : placed[i].index;
    free(placed);
    return true;
}

static uint32_t object_alias(const Ctx *c, uint32_t index) { return c->aliases ? c->aliases[index] : index; }

static bool parse_binary(Ctx *c, const uint8_t *data, size_t size, Node *out) {
    c->text = NULL;
    if (size < 8 + 1 + 32 || memcmp(data, "bplist0", 7))
        return fail(c, AC_ERR_SYNTAX, NO_OFFSET, "not a binary property list");
    const uint8_t *trailer = data + size - 32;
    uint64_t count = read_big(trailer + 8, 8), top = read_big(trailer + 16, 8), table = read_big(trailer + 24, 8);
    unsigned offset_size = trailer[6], ref_size = trailer[7];
    if (!count || top >= count || table < 9 || table >= size - 32 || !offset_size || !ref_size || count > (size - 32 - table) / offset_size ||
        count * offset_size != size - 32 - table || (ref_size < 8 && count > (uint64_t)1 << 8 * ref_size))
        return fail(c, AC_ERR_SYNTAX, NO_OFFSET, "binary property list has a malformed trailer");
    for (uint64_t i = 0; i < count; i++)
        if (read_big(data + table + i * offset_size, offset_size) >= table)
            return fail(c, AC_ERR_SYNTAX, NO_OFFSET, "object offset is out of range");
    c->file = data;
    c->file_table = table;
    c->offset_size = offset_size;
    c->ref_size = ref_size;
    c->object_count = (uint32_t)count;
    if (!find_aliases(c)) return false;
    c->objects = arena(c, (size_t)count * sizeof(Node));
    c->object_refs = arena(c, (size_t)count * sizeof(uint32_t));
    if (!c->objects || !c->object_refs) return false;
    memset(c->objects, 0, (size_t)count * sizeof(Node));
    memset(c->object_refs, 0, (size_t)count * sizeof(uint32_t));
    *out = (Node){.kind = N_LINK, .as.link = object_alias(c, (uint32_t)top)};
    return true;
}

static bool load_object(Ctx *c, uint32_t index, bool key);

static bool load_refs(Ctx *c, const uint8_t *p, size_t count, bool dict, Node *n) {
    size_t base = c->depth;
    for (size_t i = 0; i < count; i++) {
        for (unsigned k = 0; k <= (unsigned)dict; k++) {
            uint64_t ref = read_big(p + (i + k * count) * c->ref_size, c->ref_size);
            if (ref >= c->object_count)
                return fail(c, AC_ERR_SYNTAX, NO_OFFSET, "object reference is out of range");
            ref = object_alias(c, (uint32_t)ref);
            if (dict && !k) {
                if (!load_object(c, (uint32_t)ref, true)) return false;
            }
            Node link = {.kind = N_LINK, .as.link = (uint32_t)ref};
            if (!push(c, &link)) return false;
        }
    }
    return finish_list(c, dict ? N_DICT : N_ARRAY, base, true, n);
}

/* Objects are decoded when first reached. N_NULL marks one not yet loaded. */
static bool load_object(Ctx *c, uint32_t index, bool key) {
    Node *n = &c->objects[index];
    if (n->kind != N_NULL && (!key || n->kind == N_STRING)) return true;
    uint64_t offset = object_offset(c, index);
    if (offset < 8)
        return fail(c, AC_ERR_SYNTAX, NO_OFFSET, "object offset is out of range");
    const uint8_t *p = c->file + offset, *end = c->file + c->file_table, *head = p;
    unsigned type = *p >> 4, low = *p & 15;
    if (key && type != 5 && type != 6) return fail(c, AC_ERR_TYPE, NO_OFFSET, "dictionary key is not a string");
    p++;
    uint64_t count = low, need;
    if (type >= 4 && type != 8 && low == 15) {
        unsigned width = p < end && *p >> 4 == 1 ? 1u << (*p & 15) : 0;
        if (!width || (size_t)(end - p) < 1 + width)
            return fail(c, AC_ERR_SYNTAX, NO_OFFSET, "object at offset %llu has a malformed length",
                        (unsigned long long)offset);
        count = width < 256 ? read_big(p + 1, width) : 0;   /* the reference keeps the width in a byte */
        p += 1 + width;
    }
    if (count > c->file_table) return fail(c, AC_ERR_SYNTAX, NO_OFFSET, "object runs past the end of the file");
    switch (type) {
    case 1: case 2: need = low <= 4 ? 1u << low : 0; break;
    case 3: need = 8; break;
    case 6: need = count * 2; break;
    case 8: need = low + 1; break;
    case 10: need = count * c->ref_size; break;
    case 13: need = count * 2 * c->ref_size; break;
    default: need = type ? count : 0;
    }
    if (need > (uint64_t)(end - p))
        return fail(c, AC_ERR_SYNTAX, NO_OFFSET, "object runs past the end of the file");
    /* Objects that overlap could expand a small file without bound. */
    c->file_used += (size_t)(p - head) + (size_t)need;
    if (c->file_used / 8 > c->file_table + ((size_t)1 << 17))
        return fail(c, AC_ERR_LIMIT, NO_OFFSET, "too many overlapping objects");
    Node v = {0};
    bool ascii;
    switch (type) {
    case 0:
        if (low != 8 && low != 9) break;
        v.kind = N_BOOL;
        v.as.integer = low & 1;
        break;
    case 1:
        if (low > 4) break;
        v.kind = N_INT;
        v.as.integer = read_big(p, need < 8 ? (unsigned)need : 8);
        if (low == 4) {
            v.kind = N_WIDE;    /* the reference drops the upper half */
            v.as.integer = read_big(p + 8, 8);
        } else if (low == 3 && v.as.integer >> 63) {
            v.flags = F_NEGATIVE;
        }
        break;
    case 2:
        if (low == 2) {
            v.kind = N_FLOAT;
            v.as.integer = read_big(p, 4);
            double wide = float_from_bits((uint32_t)v.as.integer);
            if (isnan(wide) || isinf(wide)) v = (Node){.kind = N_REAL, .as.real = wide};
        } else if (low == 3) {
            v.kind = N_REAL;
            v.as.real = real_from_bits(read_big(p, 8));
        }
        break;
    case 3:
        if (low != 3) break;
        v.kind = N_DATE;
        v.as.real = real_from_bits(read_big(p, 8));
        if (isnan(v.as.real)) v.as.real = real_from_bits((uint64_t)0x7ff8 << 48);
        /* A negative zero comes out of the tagged form as a very small number. */
        if (v.as.real == 0 && signbit(v.as.real)) v.as.real = real_from_bits(0xbeefffffffffffffu);
        break;
    case 4:
        v.kind = N_DATA;
        v.as.data.bytes = p;
        v.as.data.size = (size_t)count;
        break;
    case 5: case 6: {
        const uint8_t *bytes = p;
        size_t size = (size_t)count;
        if (type == 6) {
            const uint8_t *text = c->text;
            size_t length = c->length;
            if (!decode_wide(c, p, (size_t)need, 2, true, true)) return false;
            bytes = c->text;
            size = c->length;
            c->text = text;
            c->length = length;
        }
        utf8_valid(bytes, size, true, &ascii);
        if (type == 5 && !ascii) {
            /* The reference reads stray bytes in an ASCII string as Latin-1. */
            uint8_t *wide = arena(c, size * 2);
            if (!wide) return false;
            size_t used = 0;
            for (size_t i = 0; i < size; i++) used += encode_utf8(p[i], wide + used);
            arena_trim(c, wide, used);
            bytes = wide;
            size = used;
        }
        Sym *s = intern(c, bytes, size, ascii);
        if (!s) return false;
        v = string_node(s, taggable(bytes, size, ascii) ? F_SHARED : 0);
        break;
    }
    case 8:
        v.kind = N_UID;
        v.as.integer = read_big(p, (unsigned)need);
        if (v.as.integer > UINT32_MAX)
            return fail(c, AC_ERR_SYNTAX, NO_OFFSET, "UID is out of range");
        break;
    case 10: case 13:
        if (!load_refs(c, p, (size_t)count, type == 13, &v)) return false;
        break;
    }
    if (v.kind == N_NULL)
        return fail(c, AC_ERR_TYPE, NO_OFFSET, "object type 0x%02x has no property-list meaning", *head);
    *n = v;
    return true;
}

/* CONTAINER ORDER */

/* Bucket counts of the reference hash table and how many keys each may hold. */
static const uint32_t table_sizes[] = {
    0, 3, 7, 13, 23, 41, 71, 127, 191, 251, 383, 631, 1087, 1723, 2803, 4523, 7351, 11959, 19447, 31231,
    50683, 81919, 132607, 214519, 346607, 561109, 907759, 1468927, 2376191, 3845119, 6221311, 10066421,
    16287743, 26354171, 42641881, 68996069, 111638519, 180634607, 292272623, 472907251
};
static const uint32_t table_capacities[] = {
    0, 3, 6, 11, 19, 32, 52, 85, 118, 155, 237, 390, 672, 1065, 1732, 2795, 4543, 7391, 12019, 19302,
    31324, 50629, 81956, 132580, 214215, 346784, 561026, 907847, 1468567, 2376414, 3844982, 6221390,
    10066379, 16287773, 26354132, 42641916, 68996399, 111638327, 180634415, 292272755
};

typedef struct {
    uint32_t *slots, *skips;    /* slots hold index + 1 */
    uint32_t size;
    uint64_t probes;
    bool skipping;
} Table;

/* Linear probing. Keys built to collide would make that quadratic, so after
 * too many steps skips[] links every full bucket towards the next free one. */
static void table_insert(Table *t, uint64_t hash, uint32_t value) {
    uint32_t p = (uint32_t)(hash % t->size);
    while (!t->skipping && t->slots[p]) {
        if (++p == t->size) p = 0;
        if (++t->probes <= 8 * (uint64_t)t->size + 64) continue;
        for (uint32_t i = 0; i < t->size; i++) t->skips[i] = t->slots[i] ? (i + 1) % t->size : i;
        t->skipping = true;
    }
    if (t->skipping) {
        while (t->skips[p] != p) {
            t->skips[p] = t->skips[t->skips[p]];
            p = t->skips[p];
        }
        t->skips[p] = (p + 1) % t->size;
    }
    t->slots[p] = value;
}

/* Reorder unique entries as the reference's table iterates them. `reserve` is
 * the size hint its JSON and binary readers give; 0 means the table grows. */
static bool order_hashed(Ctx *c, Node *items, uint32_t n, uint32_t reserve) {
    size_t last = 1;
    while (last < COUNT(table_sizes) && table_capacities[last] < (reserve ? reserve : n)) last++;
    if (last == COUNT(table_sizes)) return fail(c, AC_ERR_LIMIT, NO_OFFSET, "dictionary has too many keys");
    size_t size = table_sizes[last], items_size = (size_t)n * 2 * sizeof(Node);
    if (!grow((void **)&c->order, &c->order_cap, 1,
              items_size + (size_t)n * sizeof(uint64_t) + size * 3 * sizeof(uint32_t))) return no_memory(c);
    Node *copy = (Node *)(void *)c->order;
    uint64_t *hashes = (uint64_t *)(void *)(c->order + items_size);
    uint32_t *a = (uint32_t *)(hashes + n), *b = a + size;
    memcpy(copy, items, items_size);
    for (uint32_t i = 0; i < n; i++) hashes[i] = string_hash(key_sym(c, &items[2 * i]));
    size_t level = reserve ? last : 1;
    Table t = {.slots = a, .skips = b + size, .size = table_sizes[level]};
    memset(a, 0, t.size * sizeof *a);
    for (uint32_t i = 0; i < n; i++) {
        /* A full table grows before the insertion; a crowded one after it. */
        for (int after = 0; after < 2; after++) {
            if (after) table_insert(&t, hashes[i], i + 1);
            if (reserve || (after ? i + 1 <= table_capacities[level] : i < t.size)) continue;
            Table next = {.slots = t.slots == a ? b : a, .skips = t.skips, .size = table_sizes[++level]};
            memset(next.slots, 0, next.size * sizeof *next.slots);
            for (uint32_t k = 0; k < t.size; k++)
                if (t.slots[k]) table_insert(&next, hashes[t.slots[k] - 1], t.slots[k]);
            t = next;
        }
    }
    Node *out = items;
    for (uint32_t i = 0; i < t.size; i++) {
        if (!t.slots[i]) continue;
        *out++ = copy[2 * (t.slots[i] - 1)];
        *out++ = copy[2 * (t.slots[i] - 1) + 1];
    }
    return true;
}

static int compare_syms(const Sym *a, const Sym *b) {
    int order = memcmp(a->bytes, b->bytes, a->size < b->size ? a->size : b->size);
    return order ? order : (a->size > b->size) - (a->size < b->size);
}

typedef struct {
    Sym *text, *key;
    Node entry[2];
} Entry;

static int compare_entries(const void *a, const void *b) {
    const Entry *x = a, *y = b;
    int order = compare_syms(x->text, y->text);
    return order ? order : compare_syms(x->key, y->key);
}

/* Sort a dictionary by the canonical form of its keys. */
static bool order_sorted(Ctx *c, Node *items, size_t n) {
    Entry *entries = malloc(n * sizeof *entries);
    if (!entries) return no_memory(c);
    bool good = true;
    for (size_t i = 0; good && i < n; i++) {
        Sym *key = key_sym(c, &items[2 * i]), *text = key->same ? key->same : key;
        good = find_same(c, text);
        entries[i] = (Entry){text->same, key, {items[2 * i], items[2 * i + 1]}};
    }
    if (good) qsort(entries, n, sizeof *entries, compare_entries);
    for (size_t i = 0; good && i < n; i++) {
        memcpy(&items[2 * i], entries[i].entry, sizeof entries[i].entry);
        if (i && entries[i].key == entries[i - 1].key)
            good = fail(c, AC_ERR_TYPE, NO_OFFSET, "two entries produce the key '%.*s'",
                        (int)(entries[i].key->size < 160 ? entries[i].key->size : 160), entries[i].key->bytes);
    }
    free(entries);
    return good;
}

/* BINARY OUTPUT */

typedef enum { ORDER_GROWN, ORDER_RESERVED, ORDER_SORTED, ORDER_SORTED_PLIST } Order;

typedef struct {
    const Node *node;
    uint32_t refs;              /* first of the container's references */
} Object;

typedef struct {
    uint64_t bits;
    uint32_t object;            /* number + 1 */
    uint8_t kind;
} Number;

typedef struct {
    Ctx *c;
    Order order;
    Object *objects;
    size_t count, object_cap;
    uint32_t *refs;
    size_t ref_count, ref_cap, limit, ref_limit;
    Number *numbers;
    size_t number_count, number_slots;
    uint32_t bools[2], empty_dict, empty_array, blank;     /* first object + 1 */
} Writer;

static bool number_slot(Writer *w, uint8_t kind, uint64_t bits, Number **out) {
    if (w->number_count * 4 >= w->number_slots * 3) {
        size_t n = w->number_slots ? w->number_slots * 2 : 64;
        Number *numbers = calloc(n, sizeof *numbers);
        if (!numbers) return no_memory(w->c);
        for (size_t i = 0; i < w->number_slots; i++) {
            if (!w->numbers[i].object) continue;
            size_t p = mix(w->numbers[i].bits ^ w->numbers[i].kind) & (n - 1);
            while (numbers[p].object) p = (p + 1) & (n - 1);
            numbers[p] = w->numbers[i];
        }
        free(w->numbers);
        w->numbers = numbers;
        w->number_slots = n;
    }
    size_t p = mix(bits ^ kind) & (w->number_slots - 1);
    while (w->numbers[p].object && (w->numbers[p].bits != bits || w->numbers[p].kind != kind))
        p = (p + 1) & (w->number_slots - 1);
    *out = &w->numbers[p];
    return true;
}

static bool append_object(Writer *w, const Node *n, uint32_t refs) {
    if (w->count == w->limit) return fail(w->c, AC_ERR_LIMIT, NO_OFFSET, "too many objects");
    if (w->count == w->object_cap &&
        !grow((void **)&w->objects, &w->object_cap, sizeof *w->objects, w->count + 1)) return no_memory(w->c);
    w->objects[w->count++] = (Object){n, refs};
    return true;
}

static bool shares_number(const Node *n) {
    if (n->kind == N_DATE) {    /* what fits in a tagged pointer */
        uint64_t bits = real_bits(n->as.real), exponent = bits >> 52 & 0x7ff;
        return !(bits << 1) || (exponent >= 0x3af && exponent <= 0x42e && bits != (uint64_t)0x3ef << 52);
    }
    if (n->kind == N_INT)
        return n->flags & F_NEGATIVE ? n->as.integer > UINT64_MAX - ((uint64_t)1 << 55) + 1
                                     : n->as.integer < (uint64_t)1 << 55;
    if ((n->kind != N_REAL && n->kind != N_FLOAT) || n->flags & F_PRIVATE) return false;
    double v = n->kind == N_FLOAT ? float_from_bits((uint32_t)n->as.integer) : n->as.real;
    if (isnan(v) || isinf(v)) return true;
    return fabs(v) < 0x1p55 && v == trunc(v) && !(v == 0 && signbit(v));
}

/* Constants are written at each occurrence, but every reference goes to the
 * first. The same happens to a UID that binary input refers to repeatedly. */
static bool append_constant(Writer *w, const Node *n, uint32_t *first, uint32_t *ref) {
    if (!*first) *first = (uint32_t)w->count + 1;
    *ref = *first - 1;
    return append_object(w, n, 0);
}

/* Before sorted output: sort everything below `n`, and find out how each
 * string is used first when every key is followed by its value. */
static bool prepare_sorted(Writer *w, Node *n, bool key, unsigned depth, size_t *visits) {
    Ctx *c = w->c;
    const Node *origin = n;
    if (n->kind == N_LINK) {
        if (!load_object(c, n->as.link, false)) return false;
        n = &c->objects[n->as.link];
    }
    if (n->kind == N_STRING && n->as.string->epoch != c->epoch) {
        Sym *s = n->as.string;
        s->epoch = c->epoch;
        s->object = 0;
        s->owner = key ? origin : NULL;
    }
    /* The build system has no negative zero in plain property lists. */
    if (w->order == ORDER_SORTED_PLIST && n->kind == N_REAL && n->as.real == 0) n->as.real = 0;
    if (n->kind != N_ARRAY && n->kind != N_DICT) return true;
    if (depth > MAX_DEPTH + 1) return fail(c, AC_ERR_LIMIT, NO_OFFSET, "containers are nested too deeply");
    size_t count = n->as.list.count;
    bool dict = n->kind == N_DICT;
    if (dict && count > 1 && !(n->flags & F_ORDERED)) {
        n->flags |= F_ORDERED;
        if (!order_sorted(c, n->as.list.items, count)) return false;
    }
    if (count << dict > w->ref_limit - *visits)
        return fail(c, AC_ERR_LIMIT, NO_OFFSET, "too many object references");
    *visits += count << dict;
    for (size_t i = 0; i < count << dict; i++)
        if (!prepare_sorted(w, &n->as.list.items[i], dict && !(i & 1), depth + 1, visits)) return false;
    return true;
}

/* Number `n` and everything below it, depth first: a container, then all its
 * keys, then its values. */
static bool flatten(Writer *w, Node *n, bool own_key, unsigned depth, uint32_t *ref) {
    Ctx *c = w->c;
    const Node *origin = n;
    uint32_t me = (uint32_t)w->count, *first = NULL;
    if (n->kind == N_LINK) {
        if (w->order < ORDER_SORTED) first = &c->object_refs[n->as.link];
        if (!load_object(c, n->as.link, false)) return false;
        n = &c->objects[n->as.link];
    }
    *ref = me;
    switch ((Kind)n->kind) {
    case N_NULL:
        return fail(c, AC_ERR_TYPE, n->extra, "null has no property-list equivalent");
    case N_BOOL:
        return append_constant(w, n, &w->bools[n->as.integer], ref);
    case N_STRING:
        if (n->flags & F_BLANK && w->order < ORDER_SORTED) {
            first = &w->blank;
        } else if (n->flags & F_SHARED || w->order >= ORDER_SORTED) {
            Sym *s = n->as.string;
            if (s->epoch != c->epoch) {
                s->epoch = c->epoch;
                s->object = 0;
            }
            /* Sorted output is made from a copy, in which each non-ASCII key is a
             * string of its own. Values share the first use, whatever that is. */
            first = !own_key || s->ascii || s->owner == origin ? &s->object : NULL;
        }
        break;
    case N_UID:
        if (first && *first) {
            *ref = *first - 1;
            return append_object(w, n, 0);
        }
        break;
    case N_INT: case N_REAL: case N_FLOAT: case N_DATE:
        if (shares_number(n)) {
            Number *slot;
            uint64_t bits = n->kind == N_INT || n->kind == N_FLOAT ? n->as.integer
                          : isnan(n->as.real) ? 0x7ff8000000000000u : real_bits(n->as.real);
            if (!number_slot(w, n->kind, bits, &slot)) return false;
            if (!slot->object) {
                w->number_count++;
                slot->bits = bits;
                slot->kind = n->kind;
            }
            first = &slot->object;
        }
        break;
    case N_ARRAY:
        if (n->flags & F_SHARED && w->order < ORDER_SORTED) return append_constant(w, n, &w->empty_array, ref);
        break;
    case N_DICT:
        /* Binary input decodes every empty dictionary to one constant. */
        if (!n->as.list.count && first) return append_constant(w, n, &w->empty_dict, ref);
        break;
    default:
        break;
    }
    if (n->kind != N_ARRAY && n->kind != N_DICT) {
        if (first && *first) {
            *ref = *first - 1;
            return true;
        }
        if (first) *first = me + 1;
        return append_object(w, n, 0);
    }
    if (first && *first) *ref = *first - 1;
    else if (first) *first = me + 1;
    if (depth > MAX_DEPTH + 1) return fail(c, AC_ERR_LIMIT, NO_OFFSET, "containers are nested too deeply");
    size_t count = n->as.list.count, refs = w->ref_count;
    bool dict = n->kind == N_DICT;
    if (dict && count > 1 && !(n->flags & F_ORDERED)) {
        n->flags |= F_ORDERED;
        if (!order_hashed(c, n->as.list.items, (uint32_t)count, w->order == ORDER_RESERVED ? n->extra : 0))
            return false;
    }
    size_t total = count << dict;
    if (!append_object(w, n, (uint32_t)refs)) return false;
    /* Shared containers are written once per use, so a small binary input can
     * name far more objects than it holds. */
    if (total > w->ref_limit - refs)
        return fail(c, AC_ERR_LIMIT, NO_OFFSET, "too many object references");
    if (!grow((void **)&w->refs, &w->ref_cap, sizeof *w->refs, refs + total)) return no_memory(c);
    w->ref_count += total;
    for (size_t i = 0; i < total; i++) {
        size_t from = !dict ? i : i < count ? 2 * i : 2 * (i - count) + 1;
        uint32_t child;
        bool own = w->order >= ORDER_SORTED && dict && i < count;
        if (!flatten(w, &n->as.list.items[from], own, depth + 1, &child)) return false;
        w->refs[refs + i] = child;
    }
    return true;
}

static unsigned int_width(uint64_t v) { return v < 1u << 8 ? 1 : v < 1u << 16 ? 2 : v >> 32 ? 8 : 4; }

static size_t head_size(size_t count) { return count < 15 ? 1 : 2 + int_width(count); }

static size_t object_size(const Node *n, unsigned ref_size) {
    size_t count = n->as.list.count;
    switch ((Kind)n->kind) {
    case N_STRING:
        return n->as.string->ascii ? head_size(n->as.string->size) + n->as.string->size
                                   : head_size(n->as.string->units) + 2 * (size_t)n->as.string->units;
    case N_INT: return n->flags & F_NEGATIVE ? 9 : n->as.integer >> 63 ? 17 : 1 + int_width(n->as.integer);
    case N_WIDE: return 17;
    case N_FLOAT: return 5;
    case N_REAL: case N_DATE: return 9;
    case N_DATA: return head_size(n->as.data.size) + n->as.data.size;
    case N_UID: return 1 + int_width(n->as.integer);
    case N_ARRAY: return head_size(count) + count * ref_size;
    case N_DICT: return head_size(count) + count * 2 * ref_size;
    default: return 1;
    }
}

static uint8_t *put(uint8_t *p, uint64_t v, unsigned width) {
    for (unsigned i = width; i--; v >>= 8) p[i] = (uint8_t)v;
    return p + width;
}

static uint8_t *put_int(uint8_t *p, unsigned marker, uint64_t v) {
    unsigned width = int_width(v);
    *p++ = (uint8_t)(marker | (width == 1 ? 0 : width == 2 ? 1 : width == 4 ? 2 : 3));
    return put(p, v, width);
}

static uint8_t *put_head(uint8_t *p, unsigned marker, size_t count) {
    *p++ = (uint8_t)(marker | (count < 15 ? count : 15));
    return count < 15 ? p : put_int(p, 0x10, count);
}

static uint8_t *put_object(uint8_t *p, const Writer *w, const Object *o, unsigned ref_size) {
    const Node *n = o->node;
    switch ((Kind)n->kind) {
    case N_STRING: {
        const Sym *s = n->as.string;
        if (s->ascii) {
            p = put_head(p, 0x50, s->size);
            if (s->size) memcpy(p, s->bytes, s->size);
            return p + s->size;
        }
        p = put_head(p, 0x60, s->units);
        for (const uint8_t *q = s->bytes, *end = q + s->size; q < end;) {
            uint32_t v = next_scalar(&q);
            if (v > 0xffff) {
                p = put(p, 0xd7c0 + (v >> 10), 2);
                v = 0xdc00 | (v & 0x3ff);
            }
            p = put(p, v, 2);
        }
        return p;
    }
    case N_INT:
        if (n->flags & F_NEGATIVE) {
            *p++ = 0x13;
            return put(p, n->as.integer, 8);
        }
        if (!(n->as.integer >> 63)) return put_int(p, 0x10, n->as.integer);
        *p++ = 0x14;
        return put(put(p, 0, 8), n->as.integer, 8);
    case N_WIDE:
        *p++ = 0x14;
        return put(put(p, 0, 8), n->as.integer, 8);
    case N_FLOAT:
        *p++ = 0x22;
        return put(p, n->as.integer, 4);
    case N_REAL:
        *p++ = 0x23;
        return put(p, isnan(n->as.real) ? 0x7ff8000000000000u : real_bits(n->as.real), 8);
    case N_DATE:
        *p++ = 0x33;
        return put(p, real_bits(n->as.real), 8);
    case N_DATA:
        p = put_head(p, 0x40, n->as.data.size);
        if (n->as.data.size) memcpy(p, n->as.data.bytes, n->as.data.size);
        return p + n->as.data.size;
    case N_UID: {
        unsigned width = int_width(n->as.integer);
        *p++ = (uint8_t)(0x80 | (width - 1));
        return put(p, n->as.integer, width);
    }
    case N_ARRAY: case N_DICT: {
        size_t count = n->as.list.count, total = count << (n->kind == N_DICT);
        p = put_head(p, n->kind == N_DICT ? 0xd0 : 0xa0, count);
        for (size_t i = 0; i < total; i++) p = put(p, w->refs[o->refs + i], ref_size);
        return p;
    }
    default:
        *p++ = 0x08 | (uint8_t)n->as.integer;
        return p;
    }
}

static unsigned field_width(uint64_t v) { return v >> 32 ? 8 : v >> 16 ? 4 : v >> 8 ? 2 : 1; }

static bool write_plist(Ctx *c, Node *root, Order order, AcBuffer *out) {
    Writer w = {.c = c, .order = order, .limit = UINT32_MAX - 1, .ref_limit = UINT32_MAX};
    /* Shared containers are written once per reference, which can explode. */
    if (root->kind == N_LINK) {
        w.limit = (size_t)c->object_count * 4 + ((size_t)1 << 20);
        w.ref_limit = c->file_table * 4 + ((size_t)1 << 21);
        if (w.ref_limit > UINT32_MAX) w.ref_limit = UINT32_MAX;
    }
    uint32_t top;
    c->epoch++;
    size_t visits = 0;
    bool good = (order < ORDER_SORTED || prepare_sorted(&w, root, false, 0, &visits)) &&
                flatten(&w, root, false, 0, &top);
    unsigned ref_size = field_width(w.count);
    size_t table = 8;
    for (size_t i = 0; good && i < w.count; i++) table += object_size(w.objects[i].node, ref_size);
    unsigned offset_size = field_width(table);
    size_t size = table + w.count * offset_size + 32;
    uint8_t *data = good ? malloc(size) : NULL;
    if (good && !data) good = no_memory(c);
    if (good) {
        uint8_t *p = data, *entry = data + table;
        memcpy(p, "bplist00", 8);
        p += 8;
        for (size_t i = 0; i < w.count; i++) {
            entry = put(entry, (uint64_t)(p - data), offset_size);
            p = put_object(p, &w, &w.objects[i], ref_size);
        }
        memset(entry, 0, 6);
        entry[6] = (uint8_t)offset_size;
        entry[7] = (uint8_t)ref_size;
        put(put(put(entry + 8, w.count, 8), 0, 8), table, 8);
        *out = (AcBuffer){data, size};
    }
    free(w.objects);
    free(w.refs);
    free(w.numbers);
    return good;
}

/* PROPERTY LISTS */

/* XML, old-style text or JSON, whichever can be read first. */
static bool parse_auto(Ctx *c, const uint8_t *data, size_t size, Node *root, Order *order) {
    *order = ORDER_GROWN;
    bool marked;
    if (!decode_plist(c, data, size, &marked)) return false;
    size_t first = 0;
    while (first < c->length && xml_space(c->text[first])) first++;
    bool xml = first < c->length && c->text[first] == '<';
    if (xml && parse_xml(c, marked, root)) return true;
    Failure best = c->failure;
    if (!recover(c) || !decode_plist(c, data, size, &marked)) return false;
    c->scratch_size = 0;
    if (parse_text(c, root)) return true;
    unsigned second = first + 1 < c->length ? c->text[first + 1] : 0;
    if (!xml || hex_value(second) >= 0 || second == '>' || xml_space(second)) best = c->failure;
    if (!recover(c)) return false;
    c->scratch_size = 0;
    *order = ORDER_RESERVED;
    if (decode_json(c, data, size) && parse_json(c, root)) return true;
    if (c->failure.error.status == AC_ERR_MEMORY) return false;
    /* Report the reading that got furthest, unless the root rules JSON out. */
    Failure json = c->failure;
    c->at = 0;
    if (json_skip(c) && (json_peek(c) == '{' || json_peek(c) == '[') && json.offset != NO_OFFSET &&
        (best.offset == NO_OFFSET || json.offset >= best.offset)) best = json;
    c->failure = best;
    return false;
}

typedef enum {
    A_PLIST,
    A_TABLE,                    /* the root has to be a dictionary */
    A_STAGED_PLIST, A_STAGED_TABLE      /* as the build system writes them, with sorted keys */
} Purpose;

static bool compile_format(const void *data, size_t size, AcInputFormat format, Purpose purpose, AcBuffer *out,
                           AcError *err) {
    if (err) memset(err, 0, sizeof *err);
    if (!out) return set_error(err, AC_ERR_ARGUMENT, "no output buffer");
    *out = (AcBuffer){0};
    if (!data && size) return set_error(err, AC_ERR_ARGUMENT, "no input data");
    if (!size) return set_error(err, AC_ERR_SYNTAX, "input is empty");
    if (size > INPUT_LIMIT) return set_error(err, AC_ERR_LIMIT, "input is too large");
    Ctx c = {0};
    Node root;
    Order order = ORDER_GROWN;
    bool good = false, marked;
    switch (format) {
    case AC_INPUT_AUTO: good = parse_auto(&c, data, size, &root, &order); break;
    case AC_INPUT_XML: good = decode_plist(&c, data, size, &marked) && parse_xml(&c, marked, &root); break;
    case AC_INPUT_TEXT: good = decode_plist(&c, data, size, &marked) && parse_text(&c, &root); break;
    case AC_INPUT_JSON:
        order = ORDER_RESERVED;
        good = decode_json(&c, data, size) && parse_json(&c, &root);
        break;
    case AC_INPUT_BINARY:
        order = ORDER_RESERVED;
        good = parse_binary(&c, data, size, &root);
        break;
    default: return set_error(err, AC_ERR_ARGUMENT, "unknown input format");
    }
    if (purpose >= A_STAGED_PLIST) order = purpose == A_STAGED_PLIST ? ORDER_SORTED_PLIST : ORDER_SORTED;
    if (good && (purpose == A_TABLE || purpose == A_STAGED_TABLE)) {
        if (root.kind == N_LINK) good = load_object(&c, root.as.link, false);
        if (good && (root.kind == N_LINK ? c.objects[root.as.link].kind : root.kind) != N_DICT)
            good = fail(&c, AC_ERR_TYPE, NO_OFFSET, "the root of a strings table must be a dictionary");
    }
    good = good && write_plist(&c, &root, order, out);
    if (!good) report(&c, err);
    ctx_free(&c);
    return good;
}

static bool compile_plist(const void *data, size_t size, AcInputFormat format, Purpose purpose, AcBuffer *out,
                          AcError *err) {
    if (format == AC_INPUT_AUTO && data && has_prefix(data, size, "bplist0", 7)) {
        /* Damaged binary input can still be text that starts with this word. */
        AcError text = {0}, binary = {0};
        if (compile_plist(data, size, AC_INPUT_BINARY, purpose, out, &binary) || binary.status == AC_ERR_MEMORY ||
            !compile_format(data, size, format, purpose, out, &text)) {
            if (err) *err = text.status == AC_ERR_MEMORY ? text : binary;
            return binary.status == AC_OK;
        }
        if (err) *err = text;
        return true;
    }
    return compile_format(data, size, format, purpose, out, err);
}

bool ac_plist_compile(const void *data, size_t size, AcInputFormat format, AcBuffer *out, AcError *err) {
    return compile_plist(data, size, format, A_PLIST, out, err);
}

bool ac_strings_compile(const void *data, size_t size, AcBuffer *out, AcError *err) {
    return compile_plist(data, size, AC_INPUT_AUTO, A_TABLE, out, err);
}

void ac_buffer_free(AcBuffer *buffer) {
    if (!buffer) return;
    free(buffer->data);
    *buffer = (AcBuffer){0};
}

void ac_outputs_free(AcOutputs *outputs) {
    if (!outputs) return;
    for (size_t i = 0; i < outputs->count; i++) {
        free(outputs->items[i].path);
        free(outputs->items[i].contents.data);
    }
    free(outputs->items);
    *outputs = (AcOutputs){0};
}

static int compare_outputs(const void *a, const void *b) {
    return strcmp(((const AcOutput *)a)->path, ((const AcOutput *)b)->path);
}

/* FORMAT SPECIFIERS */

typedef enum {
    K_TEXT,
    K_SPEC,                     /* %[N$][(label)][+|-][width][.precision]type */
    K_ARG,                      /* %arg, a substitution's own value */
    K_LABEL_ARG,                /* %(label)arg, which is only ever unlabelled */
    K_NUMBERED_ARG,             /* %N$[(label)]arg, which means nothing but is not %a either */
    K_REFERENCE                 /* %[N$]#@name@ */
} TokenKind;

typedef struct {
    TokenKind kind;
    const uint8_t *start, *end;
    uint32_t number;            /* explicit position, or 0 */
    Slice label, body, type, name;
    bool numeric;
} Token;

typedef struct {
    const uint8_t *p, *end;
    const uint8_t *close;       /* next ')' at or after p, found lazily */
    const uint8_t *invalid;     /* a `close` that no specifier follows */
} Scan;

static Scan scan_text(const Sym *s) {
    return (Scan){s->bytes, s->bytes + s->size, s->bytes, NULL};
}

/* [+|-][width][.precision]type */
static bool scan_specifier(const uint8_t *q, const uint8_t *end, Token *t) {
    t->body.bytes = q;
    if (q < end && (*q == '+' || *q == '-')) q++;
    while (q < end && is_digit(*q)) q++;
    if (q < end && *q == '.') {
        const uint8_t *digits = ++q;
        while (q < end && is_digit(*q)) q++;
        if (q == digits) return false;
    }
    if (q == end) return false;
    t->type.bytes = q;
    if (!memchr("@sScCp", *q, 6)) {
        t->numeric = true;
        bool l = *q == 'l', big = *q == 'L', other = memchr("hqjzt", *q, 5) != NULL;
        if (l || big || other) {
            unsigned first = *q++;
            if (q < end && *q == first && (l || first == 'h')) {
                q++;
                l = false;
                other = true;
            }
        }
        if (q == end || !((!big && memchr("diuxXoDUO", *q, 9)) || (!other && memchr("aAeEfFgG", *q, 8))))
            return false;
    }
    t->end = q + 1;
    t->type.size = (size_t)(t->end - t->type.bytes);
    t->body.size = (size_t)(t->end - t->body.bytes);
    return true;
}

static bool scan_token(Scan *s, const uint8_t *p, Token *t) {
    const uint8_t *end = s->end, *q = p + 1;
    *t = (Token){.kind = K_SPEC, .start = p};
    uint64_t number = 0;
    while (q < end && is_digit(*q) && number <= INT32_MAX) number = number * 10 + (*q++ - '0');
    if (q < end && *q == '$' && number && number <= INT32_MAX) {
        t->number = (uint32_t)number;
        q++;
    } else {
        q = p + 1;
    }
    if (has_prefix(q, (size_t)(end - q), "#@", 2)) {
        const uint8_t *stop = memchr(q + 2, '@', (size_t)(end - q) - 2);
        if (!stop || stop == q + 2) return false;
        t->kind = K_REFERENCE;
        t->name = (Slice){q + 2, (size_t)(stop - q) - 2};
        t->end = stop + 1;
        return true;
    }
    if (q < end && *q == '(') {
        if (s->close < q) {
            s->close = memchr(q, ')', (size_t)(end - q));
            if (!s->close) s->close = end;
        }
        if (s->close == end || s->close == q + 1) return false;
        t->label = (Slice){q + 1, (size_t)(s->close - q) - 1};
        q = s->close + 1;
    }
    if (has_prefix(q, (size_t)(end - q), "arg", 3)) {
        t->kind = t->number ? K_NUMBERED_ARG : t->label.size ? K_LABEL_ARG : K_ARG;
        t->end = q + 3;
        return true;
    }
    /* Many `%(` can share one label end; look behind it only once. */
    if (t->label.size && s->close == s->invalid) return false;
    if (!scan_specifier(q, end, t)) {
        if (t->label.size) s->invalid = s->close;
        return false;
    }
    return true;
}
static bool next_token(Scan *s, Token *t) {
    if (s->p == s->end) return false;
    const uint8_t *p = s->p;
    for (;;) {
        p = memchr(p, '%', (size_t)(s->end - p));
        if (!p) break;
        if (p + 1 < s->end && p[1] == '%') {
            p += 2;
        } else if (!scan_token(s, p, t)) {
            p++;
        } else if (p == s->p) {
            s->p = t->end;
            return true;
        } else {
            break;
        }
        if (p == s->end) break;
    }
    *t = (Token){.kind = K_TEXT, .start = s->p, .end = p ? p : s->end};
    s->p = t->end;
    return true;
}

/* LANGUAGE NAMES */

/* Codes and scripts the platform rewrites when it canonicalizes an identifier. */
static const char language_aliases[] =
    "aar:aa abk:ab afr:af aju:jrb aka:ak alb:sq als:sq amh:am ara:ar arb:ar arg:an arm:hy asm:as "
    "ava:av ave:ae aym:ay ayr:ay aze:az azj:az bak:ba bam:bm baq:eu bcc:bal bcl:bik bel:be ben:bn "
    "bih:bh bis:bi bod:bo bos:bs bre:br bul:bg bur:my bxk:luy bxr:bua cat:ca ces:cs cha:ch che:ce "
    "chi:zh chu:cu chv:cv cld:syr cmn:zh cor:kw cos:co cre:cr cym:cy cze:cs dan:da deu:de dgo:doi "
    "dhd:mwr dik:din diq:zza div:dv dut:nl dzo:dz ekk:et ell:el emk:man eng:en epo:eo esk:ik est:et "
    "eus:eu ewe:ee fao:fo fas:fa fat:ak fij:fj fin:fi fra:fr fre:fr fry:fy fuc:ff ful:ff gaz:om "
    "gbo:grb geo:ka ger:de gla:gd gle:ga glg:gl glv:gv gno:gon gre:el grn:gn gug:gn guj:gu gya:gba "
    "hat:ht hau:ha hbs:sr-Latn hdn:hai hea:hmn heb:he her:hz him:srx hin:hi hmo:ho hrv:hr hun:hu "
    "hye:hy ibo:ig ice:is ido:io iii:ii ike:iu iku:iu ile:ie in:id ina:ia ind:id ipk:ik isl:is "
    "ita:it iw:he jav:jv jaw:jv ji:yi jpn:ja jw:jv kal:kl kan:kn kas:ks kat:ka kau:kr kaz:kk khk:mn "
    "khm:km kik:ki kin:rw kir:ky kmr:ku knc:kr kng:kg knn:kok kom:kv kon:kg kor:ko kpv:kv kua:kj "
    "kur:ku lao:lo lat:la lav:lv lbk:bnc lim:li lin:ln lit:lt ltz:lb lub:lu lug:lg lvs:lv mac:mk "
    "mal:ml mar:mr may:ms mhr:chm mkd:mk mlg:mg mlt:mt mol:mo mon:mn msa:ms mup:raj mya:my nau:na "
    "nav:nv nbl:nr nde:nd ndo:ng nep:ne nld:nl nno:nn no:nb nob:nb nor:nb nya:ny oci:oc ojg:oj "
    "oji:oj ori:or orm:om oss:os pan:pa pbu:ps per:fa pes:fa pli:pi plt:mg pnb:lah pol:pl por:pt "
    "pus:ps que:qu qxp:qu rmy:rom roh:rm ron:ro rum:ro run:rn rus:ru sag:sg san:sa scc:sr scr:hr "
    "sin:si slk:sk slo:sk slv:sl sme:se smo:sm sna:sn snd:sd som:so sot:st spa:es spy:kln sqi:sq "
    "src:sc srd:sc srp:sr ssw:ss sun:su swa:sw swe:sv swh:sw tah:ty tam:ta tat:tt tel:te tgk:tg "
    "tgl:fil tha:th tib:bo tir:ti tl:fil ton:to tsn:tn tso:ts ttq:tmh tuk:tk tur:tr tw:ak twi:ak "
    "uig:ug ukr:uk umu:del urd:ur uzb:uz uzn:uz ven:ve vie:vi vol:vo wel:cy wln:wa wol:wo xho:xh "
    "xpe:kpe xsl:den ydd:yi yid:yi yor:yo zai:zap zha:za zho:zh zsm:ms zul:zu zyb:za ";
static const char default_scripts[] =
    "ab:Cyrl af:Latn ak:Latn am:Ethi ar:Arab as:Beng ay:Latn az:Latn be:Cyrl bg:Cyrl bm:Latn bn:Beng "
    "bo:Tibt br:Latn bs:Latn ca:Latn cs:Latn cy:Latn da:Latn de:Latn dv:Thaa dz:Tibt ee:Latn el:Grek "
    "en:Latn eo:Latn es:Latn et:Latn eu:Latn fa:Arab ff:Latn fi:Latn fo:Latn fr:Latn ga:Latn gd:Latn "
    "gl:Latn gn:Latn gu:Gujr gv:Latn ha:Latn he:Hebr hi:Deva hr:Latn hu:Latn hy:Armn id:Latn ig:Latn "
    "is:Latn it:Latn ja:Jpan ka:Geor ki:Latn kk:Cyrl kl:Latn km:Khmr kn:Knda ko:Hang kw:Latn ky:Cyrl "
    "la:Latn lb:Latn lg:Latn ln:Latn lo:Laoo lt:Latn lu:Latn lv:Latn mg:Latn mk:Cyrl ml:Mlym mn:Cyrl "
    "mo:Latn mr:Deva ms:Latn mt:Latn my:Mymr nb:Latn nd:Latn ne:Deva nl:Latn nn:Latn ny:Latn om:Latn "
    "or:Orya pa:Guru pl:Latn ps:Arab pt:Latn qu:Latn rm:Latn rn:Latn ro:Latn ru:Cyrl rw:Latn sa:Deva "
    "se:Latn sg:Latn si:Sinh sk:Latn sl:Latn sn:Latn so:Latn sq:Latn sr:Cyrl sv:Latn sw:Latn ta:Taml "
    "te:Telu tg:Cyrl th:Thai ti:Ethi tk:Latn tn:Latn to:Latn tr:Latn uk:Cyrl uz:Latn vi:Latn wo:Latn "
    "xh:Latn yi:Hebr yo:Latn zh:Hani zu:Latn fil:Latn haw:Latn chr:Cher kab:Latn ";
static const char *const language_names[][2] = {
    {"Albanian", "sq"}, {"Arabic", "ar"}, {"Azerbaijani", "az"}, {"Bengali", "bn"}, {"Brazilian Portuguese", "pt-BR"},
    {"Bulgarian", "bg"}, {"Catalan", "ca"}, {"Chinese", "zh"}, {"Croatian", "hr"}, {"Czech", "cs"},
    {"Danish", "da"}, {"Dutch", "nl"}, {"English", "en"}, {"Esperanto", "eo"}, {"Estonian", "et"},
    {"Faroese", "fo"}, {"Farsi", "fa"}, {"Finnish", "fi"}, {"French", "fr"}, {"German", "de"}, {"Greek", "el"},
    {"Hebrew", "he"}, {"Hindi", "hi"}, {"Hungarian", "hu"}, {"Icelandic", "is"}, {"Indonesian", "id"},
    {"Irish", "ga"}, {"Italian", "it"}, {"Japanese", "ja"}, {"Kazakh", "kk"}, {"Korean", "ko"}, {"Latin", "la"},
    {"Latvian", "lv"}, {"Lithuanian", "lt"}, {"Macedonian", "mk"}, {"Malay", "ms"}, {"Maltese", "mt"},
    {"Mongolian", "mn"}, {"Norwegian", "nb"}, {"Nynorsk", "nn"}, {"Persian", "fa"}, {"Polish", "pl"},
    {"Portuguese", "pt"}, {"Punjabi", "pa"}, {"Romanian", "ro"}, {"Russian", "ru"}, {"Serbian", "sr"},
    {"Simplified Chinese", "zh-Hans"}, {"Slovak", "sk"}, {"Slovenian", "sl"}, {"Spanish", "es"},
    {"Swedish", "sv"}, {"Tamil", "ta"}, {"Thai", "th"}, {"Tibetan", "bo"}, {"Traditional Chinese", "zh-Hant"},
    {"Turkish", "tr"}, {"Ukrainian", "uk"}, {"Urdu", "ur"}, {"Vietnamese", "vi"}, {"Welsh", "cy"}
};
/* Registered whole tags that have a plain code by now. */
static const char *const language_tags[][2] = {
    {"art-lojban", "jbo"}, {"i-ami", "ami"}, {"i-bnn", "bnn"}, {"i-hak", "hak"}, {"i-klingon", "tlh"},
    {"i-lux", "lb"}, {"i-navajo", "nv"}, {"i-tao", "tao"}, {"no-bok", "nb"}, {"no-nyn", "nn"},
    {"sgn-be-fr", "sfb"}, {"zh-cdo", "cdo"}, {"zh-cmn", "zh"}, {"zh-gan", "gan"}, {"zh-hak", "hak"},
    {"zh-hakka", "hak"}, {"zh-hsn", "hsn"}, {"zh-min-nan", "nan"}, {"zh-wuu", "wuu"}, {"zh-xiang", "hsn"},
    {"zh-yue", "yue"}
};

#define MAX_LANGUAGE 100
#define NO_LANGUAGE UINT32_MAX

static const char *table_find(const char *table, const char *entry) {
    for (const char *p = table; (p = strstr(p, entry)); p++)
        if (p == table || p[-1] == ' ') return p + strlen(entry);
    return NULL;
}

static bool is_letter(char ch) { return (ch | 0x20) >= 'a' && (ch | 0x20) <= 'z'; }

/* Whether the subtag at `p` is `n` letters long. */
static bool is_subtag(const char *p, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (!is_letter(p[i])) return false;
    return !p[n] || p[n] == '-' || p[n] == '_';
}

static void set_case(char *p, size_t n, bool upper) {
    for (size_t i = 0; i < n; i++)
        if (is_letter(p[i])) p[i] = (char)(upper ? p[i] & ~0x20 : p[i] | 0x20);
}

/* The directory name for a catalog's language code. `out` holds twice
 * MAX_LANGUAGE. Returns false for a name that the reference makes nothing of. */
static bool canonical_language(const char *in, char *out) {
    char part[MAX_LANGUAGE + 4], language[16] = "", copy[MAX_LANGUAGE + 4], region = 0;
    for (size_t i = 0; i < COUNT(language_names); i++) {
        if (strcmp(in, language_names[i][0])) continue;
        strcpy(out, language_names[i][1]);
        return true;
    }
    strcpy(copy, in);
    char *modifier = strchr(copy, '@');
    if (modifier && !strchr(modifier, '=')) *modifier = 0;
    in = copy;
    for (size_t i = 0; i < COUNT(language_tags); i++) {
        size_t n = strlen(language_tags[i][0]), m = strlen(language_tags[i][1]);
        if (strlen(in) < n || !equal_nocase((Slice){(const uint8_t *)in, n}, language_tags[i][0]) ||
            (in[n] && in[n] != '-')) continue;
        memmove(copy + m, in + n, strlen(in + n) + 1);
        memcpy(copy, language_tags[i][1], m);
        break;
    }
    size_t used = 0;
    for (int index = 0;; index++) {
        char separator = index ? *in++ : 0;
        size_t n = strcspn(in, "-_");
        bool alpha = n && is_subtag(in, n), variant = n > 0, drop = false;
        for (size_t i = 0; i < n; i++) variant &= is_letter(in[i]) || is_digit((uint8_t)in[i]);
        memcpy(part, in, n);
        part[n] = 0;
        in += n;
        if (!index && alpha) {
            char entry[8];
            set_case(part, n, false);
            snprintf(entry, sizeof entry, "%.3s:", part);
            const char *alias = n <= 3 ? table_find(language_aliases, entry) : NULL;
            /* `no` is Bokmal, but the reference's table search loses it before
             * a subtag that sorts after `bok`. */
            if (alias && !(!strcmp(part, "no") && *in == '-' && strcasecmp(in, "-bok") > 0)) {
                n = strcspn(alias, " ");
                memcpy(part, alias, n);
                part[n] = 0;
            }
            if (!strcmp(part, "sh")) {
                const char *at = *in && is_subtag(in + 1, 4) ? in + 5 : in;
                if (*at && is_subtag(at + 1, 2)) {
                    Slice where = {(const uint8_t *)at + 1, 2};
                    if (equal_nocase(where, "rs") || equal_nocase(where, "yu") || equal_nocase(where, "cs"))
                        strcpy(part, "sr");
                }
            }
            if (n < sizeof language) memcpy(language, part, n + 1);
        } else if (!index) {
            size_t word = strcspn(part, " ");
            bool letters = part[word] && word;
            for (size_t i = 0; i < word; i++) letters &= is_letter(part[i]) || is_digit((uint8_t)part[i]);
            if (letters) set_case(part, word, false);
        } else if (alpha && index == 1 && n == 4) {
            char entry[24];
            set_case(part, 4, false);
            set_case(part, 1, true);
            snprintf(entry, sizeof entry, "%s:%s ", language, part);
            bool traditional = !strcmp(part, "Hant"), simplified = !strcmp(part, "Hans");
            drop = table_find(default_scripts, entry) ||
                   (traditional && (!strcmp(in, "_HK") || !strcmp(in, "_TW") || !strcmp(in, "_MO"))) ||
                   (simplified && (!strcmp(in, "_CN") || !strcmp(in, "_SG")));
            separator = '-';
            if (drop && *in && is_subtag(in + 1, 4) && !strncasecmp(in + 1, part, 4)) return false;
        } else if (n == 3 && strspn(part, "0123456789") == 3) {
            region = separator;
        } else if (alpha && n == 2 && (!region || separator == '_')) {
            set_case(part, 2, true);
            const char *name = !strcmp(part, "UK") ? "GB" : !strcmp(part, "TP") ? "TL"
                             : !strcmp(part, "YU") || !strcmp(part, "CS") ? "RS" : part;
            memmove(part, name, 3);
            region = separator;
        } else if (variant) {
            /* In capitals after `_REGION`, else in lower case. */
            set_case(part, n, region == '_');
            if (region != '_') separator = '-';
            if (region != '_' && alpha && n == 4) set_case(part, 1, true);
        }
        if (!drop) {
            if (index) out[used++] = separator;
            memcpy(out + used, part, n);
            used += n;
        }
        if (!*in) break;
    }
    out[used] = 0;
    return used > 0;
}

/* STRING CATALOGS */

typedef struct {
    Node *items;                /* key, value, key, value ... */
    size_t count, cap;
} Entries;

typedef struct {
    Sym *name;
    Entries strings, dicts;     /* the .strings and .stringsdict tables */
    bool localized;             /* some localization uses it */
    const Node *seen;           /* last entry with a localization for this language */
} Language;

typedef struct {
    Sym *name, *clean, *variable, *format;
    const Node *body, *text, *variations, *plural;  /* one of the last three, or `plural` within `variations` */
    uint32_t number;            /* argument position, or 0 */
    uint32_t used, written;     /* last units that referred to it and wrote its variable */
    enum { UNSEEN, OPEN, DONE } state;
    unsigned height;            /* of the references below it, once DONE */
} Substitution;

typedef struct {
    Substitution *items;
    size_t count;
    uint32_t stamp;             /* names in this scope carry it, with their index */
} Scope;

typedef enum {
    W_FORMAT_KEY, W_SPEC_TYPE, W_PLURAL_RULE, W_VALUE_TYPE, W_DEVICE_RULE, W_WIDTH_RULE, W_VALUE, W_COUNT
} Word;

typedef struct {
    Ctx *c;
    Language *languages;
    size_t language_count, language_cap;
    uint32_t source, language;  /* indexes; the one being compiled */
    const Node *source_body;    /* the current entry in the source language */
    Sym *key;
    Node words[W_COUNT];
    size_t budget;              /* bytes that expansion may still generate */
    uint32_t unit;
    unsigned nesting;
    Slice path[8];              /* the substitution, device and width cases around the current value */
    unsigned path_count;
    bool in_device, in_width, has_fallback;
    bool partial;               /* a plural substitution lacks the case for all numbers */
} Catalog;

typedef struct {
    Node node;
    bool present, plain;
    bool text;                  /* it came from a text, even one that produced nothing */
} Value;

static bool cat_fail(Catalog *cat, const Node *at, const char *format, ...)
    __attribute__((format(printf, 3, 4)));

static bool cat_fail(Catalog *cat, const Node *at, const char *format, ...) {
    char text[160], where[64] = "";
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof text, format, args);
    va_end(args);
    if (cat->key) {
        size_t n = cat->key->size < 40 ? cat->key->size : 40, used;
        while (n < cat->key->size && n && (cat->key->bytes[n] & 0xc0) == 0x80) n--;
        used = (size_t)snprintf(where, sizeof where, " in '");
        for (size_t i = 0; i < n; i++)
            where[used++] = cat->key->bytes[i] < 0x20 ? ' ' : (char)cat->key->bytes[i];
        strcpy(where + used, "'");
    }
    const Sym *language = cat->key && cat->language < cat->language_count
        ? cat->languages[cat->language].name : NULL;
    return fail(cat->c, AC_ERR_TYPE, at ? at->extra : NO_OFFSET, "%s%s%s%.*s%s", text, where,
                language ? " (" : "", language ? (int)language->size : 0,
                language ? (const char *)language->bytes : "", language ? ")" : "");
}

/* Nested references can multiply, so generated text is metered. */
static bool charge(Catalog *cat, size_t n) {
    if (n > cat->budget) return fail(cat->c, AC_ERR_LIMIT, NO_OFFSET, "catalog expands to too much text");
    cat->budget -= n;
    return true;
}

/* A null member counts as a missing one. */
static const Node *member(const Node *dict, const char *name) {
    for (size_t i = 0; dict && i < dict->as.list.count; i++) {
        const Node *key = &dict->as.list.items[2 * i];
        if (is_text(key->as.string, name)) return key[1].kind == N_NULL ? NULL : key + 1;
    }
    return NULL;
}

static bool is_integer(const Sym *s) {
    size_t i = s->size && (s->bytes[0] == '-' || s->bytes[0] == '+');
    if (i == s->size) return false;
    while (i < s->size && is_digit(s->bytes[i])) i++;
    return i == s->size;
}

static const char *kind_name(Kind kind) {
    switch (kind) {
    case N_STRING: return "a string";
    case N_BOOL: return "a boolean";
    case N_ARRAY: return "an array";
    default: return "an object";
    }
}

typedef enum { REQUIRED, OPTIONAL, NULLABLE } Presence;

/* Find a member of the right type; null is only good for a NULLABLE one. */
static bool typed(Catalog *cat, const Node *dict, const char *name, Kind kind, Presence presence,
                  const Node **out) {
    const Node *value = NULL;
    for (size_t i = 0; !value && i < dict->as.list.count; i++)
        if (is_text(dict->as.list.items[2 * i].as.string, name)) value = &dict->as.list.items[2 * i + 1];
    *out = value && value->kind != N_NULL ? value : NULL;
    if (value && value->kind == N_NULL ? presence != NULLABLE : !value && presence == REQUIRED)
        return cat_fail(cat, value ? value : dict, "missing required value for '%s'", name);
    return !*out || value->kind == kind || cat_fail(cat, value, "expected %s for '%s'", kind_name(kind), name);
}

static bool check_body(Catalog *cat, const Node *body, bool is_case, bool is_substitution) {
    const Node *unit, *set, *variations, *value;
    if (body->kind != N_DICT) return cat_fail(cat, body, "expected an object");
    if (!typed(cat, body, "stringUnit", N_DICT, OPTIONAL, &unit) ||
        !typed(cat, body, "stringSet", N_DICT, OPTIONAL, &set) ||
        !typed(cat, body, "variations", N_DICT, OPTIONAL, &variations)) return false;
    if (unit && (!typed(cat, unit, "state", N_STRING, REQUIRED, &value) ||
                 !typed(cat, unit, "value", N_STRING, REQUIRED, &value))) return false;
    if (set) {
        if (is_case || is_substitution) return cat_fail(cat, set, "'stringSet' is not allowed here");
        if (!typed(cat, set, "state", N_STRING, REQUIRED, &value) ||
            !typed(cat, set, "values", N_ARRAY, REQUIRED, &value)) return false;
        for (size_t i = 0; i < value->as.list.count; i++)
            if (value->as.list.items[i].kind != N_STRING)
                return cat_fail(cat, &value->as.list.items[i], "expected a string in 'values'");
    }
    for (size_t i = 0; variations && i < variations->as.list.count; i++) {
        const Node *name = &variations->as.list.items[2 * i], *cases = name + 1;
        const Sym *s = name->as.string;
        if (!is_text(s, "plural") && !is_text(s, "device") && !is_text(s, "width"))
            return cat_fail(cat, name, "unknown variation type");
        if (cases->kind != N_DICT) return cat_fail(cat, cases, "expected an object");
        for (size_t k = 0; k < cases->as.list.count; k++) {
            const Node *label = &cases->as.list.items[2 * k];
            if (is_text(s, "width") && !is_integer(label->as.string))
                return cat_fail(cat, label, "width variation is not an integer");
            if (!check_body(cat, label + 1, true, false)) return false;
        }
    }
    if (!unit && !set && !variations) return cat_fail(cat, body, "missing required key 'stringUnit'");
    if (is_case || is_substitution) return true;
    const Node *substitutions;
    if (!typed(cat, body, "substitutions", N_DICT, NULLABLE, &substitutions)) return false;
    for (size_t i = 0; substitutions && i < substitutions->as.list.count; i++) {
        const Node *item = &substitutions->as.list.items[2 * i + 1], *number;
        if (!check_body(cat, item, false, true) ||
            !typed(cat, item, "formatSpecifier", N_STRING, NULLABLE, &value)) return false;
        number = member(item, "argNum");
        if (!number) continue;
        bool whole = number->kind == N_INT ||
                     (number->kind == N_REAL && number->as.real == trunc(number->as.real));
        double v = number->kind == N_REAL ? number->as.real
                 : number->flags & F_NEGATIVE ? -1 : (double)number->as.integer;
        if (!whole) return cat_fail(cat, number, "expected an integer for 'argNum'");
        if (v < 1 || v > INT32_MAX) return cat_fail(cat, number, "'argNum' must be positive");
    }
    return true;
}

static bool check_entry(Catalog *cat, const Node *entry) {
    const Node *value;
    if (entry->kind != N_DICT) return cat_fail(cat, entry, "expected an object");
    if (!typed(cat, entry, "extractionState", N_STRING, NULLABLE, &value) ||
        !typed(cat, entry, "comment", N_STRING, NULLABLE, &value) ||
        !typed(cat, entry, "shouldTranslate", N_BOOL, NULLABLE, &value) ||
        !typed(cat, entry, "generatesSymbol", N_BOOL, NULLABLE, &value) ||
        !typed(cat, entry, "localizations", N_DICT, OPTIONAL, &value)) return false;
    /* A null localization is as good as none. */
    for (size_t i = 0; value && i < value->as.list.count; i++) {
        const Node *body = &value->as.list.items[2 * i + 1];
        if (body->kind != N_NULL && !check_body(cat, body, false, false)) return false;
    }
    return true;
}

/* Give a language code its index + 1. A code that names no language gets
 * NO_LANGUAGE, and is ignored as in the reference, unless it is the source. */
static bool find_language(Catalog *cat, const Node *name, bool source) {
    Ctx *c = cat->c;
    Sym *raw = name->as.string;
    if (!raw->language) {
        char in[MAX_LANGUAGE + 1], out[2 * MAX_LANGUAGE];
        if (!raw->size || raw->size > MAX_LANGUAGE || memchr(raw->bytes, 0, raw->size) ||
            memchr(raw->bytes, '/', raw->size) || is_text(raw, ".") || is_text(raw, ".."))
            return cat_fail(cat, name, "language code cannot name a directory");
        memcpy(in, raw->bytes, raw->size);
        in[raw->size] = 0;
        Sym *s = raw;
        bool usable = raw->ascii && canonical_language(in, out);
        if (!usable && !source) {
            raw->language = NO_LANGUAGE;
            return true;
        }
        if (usable) {
            size_t n = strlen(out);
            uint8_t *bytes = arena(c, n + 1);
            if (!bytes) return false;
            memcpy(bytes, out, n + 1);
            s = intern(c, bytes, n, true);
            if (!s) return false;
        }
        if (!s->language) {
            if (!grow((void **)&cat->languages, &cat->language_cap, sizeof *cat->languages,
                      cat->language_count + 1)) return no_memory(c);
            cat->languages[cat->language_count] = (Language){.name = s};
            s->language = (uint32_t)++cat->language_count;
        }
        raw->language = s->language;
    }
    return true;
}

static bool add_entry(Catalog *cat, bool dict, Sym *key, Node value) {
    Language *l = &cat->languages[cat->language];
    Entries *e = dict ? &l->dicts : &l->strings;
    if (!charge(cat, 64 + key->size)) return false;
    if (!grow((void **)&e->items, &e->cap, sizeof *e->items, 2 * e->count + 2)) return no_memory(cat->c);
    e->items[2 * e->count] = string_node(key, F_SHARED);
    e->items[2 * e->count++ + 1] = value;
    return true;
}

/* A dictionary with room for `count` entries, filled by set_item. */
static bool new_dict(Catalog *cat, size_t count, Node *out) {
    *out = (Node){.kind = N_DICT};
    if (!charge(cat, count * 2 * sizeof(Node))) return false;
    out->as.list.items = arena(cat->c, (count + !count) * 2 * sizeof(Node));
    return out->as.list.items != NULL;
}

static void set_item(Node *dict, Node key, Node value) {
    dict->as.list.items[2 * dict->as.list.count] = key;
    dict->as.list.items[2 * dict->as.list.count++ + 1] = value;
}

static bool scratch_sym(Catalog *cat, size_t base, Sym **out) {
    Ctx *c = cat->c;
    size_t size;
    if (!charge(cat, c->scratch_size - base)) return false;
    const uint8_t *bytes = scratch_take(c, base, &size);
    if (!bytes) return false;
    bool ascii;
    utf8_valid(bytes, size, false, &ascii);
    *out = intern(c, bytes, size, ascii);
    return *out != NULL;
}

static bool scratch_position(Ctx *c, uint32_t number) {
    char text[16];
    return !number || scratch(c, text, (size_t)snprintf(text, sizeof text, "%u$", (unsigned)number));
}

static bool find_substitution(Catalog *cat, const Scope *scope, Slice reference, Substitution **out) {
    bool ascii;
    utf8_valid(reference.bytes, reference.size, false, &ascii);
    Sym *name = intern(cat->c, reference.bytes, reference.size, ascii);
    if (!name || !find_same(cat->c, name)) return false;
    name = name->same;
    *out = name->stamp == scope->stamp ? &scope->items[name->index] : NULL;
    return true;
}

typedef enum { REFS_ANY, REFS_PLAIN } References;

static bool visit_plural(Catalog *cat, const Scope *scope, Substitution *sub, const Node *at);

/* Append `text` to the scratch buffer without labels and, inside a scope, with
 * its substitutions applied. `self` is the substitution the text belongs to.
 * Plural substitutions leave their variables on the node stack. */
static bool expand(Catalog *cat, const Scope *scope, Substitution *self, const Sym *text, const Node *at,
                   References refs) {
    Ctx *c = cat->c;
    if (cat->nesting >= 200) return fail(c, AC_ERR_LIMIT, at->extra, "substitutions are nested too deeply");
    cat->nesting++;
    Scan s = scan_text(text);
    Token t;
    bool good = charge(cat, text->size + (size_t)16);
    while (good && next_token(&s, &t)) {
        if (t.kind == K_ARG && self && self->format) {
            good = scratch(c, "%", 1) && scratch_position(c, self->number) &&
                   scratch(c, self->format->bytes, self->format->size) && charge(cat, self->format->size);
        } else if (t.kind == K_LABEL_ARG) {
            good = scratch(c, "%arg", 4);
        } else if (t.kind == K_NUMBERED_ARG) {
            good = scratch(c, "%", 1) && scratch_position(c, t.number) && scratch(c, "arg", 3);
        } else if (t.kind == K_SPEC && t.label.size) {
            good = scratch(c, "%", 1) && scratch_position(c, t.number) && scratch(c, t.body.bytes, t.body.size);
        } else if (t.kind == K_REFERENCE && scope) {
            int shown = (int)(t.name.size < 60 ? t.name.size : 60);
            Substitution *sub;
            if (!find_substitution(cat, scope, t.name, &sub)) {
                good = false;
            } else if (!sub) {
                good = cat_fail(cat, at, "reference to undefined substitution '%.*s'", shown, t.name.bytes);
            } else if (sub->text && !t.number && !sub->number) {
                good = expand(cat, scope, sub, sub->text->as.string, at, refs);
            } else if (!sub->plural || refs == REFS_PLAIN) {
                good = cat_fail(cat, at, "substitution '%.*s' cannot be used here: it is not a%s", shown, t.name.bytes,
                                refs == REFS_PLAIN ? " plain string without a number"
                                                   : " plural or a plain string without a number");
            } else {
                good = scratch(c, "%", 1) && scratch_position(c, t.number ? t.number : sub->number) &&
                       scratch(c, "#@", 2) && scratch(c, sub->variable->bytes, sub->variable->size) &&
                       scratch(c, "@", 1) && charge(cat, sub->variable->size) &&
                       visit_plural(cat, scope, sub, at);
            }
        } else {
            good = scratch(c, t.start, (size_t)(t.end - t.start));
        }
    }
    cat->nesting--;
    return good;
}

static bool expand_sym(Catalog *cat, const Scope *scope, Substitution *self, const Node *text, References refs,
                       Sym **out) {
    size_t base = cat->c->scratch_size;
    *out = text->as.string;
    if (!memchr((*out)->bytes, '%', (*out)->size)) return true;
    return expand(cat, scope, self, *out, text, refs) && scratch_sym(cat, base, out);
}

/* The type in a format specifier, without flags, width and precision. */
static Slice format_type(const Sym *format) {
    Slice s = {format->bytes, format->size};
    while (s.size && (is_digit(*s.bytes) || memchr("+-.", *s.bytes, 3))) s.bytes++, s.size--;
    return s;
}

typedef struct {
    Slice body, type;           /* the numeric specifier, once there is one */
    bool conflict;              /* a second, different one exists */
    bool several;               /* they stand for more than one argument */
    uint32_t position;          /* the lowest of those arguments */
} Inference;

static void infer_text(Inference *r, const Sym *text, const Sym *format) {
    Scan s = scan_text(text);
    Token t;
    uint32_t next = 1;
    while (next_token(&s, &t)) {
        if (t.kind != K_SPEC && !(t.kind == K_ARG && format)) continue;
        uint32_t position = t.number ? t.number : next++;
        if (t.kind == K_ARG) {
            t.body = (Slice){format->bytes, format->size};
            t.type = format_type(format);
        } else if (!t.numeric) {
            continue;
        }
        if (!r->body.bytes) {
            r->body = t.body;
            r->type = t.type;
            r->position = position;
        } else {
            r->conflict |= t.body.size != r->body.size || memcmp(t.body.bytes, r->body.bytes, t.body.size);
            r->several |= position != r->position;
            if (position < r->position) r->position = position;
        }
    }
}

static bool is_slice(const Sym *s, Slice text) {
    return s->size == text.size && !memcmp(s->bytes, text.bytes, text.size);
}

static bool slice_is(Slice s, const char *text) {
    return s.size == strlen(text) && !memcmp(s.bytes, text, s.size);
}

static double width_value(const Sym *s) {
    double v = 0;
    for (size_t i = 0; i < s->size; i++)
        if (is_digit(s->bytes[i])) v = v * 10 + (s->bytes[i] - '0');
    return s->bytes[0] == '-' ? -v : v;
}

/* The case that stands for `wanted`, which is empty outside such a variation. */
static const Node *pick_case(const Node *cases, bool device, Slice wanted) {
    static const char *const order[] = {
        "other", "iphone", "ipad", "ipod", "applewatch", "appletv", "applevision", "mac"
    };
    const Node *best = NULL;
    size_t best_rank = 0;
    /* Some devices run another one's apps and prefer its text to the fallback. */
    const char *related = !device ? "" : slice_is(wanted, "ipad") || slice_is(wanted, "ipod") ? "iphone"
                        : slice_is(wanted, "mac") || slice_is(wanted, "applevision") ? "ipad" : "";
    for (size_t i = 0; i < cases->as.list.count; i++) {
        const Node *name = &cases->as.list.items[2 * i];
        const Sym *s = name->as.string;
        if (wanted.size && is_slice(s, wanted)) return name + 1;
        size_t rank = 0;
        if (device) {
            while (rank < COUNT(order) && !is_text(s, order[rank])) rank++;
            rank = is_text(s, related) ? 0 : rank + 1;
        }
        if (!best || rank < best_rank ||
            (rank == best_rank && (device ? compare_syms(s, best->as.string) < 0
                                          : width_value(s) < width_value(best->as.string)))) {
            best = name;
            best_rank = rank;
        }
    }
    return best ? best + 1 : NULL;
}

/* What the source language counts in the same place. */
static bool infer_source(Catalog *cat, const Substitution *sub, Inference *r) {
    const Node *body = cat->source_body;
    const Sym *format = NULL;
    Slice wanted[2] = {{0}}, name = {0};
    for (unsigned i = 0; !sub && i + 1 < cat->path_count; i += 2) {
        if (slice_is(cat->path[i], "substitutions")) name = cat->path[i + 1];
        else wanted[slice_is(cat->path[i], "device")] = cat->path[i + 1];
    }
    if (sub) name = (Slice){sub->name->bytes, sub->name->size};
    if (name.bytes) {
        const Node *all = member(body, "substitutions");
        if (!charge(cat, (all ? all->as.list.count : 0) + (body ? body->as.list.count : 0))) return false;
        body = NULL;
        for (size_t i = 0; all && !body && i < all->as.list.count; i++)
            if (is_slice(all->as.list.items[2 * i].as.string, name)) body = &all->as.list.items[2 * i + 1];
        if (!body && cat->source_body) {
            if (!charge(cat, cat->key->size)) return false;
            infer_text(r, cat->key, NULL);
        }
        const Node *specifier = member(body, "formatSpecifier");
        if (specifier) format = specifier->as.string;
    }
    const Node *variations;
    while ((variations = member(body, "variations"))) {
        if (!variations->as.list.count) return true;
        const Node *cases = &variations->as.list.items[1];
        if (is_text(cases[-1].as.string, "plural")) {
            for (size_t i = 0; i < cases->as.list.count; i++) {
                const Node *text = member(member(&cases->as.list.items[2 * i + 1], "stringUnit"), "value");
                if (text && !charge(cat, text->as.string->size + (size_t)1)) return false;
                if (text) infer_text(r, text->as.string, format);
            }
            return true;
        }
        if (!charge(cat, cases->as.list.count)) return false;
        bool device = is_text(cases[-1].as.string, "device");
        body = pick_case(cases, device, wanted[device]);
        if (body && !charge(cat, body->as.list.count)) return false;
    }
    const Node *text = member(member(body, "stringUnit"), "value");
    if (text && !charge(cat, text->as.string->size)) return false;
    if (text) infer_text(r, text->as.string, format);
    return true;
}

/* Find the number that a plural's cases refer to. When they do not agree on
 * one, the source language decides, provided there is a case for all numbers. */
static bool infer_number(Catalog *cat, const Substitution *sub, const Node *cases, const Node *at, Inference *r) {
    *r = (Inference){0};
    for (size_t i = 0; i < cases->as.list.count; i++) {
        const Node *text = &cases->as.list.items[2 * i + 1];
        if (text->kind == N_STRING) infer_text(r, text->as.string, NULL);
    }
    bool known = r->body.bytes && !r->conflict;
    if (!known || r->several) {
        Inference source = {0};
        if (member(cases, "other") && !cat->partial && !infer_source(cat, sub, &source)) return false;
        bool usable = source.body.bytes && !source.conflict;
        if (!known && !usable)
            return cat_fail(cat, at, r->conflict ? "plural variation uses more than one numeric specifier"
                                     : "plural variation must mention the number, for example with %%lld");
        if (!known) r->type = source.type;
        /* The source text settles which argument counts only when these texts do
         * not agree on one. Without agreement there either, it is the lowest. */
        if (usable && (!r->body.bytes || (r->several && !source.several))) r->position = source.position;
    }
    return true;
}

static bool slice_node(Catalog *cat, Slice s, Node *out) {
    Sym *sym = intern(cat->c, s.bytes, s.size, true);
    if (!sym) return false;
    *out = string_node(sym, F_SHARED);
    return true;
}

/* The variable dictionary of a plural: its rule type, then its expanded cases.
 * The value type is left for the caller, which has reserved room for it. */
static bool plural_cases(Catalog *cat, const Scope *scope, Substitution *self, const Node *plural,
                         References refs, Node *out) {
    size_t count = plural->as.list.count;
    if (!new_dict(cat, count + 2, out)) return false;
    for (size_t i = 0; i < count; i++) {
        const Node *name = &plural->as.list.items[2 * i], *body = name + 1;
        if (member(body, "variations")) return cat_fail(cat, body, "a plural case cannot be varied further");
        const Node *text = member(member(body, "stringUnit"), "value");
        Sym *s;
        if (!expand_sym(cat, scope, self, text, refs, &s)) return false;
        set_item(out, *name, string_node(s, F_SHARED));
    }
    return true;
}

static bool visit_plural(Catalog *cat, const Scope *scope, Substitution *sub, const Node *at) {
    Ctx *c = cat->c;
    if (sub->written == cat->unit) return true;
    sub->written = cat->unit;
    if (!sub->plural->as.list.count) return cat_fail(cat, sub->plural, "a plural in the middle of a text needs cases");
    Node dict, type = {0}, name = string_node(sub->variable, F_SHARED);
    if (!plural_cases(cat, scope, sub, sub->plural, REFS_ANY, &dict)) return false;
    if (sub->format) {
        /* Anything unparseable stays as it is. */
        size_t base = c->scratch_size;
        Sym *text;
        if (!scratch(c, "%", 1) || !scratch(c, sub->format->bytes, sub->format->size) ||
            !scratch_sym(cat, base, &text)) return false;
        Scan s = scan_text(text);
        Token t;
        type = string_node(sub->format, F_SHARED);
        if (next_token(&s, &t) && t.kind == K_SPEC && s.p == s.end && !t.number && !t.label.size &&
            !slice_node(cat, t.type, &type)) return false;
    } else {
        Inference r;
        if (!infer_number(cat, sub, &dict, at, &r) || !slice_node(cat, r.type, &type)) return false;
    }
    set_item(&dict, cat->words[W_SPEC_TYPE], cat->words[W_PLURAL_RULE]);
    set_item(&dict, cat->words[W_VALUE_TYPE], type);
    return push(c, &name) && push(c, &dict);
}

/* A plural that is not a substitution becomes a format with one variable. */
static bool compile_plural(Catalog *cat, const Scope *scope, Substitution *self, const Node *plural, Value *v) {
    Ctx *c = cat->c;
    Node dict, type;
    if (!plural->as.list.count) return true;
    if (!plural_cases(cat, scope, self, plural, REFS_PLAIN, &dict)) return false;
    Inference r;
    if (!infer_number(cat, NULL, &dict, plural, &r) || !slice_node(cat, r.type, &type)) return false;
    size_t base = c->scratch_size;
    Sym *format = NULL;
    if (r.position > 1) {
        /* With an explicit position on the variable, every case needs them too. */
        for (size_t i = 0; i < dict.as.list.count; i++) {
            Node *text = &dict.as.list.items[2 * i + 1];
            Scan s = scan_text(text->as.string);
            Token t;
            uint32_t next = 1;
            while (next_token(&s, &t)) {
                bool number = (t.kind == K_SPEC || t.kind == K_ARG) && !t.number;
                if (number && (!scratch(c, "%", 1) || !scratch_position(c, next++))) return false;
                if (!scratch(c, t.start + number, (size_t)(t.end - t.start) - number)) return false;
            }
            if (!scratch_sym(cat, base, &text->as.string)) return false;
        }
    }
    set_item(&dict, cat->words[W_SPEC_TYPE], cat->words[W_PLURAL_RULE]);
    set_item(&dict, cat->words[W_VALUE_TYPE], type);
    if (!scratch(c, "%", 1) || !scratch_position(c, r.position > 1 ? r.position : 0) ||
        !scratch(c, "#@value@", 8) || !scratch_sym(cat, base, &format) || !new_dict(cat, 2, &v->node)) return false;
    set_item(&v->node, cat->words[W_FORMAT_KEY], string_node(format, F_SHARED));
    set_item(&v->node, cat->words[W_VALUE], dict);
    v->present = true;
    return true;
}

static bool compile_variations(Catalog *cat, const Scope *scope, Substitution *self, const Node *variations,
                               Value *v);

/* Mark the substitutions that a value reaches. Cycles have been ruled out. */
static bool mark_used(Catalog *cat, const Scope *scope, const Sym *text) {
    Scan s = scan_text(text);
    Token t;
    if (!charge(cat, text->size)) return false;
    while (next_token(&s, &t)) {
        Substitution *sub = NULL;
        if (t.kind == K_REFERENCE && !find_substitution(cat, scope, t.name, &sub)) return false;
        if (!sub || sub->used == cat->unit) continue;
        sub->used = cat->unit;
        if (sub->text && !mark_used(cat, scope, sub->text->as.string)) return false;
        for (size_t i = 0; sub->plural && i < sub->plural->as.list.count; i++) {
            const Node *text_node = member(member(&sub->plural->as.list.items[2 * i + 1], "stringUnit"), "value");
            if (text_node && !mark_used(cat, scope, text_node->as.string)) return false;
        }
    }
    return true;
}

/* In the order of their names, substitutions take the first free one of their
 * cleaned name and its numbered forms. Names that were clean are not free. */
static bool name_variables(Catalog *cat, const Scope *scope) {
    Ctx *c = cat->c;
    uint32_t stamp = ++c->stamp;
    size_t base = c->scratch_size;
    if (!charge(cat, scope->count)) return false;
    for (int pass = 0; pass < 2; pass++) {
        for (size_t i = 0; i < scope->count; i++) {
            Substitution *s = &scope->items[i];
            if (s->used != cat->unit || !s->plural) continue;
            if (!pass) {
                if (s->name == s->clean) s->clean->mark = stamp;
                continue;
            }
            s->variable = s->clean;
            for (unsigned suffix = 1; s->name != s->clean && s->variable->mark == stamp; suffix++) {
                char text[16];
                int n = snprintf(text, sizeof text, "%u", suffix);
                if (!scratch(c, s->clean->bytes, s->clean->size) || !scratch(c, text, (size_t)n) ||
                    !scratch_sym(cat, base, &s->variable)) return false;
            }
            s->variable->mark = stamp;
        }
    }
    return true;
}

/* The substitution that `text` consists of, if it is a single reference. */
static bool whole_reference(Catalog *cat, const Scope *scope, const Sym *text, Substitution **out) {
    Scan s = scan_text(text);
    Token t;
    *out = NULL;
    return !scope || !next_token(&s, &t) || t.kind != K_REFERENCE || s.p != s.end ||
           find_substitution(cat, scope, t.name, out);
}

static bool compile_text(Catalog *cat, const Scope *scope, Substitution *self, const Node *text, Value *v) {
    Ctx *c = cat->c;
    Substitution *whole;
    v->text = true;
    if (!whole_reference(cat, scope, text->as.string, &whole)) return false;
    if (whole && whole->plural && !whole->plural->as.list.count) return true;
    if (whole && !whole->plural) {
        /* The value is the substitution itself, whatever that varies by. */
        if (cat->nesting >= 200) return fail(c, AC_ERR_LIMIT, text->extra, "substitutions are nested too deeply");
        Slice path[COUNT(cat->path)];
        unsigned count = cat->path_count;
        memcpy(path, cat->path, sizeof path);
        cat->path[0] = (Slice){(const uint8_t *)"substitutions", 13};
        cat->path[1] = (Slice){whole->name->bytes, whole->name->size};
        cat->path_count = 2;
        cat->nesting++;
        bool good = whole->text ? compile_text(cat, scope, whole, whole->text, v)
                                : compile_variations(cat, scope, whole, whole->variations, v);
        cat->nesting--;
        memcpy(cat->path, path, sizeof path);
        cat->path_count = count;
        return good;
    }
    size_t base = c->depth;
    Sym *s;
    cat->unit++;
    if (scope && (!mark_used(cat, scope, text->as.string) || !name_variables(cat, scope))) return false;
    if (!expand_sym(cat, scope, self, text, REFS_ANY, &s)) return false;
    v->present = v->plain = true;
    v->node = string_node(s, F_SHARED);
    size_t variables = (c->depth - base) / 2;
    if (!variables) return true;
    v->plain = false;
    if (!new_dict(cat, variables + 1, &v->node)) return false;
    set_item(&v->node, cat->words[W_FORMAT_KEY], string_node(s, F_SHARED));
    for (size_t i = 0; i < variables; i++) {
        const Node *cases = &c->stack[base + 2 * i + 1];
        set_item(&v->node, cases[-1], *cases);
    }
    c->depth = base;
    return true;
}

static bool compile_case(Catalog *cat, const Scope *scope, Substitution *self, const Node *body, Value *v) {
    const Node *variations = member(body, "variations");
    *v = (Value){0};
    return variations ? compile_variations(cat, scope, self, variations, v)
                      : compile_text(cat, scope, self, member(member(body, "stringUnit"), "value"), v);
}

static bool compile_device(Catalog *cat, const Scope *scope, Substitution *self, const Node *cases, Value *v) {
    size_t count = cases->as.list.count;
    bool any = false;
    Node dict;
    if (!count) return true;
    if (cat->in_device) return cat_fail(cat, cases, "a string cannot be varied by device more than once");
    cat->in_device = true;
    if (!new_dict(cat, count, &dict)) return false;
    cat->path[cat->path_count++] = (Slice){(const uint8_t *)"device", 6};
    for (size_t i = 0; i < count; i++) {
        const Node *name = &cases->as.list.items[2 * i];
        const Sym *s = name->as.string;
        Value value;
        cat->path[cat->path_count++] = (Slice){s->bytes, s->size};
        if (!compile_case(cat, scope, self, name + 1, &value)) return false;
        cat->path_count--;
        any |= value.present || value.text;
        if (!is_text(s, "other")) {
            if (value.present) set_item(&dict, *name, value.node);
            continue;
        }
        /* The fallback lives in the .strings table under the string's own key. */
        if (!value.present) continue;
        if (!value.plain) return cat_fail(cat, name + 1, "the fallback value cannot be varied further");
        if (cat->has_fallback) return cat_fail(cat, name + 1, "string has more than one fallback value");
        cat->has_fallback = true;
        if (!add_entry(cat, false, cat->key, value.node)) return false;
    }
    cat->path_count--;
    cat->in_device = false;
    if (!any) return true;
    if (!new_dict(cat, 1, &v->node)) return false;
    set_item(&v->node, cat->words[W_DEVICE_RULE], dict);
    v->present = true;
    return true;
}

static bool compile_width(Catalog *cat, const Scope *scope, Substitution *self, const Node *cases, Value *v) {
    Ctx *c = cat->c;
    size_t count = cases->as.list.count;
    bool any = false;
    Node dict;
    if (!count) return true;
    if (cat->in_width) return cat_fail(cat, cases, "a string cannot be varied by width more than once");
    cat->in_width = true;
    if (!new_dict(cat, count, &dict)) return false;
    cat->path[cat->path_count++] = (Slice){(const uint8_t *)"width", 5};
    for (size_t i = 0; i < count; i++) {
        const Node *name = &cases->as.list.items[2 * i];
        const Sym *s = name->as.string;
        Value value;
        cat->path[cat->path_count++] = (Slice){s->bytes, s->size};
        if (!compile_case(cat, scope, self, name + 1, &value)) return false;
        any |= value.present || value.text;
        if (value.present && !value.plain) {
            /* Width rules hold strings only; anything else moves to its own entry. */
            size_t base = c->scratch_size;
            Sym *key;
            if (!scratch(c, cat->key->bytes, cat->key->size) || !scratch(c, "|==|", 4)) return false;
            for (unsigned k = 0; k < cat->path_count; k++)
                if ((k && !scratch(c, ".", 1)) || !scratch(c, cat->path[k].bytes, cat->path[k].size)) return false;
            if (!scratch_sym(cat, base, &key) || !add_entry(cat, true, key, value.node)) return false;
            value.node = string_node(key, F_SHARED);
        }
        cat->path_count--;
        if (value.present) set_item(&dict, *name, value.node);
    }
    cat->path_count--;
    cat->in_width = false;
    if (!any) return true;
    if (!new_dict(cat, 1, &v->node)) return false;
    set_item(&v->node, cat->words[W_WIDTH_RULE], dict);
    v->present = true;
    return true;
}

static bool compile_variations(Catalog *cat, const Scope *scope, Substitution *self, const Node *variations,
                               Value *v) {
    if (!variations->as.list.count) return true;
    if (variations->as.list.count > 1)
        return cat_fail(cat, variations, "a string can only be varied by one property at each level");
    const Node *name = variations->as.list.items, *cases = name + 1;
    if (is_text(name->as.string, "plural")) return compile_plural(cat, scope, self, cases, v);
    if (is_text(name->as.string, "device")) return compile_device(cat, scope, self, cases, v);
    return compile_width(cat, scope, self, cases, v);
}

/* Substitution names become variable names: folded to ASCII, with separators
 * as underscores and everything else dropped. */
static const char fold_latin[] =
    "AAAAAA.CEEEEIIII.NOOOOO..UUUUY..aaaaaa.ceeeeiiii.nooooo..uuuuy.yAaAaAaCcCcCcCcDd..EeEeEeEeEeGgGg"
    "GgGgHh..IiIiIiIiI...JjKk.LlLlLl....NnNnNn...OoOoOo..RrRrRrSsSsSsSsTtTt..UuUuUuUuUuUuWwYyYZzZzZz."
    "................................Oo.............Uu............................AaIiOoUuUuUuUuUu.Aa"
    "Aa....GgKkOoOo..j...Gg..NnAa....AaAaEeEeIiIiOoOoRrRrUuUuSsTt..Hh......AaEeOoOoOoOoYy";
static const char fold_vietnamese[] =
    "AaBbBbBbCcDdDdDdDdDdEeEeEeEeEeFfGgHhHhHhHhHhIiIiKkKkKkLlLlLlLlMmMmMmNnNnNnNnOoOoOoOoPpPpRrRrRrRr"
    "SsSsSsSsSsTtTtTtTtUuUuUuUuUuVvVvWwWwWwWwWwXxXxYyZzZzZzhtwy......AaAaAaAaAaAaAaAaAaAaAaAaEeEeEeEe"
    "EeEeEeEeIiIiOoOoOoOoOoOoOoOoOoOoOoOoUuUuUuUuUuUuUuYyYyYyYy......";
/* Distances between the ends of the ranges that are dropped above ASCII:
 * punctuation, symbols and most marks. Found by trying every code point. */
static const uint16_t dropped_steps[] = {
    161, 9, 1, 2, 1, 4, 2, 1, 1, 3, 2, 1, 3, 1, 23, 1, 31, 1, 458, 4, 12, 14, 5, 7, 1, 1, 1, 129, 5, 1, 8, 1, 5, 2,
    1, 1, 110, 1, 139, 8, 208, 6, 41, 2, 2, 3, 1, 55, 43, 2, 17, 22, 1, 3, 43, 21, 10, 4, 2, 1, 99, 1, 1, 7, 1, 7,
    2, 7, 15, 2, 1, 14, 3, 1, 30, 27, 91, 11, 58, 9, 2, 4, 3, 3, 22, 4, 1, 9, 1, 3, 1, 5, 2, 15, 26, 3, 2, 1, 41,
    1, 14, 9, 42, 24, 1, 32, 55, 1, 1, 1, 4, 8, 4, 1, 3, 7, 10, 4, 10, 1, 16, 1, 58, 1, 1, 1, 2, 4, 8, 1, 9, 1, 10,
    2, 14, 2, 6, 2, 1, 2, 2, 2, 57, 1, 4, 2, 4, 2, 2, 3, 3, 1, 30, 2, 3, 2, 10, 2, 57, 1, 4, 5, 1, 2, 4, 1, 20, 2,
    12, 2, 8, 6, 1, 1, 58, 1, 1, 2, 1, 4, 8, 1, 7, 3, 10, 2, 12, 1, 17, 1, 59, 1, 1, 1, 12, 1, 9, 1, 27, 8, 5, 1,
    3, 1, 55, 1, 1, 3, 5, 3, 1, 4, 7, 2, 11, 2, 19, 1, 7, 1, 1, 1, 2, 1, 55, 1, 2, 2, 1, 1, 3, 3, 1, 4, 7, 2, 11,
    2, 28, 2, 57, 2, 1, 1, 2, 4, 8, 1, 1, 1, 7, 1, 10, 2, 21, 1, 7, 1, 72, 1, 4, 1, 2, 3, 1, 1, 8, 1, 20, 1, 60, 1,
    2, 7, 4, 1, 7, 9, 10, 2, 85, 1, 2, 9, 11, 7, 50, 31, 20, 10, 51, 14, 1, 8, 5, 11, 1, 36, 1, 15, 1, 13, 82, 4,
    1, 6, 1, 2, 2, 2, 11, 6, 8, 2, 4, 3, 16, 4, 13, 1, 2, 2, 6, 1, 15, 3, 91, 1, 609, 12, 39, 10, 723, 2, 44, 2,
    78, 3, 36, 4, 28, 5, 27, 2, 30, 2, 64, 2, 1, 7, 8, 1, 2, 14, 1, 4, 1, 1, 34, 14, 1, 1, 117, 2, 34, 1, 118, 3,
    4, 2, 9, 1, 6, 3, 4, 1, 3, 2, 152, 34, 23, 2, 2, 1, 2, 2, 54, 1, 1, 7, 1, 1, 1, 1, 2, 8, 6, 10, 2, 1, 32, 7, 1,
    6, 2, 46, 2, 12, 20, 4, 48, 10, 4, 3, 9, 2, 10, 40, 32, 4, 2, 6, 56, 1, 1, 2, 3, 1, 1, 5, 8, 4, 44, 8, 2, 2, 3,
    5, 62, 2, 64, 8, 8, 17, 1, 7, 4, 1, 6, 1, 3, 2, 198, 64, 445, 1, 1, 3, 11, 3, 13, 3, 13, 3, 13, 2, 13, 1, 9,
    20, 6, 48, 26, 5, 11, 5, 17, 34, 14, 33, 15, 2, 1, 4, 1, 2, 10, 1, 1, 3, 5, 6, 1, 1, 1, 1, 1, 1, 4, 1, 11, 2,
    4, 5, 5, 4, 1, 1, 58, 2, 4, 666, 22, 11, 81, 78, 22, 630, 30, 992, 2, 138, 229, 6, 4, 3, 7, 4, 1, 2, 112, 1,
    14, 1, 96, 79, 1, 46, 34, 26, 1, 89, 12, 214, 26, 21, 3, 25, 9, 7, 5, 2, 5, 3, 89, 4, 94, 1, 148, 2, 4, 10, 32,
    38, 9, 1, 16, 31, 11, 30, 8, 1, 15, 32, 10, 39, 15, 320, 6592, 64, 22160, 55, 55, 2, 269, 3, 95, 16, 31, 2, 80,
    8, 8, 23, 9, 2, 103, 2, 119, 1, 3, 1, 4, 1, 25, 2, 1, 5, 9, 4, 58, 4, 76, 2, 8, 2, 16, 18, 6, 3, 1, 1, 2, 1,
    38, 10, 23, 11, 1, 1, 11, 1, 32, 3, 48, 1, 2, 4, 2, 2, 2, 14, 16, 2, 5, 1, 67, 6, 2, 2, 2, 2, 12, 1, 8, 1, 15,
    4, 23, 3, 2, 1, 51, 1, 1, 3, 2, 2, 5, 2, 1, 1, 28, 2, 12, 2, 2, 2, 4, 1, 100, 1, 14, 2, 121, 1, 2, 1, 2, 1, 1,
    1, 20272, 1, 10, 1, 136, 33, 363, 18, 64, 2, 54, 8, 44, 30, 6, 51, 1, 19, 1, 4, 149, 12, 1, 2, 10, 7, 26, 4, 1,
    1, 26, 11, 56, 2, 64, 7, 1, 7, 13, 2, 258, 3, 52, 9, 57, 17, 2, 3, 1, 13, 3, 1, 47, 46, 226, 1, 149, 5, 36, 1,
    48, 1, 414, 1, 743, 1, 31, 2, 166, 1, 31, 1, 193, 3, 1, 2, 5, 4, 40, 3, 4, 1, 16, 9, 38, 1, 72, 1, 28, 2, 9, 7,
    66, 7, 89, 4, 391, 4, 65, 6, 31, 2, 283, 3, 34, 9, 33, 6, 70, 11, 4, 5, 40, 8, 119, 1, 54, 22, 34, 1, 2, 2, 10,
    3, 49, 4, 2, 4, 1, 5, 61, 3, 36, 5, 1, 8, 11, 4, 47, 3, 10, 2, 52, 9, 1, 1, 4, 9, 1, 1, 11, 1, 1, 3, 79, 3, 2,
    11, 2, 1, 103, 1, 53, 1, 3, 8, 21, 2, 57, 2, 1, 1, 1, 1, 12, 1, 9, 1, 14, 7, 3, 5, 67, 1, 2, 6, 1, 1, 2, 1, 1,
    3, 4, 3, 1, 1, 1, 2, 1, 2, 8, 2, 85, 8, 2, 3, 1, 1, 4, 5, 10, 2, 1, 2, 81, 1, 2, 6, 1, 1, 2, 1, 1, 2, 1, 2, 2,
    1, 232, 1, 2, 4, 6, 2, 1, 25, 4, 2, 85, 8, 2, 1, 1, 5, 28, 13, 62, 1, 1, 1, 2, 8, 1, 1, 99, 1, 1, 1, 2, 4, 1,
    5, 16, 4, 239, 9, 1, 3, 244, 1, 10, 4, 4, 4, 141, 4, 2, 2, 4, 1, 1, 1, 30, 10, 40, 6, 2, 13, 9, 6, 2, 3, 46,
    13, 1, 5, 1, 5, 93, 10, 86, 1, 1, 3, 1, 1, 122, 1, 78, 7, 1, 6, 1, 1, 1, 5, 42, 2, 32, 22, 2, 7, 1, 2, 1, 2,
    122, 6, 3, 1, 1, 2, 1, 7, 1, 1, 72, 2, 3, 1, 1, 1, 347, 2, 2, 2, 7, 2, 52, 5, 5, 16, 10, 1, 122, 29, 13, 1,
    1136, 5, 2940, 2, 1101, 1, 6, 15, 11464, 12, 3, 3, 2366, 2, 128, 6, 58, 16, 4, 2, 551, 3, 295, 4, 180, 1, 63,
    4, 79, 1, 1, 1, 11, 2, 19626, 4, 3936, 240, 10, 3, 3, 436, 6, 23, 15, 17, 15, 46, 2, 23, 9, 116, 60, 246, 10,
    39, 2, 74, 8, 112, 21, 70, 186, 87, 874, 1, 25, 1, 31, 1, 25, 1, 31, 1, 25, 1, 31, 1, 25, 1, 31, 1, 25, 1, 60,
    652, 15, 5, 1, 15, 1360, 7, 1, 17, 2, 7, 1, 2, 1, 5, 100, 1, 160, 7, 24, 1, 350, 1, 61, 4, 15, 1, 492, 4, 254,
    2, 15, 1, 227, 1, 2, 1, 7, 2, 5, 1, 474, 7, 109, 7, 19, 2, 844, 1, 3, 1, 125, 1, 449, 2, 270, 44, 4, 100, 12,
    15, 2, 15, 1, 15, 1, 37, 23, 161, 56, 29, 13, 44, 4, 9, 7, 2, 14, 6, 154, 985, 3, 17, 3, 13, 3, 218, 6, 12, 4,
    1, 15, 12, 4, 56, 8, 10, 6, 40, 8, 30, 2, 12, 4, 2, 14, 9, 39, 344, 8, 14, 2, 13, 3, 11, 3, 57, 1, 1, 4, 16, 2,
    12, 4, 10, 7, 147, 1, 92, 10, 1
};
/* Dashes, spaces and line breaks. */
static const uint16_t underscores[][2] = {
    {0x85, 0x85}, {0xa0, 0xa0}, {0x58a, 0x58a}, {0x5be, 0x5be}, {0x1400, 0x1400}, {0x1680, 0x1680},
    {0x1806, 0x1806}, {0x2000, 0x200a}, {0x2010, 0x2015}, {0x2028, 0x2029}, {0x202f, 0x202f}, {0x205f, 0x205f},
    {0x2e17, 0x2e17}, {0x2e1a, 0x2e1a}, {0x2e3a, 0x2e3b}, {0x2e40, 0x2e40}, {0x2e5d, 0x2e5d}, {0x3000, 0x3000},
    {0x301c, 0x301c}, {0x3030, 0x3030}, {0x30a0, 0x30a0}, {0xfe31, 0xfe32}, {0xfe58, 0xfe58}, {0xfe63, 0xfe63}
};

/* What a character of a name turns into: 0 when it is dropped, or '.' when it
 * makes the whole name unusable. */
static unsigned fold_letter(uint32_t v) {
    if (v >= 0xff01 && v <= 0xff5e) v -= 0xfee0;
    if (v < 0x80) {
        if (is_digit((uint8_t)v) || ((v | 0x20) >= 'a' && (v | 0x20) <= 'z')) return v;
        if (v == '_' || v == '-' || v == ' ' || (v >= '\t' && v <= '\r')) return '_';
        return v < 0x20 || v == 0x7f ? '.' : 0;
    }
    if (v == 0x212a || v == 0x212b) return v == 0x212a ? 'K' : 'A';     /* kelvin, angstrom */
    if (v >= 0xc0 && v < 0xc0 + sizeof fold_latin - 1 && fold_latin[v - 0xc0] != '.')
        return (uint8_t)fold_latin[v - 0xc0];
    if (v >= 0x1e00 && v < 0x1e00 + sizeof fold_vietnamese - 1) return (uint8_t)fold_vietnamese[v - 0x1e00];
    for (size_t i = 0; i < COUNT(underscores); i++)
        if (v >= underscores[i][0] && v <= underscores[i][1]) return '_';
    if (v == 0x10d6e || v == 0x10ead) return '_';
    bool tag = (v >= 0xe0020 && v < 0xe0080) || (v >= 0xe0100 && v < 0xe01f0);
    return tag || in_steps(dropped_steps, COUNT(dropped_steps), v) ? 0 : '.';
}

static bool variable_name(Catalog *cat, const Sym *name, Sym **out) {
    Ctx *c = cat->c;
    size_t base = c->scratch_size;
    for (const uint8_t *p = name->bytes, *end = p + name->size; p < end;) {
        uint8_t b = (uint8_t)fold_letter(next_scalar(&p));
        if (b == '.') {
            c->scratch_size = base;
            break;
        }
        if (b && !scratch(c, &b, 1)) return false;
    }
    if (c->scratch_size == base && !scratch(c, "value", 5)) return false;
    return scratch_sym(cat, base, out);
}

static int compare_substitutions(const void *a, const void *b) {
    const Substitution *x = a, *y = b;
    return compare_syms(x->name->same, y->name->same);
}

static bool build_scope(Catalog *cat, const Node *substitutions, Scope *scope) {
    Ctx *c = cat->c;
    size_t count = substitutions->as.list.count;
    scope->count = count;
    scope->items = arena(c, count * sizeof *scope->items);
    if (!scope->items) return false;
    for (size_t i = 0; i < count; i++) {
        const Node *name = &substitutions->as.list.items[2 * i], *body = name + 1;
        const Node *format = member(body, "formatSpecifier"), *number = member(body, "argNum");
        const Node *variations = member(body, "variations"), *unit = member(body, "stringUnit");
        Substitution *s = &scope->items[i];
        *s = (Substitution){.name = name->as.string, .body = body};
        if (format) s->format = format->as.string;
        if (number) s->number = number->kind == N_INT ? (uint32_t)number->as.integer : (uint32_t)number->as.real;
        if (variations) {
            if (variations->as.list.count > 1)
                return cat_fail(cat, variations, "a string can only be varied by one property at each level");
            s->variations = variations;
            s->plural = member(variations, "plural");
        } else {
            s->text = member(unit, "value");
        }
        if (!variable_name(cat, s->name, &s->clean)) return false;
        if (is_text(s->clean, "NSStringLocalizedFormatKey"))
            return cat_fail(cat, name, "substitution name is reserved");
    }
    qsort(scope->items, count, sizeof *scope->items, compare_substitutions);
    scope->stamp = ++c->stamp;
    for (size_t i = 0; i < count; i++) {
        scope->items[i].name->same->stamp = scope->stamp;
        scope->items[i].name->same->index = (uint32_t)i;
    }
    return true;
}

static bool check_cycles(Catalog *cat, const Scope *scope, Substitution *sub, unsigned depth);

/* Raises *height to that of the references in `body`. */
static bool check_body_cycles(Catalog *cat, const Scope *scope, const Node *body, unsigned depth,
                              unsigned *height) {
    const Node *variations = member(body, "variations");
    for (size_t i = 0; variations && i < variations->as.list.count; i++) {
        const Node *cases = &variations->as.list.items[2 * i + 1];
        for (size_t k = 0; k < cases->as.list.count; k++)
            if (!check_body_cycles(cat, scope, &cases->as.list.items[2 * k + 1], depth, height)) return false;
    }
    if (variations) return true;
    const Node *text = member(member(body, "stringUnit"), "value");
    Scan s = scan_text(text->as.string);
    Token t;
    while (next_token(&s, &t)) {
        if (t.kind != K_REFERENCE) continue;
        Substitution *next;
        if (!find_substitution(cat, scope, t.name, &next)) return false;
        if (!next) continue;
        if (next->state == OPEN) return cat_fail(cat, text, "substitution refers to itself");
        if (next->state == UNSEEN && !check_cycles(cat, scope, next, depth + 1)) return false;
        if (next->height >= *height) *height = next->height + 1;
    }
    return true;
}

/* Cycles are an error even among substitutions that nothing uses. The limit
 * keeps every later walk along the references shallow, whatever their order. */
static bool check_cycles(Catalog *cat, const Scope *scope, Substitution *sub, unsigned depth) {
    sub->state = OPEN;
    if (depth <= 200 && !check_body_cycles(cat, scope, sub->body, depth, &sub->height)) return false;
    if (depth + sub->height > 200)
        return fail(cat->c, AC_ERR_LIMIT, sub->body->extra, "substitutions are nested too deeply");
    sub->state = DONE;
    return true;
}

/* Whether every plural in here has the case for all numbers. */
static bool has_other(const Node *variations) {
    for (size_t i = 0; variations && i < variations->as.list.count; i++) {
        const Node *cases = &variations->as.list.items[2 * i + 1];
        if (is_text(cases[-1].as.string, "plural") && cases->as.list.count && !member(cases, "other")) return false;
        for (size_t k = 0; k < cases->as.list.count; k++)
            if (!has_other(member(&cases->as.list.items[2 * k + 1], "variations"))) return false;
    }
    return true;
}

static bool compile_localization(Catalog *cat, const Node *entry, const Node *body) {
    Ctx *c = cat->c;
    const Node *variations = member(body, "variations"), *set = member(body, "stringSet");
    const Node *unit = member(body, "stringUnit"), *substitutions = member(body, "substitutions");
    const Node *extraction = member(entry, "extractionState");
    Scope storage, *scope = NULL;
    Value v = {0};
    if (substitutions && !substitutions->as.list.count) substitutions = NULL;
    if (!variations && cat->language == cat->source && (set || !substitutions)) {
        /* The runtime falls back to the key, so untouched source text is left out. */
        bool kept = extraction && (is_text(extraction->as.string, "manual") ||
                                   is_text(extraction->as.string, "migrated"));
        if (!kept && is_text(member(set ? set : unit, "state")->as.string, "new")) return true;
    }
    if (set && !variations) {
        const Node *values = member(set, "values");
        for (size_t i = 0; i < values->as.list.count; i++) {
            char index[24];
            int n = snprintf(index, sizeof index, "[%zu]", i);
            size_t base = c->scratch_size;
            Sym *key, *value = values->as.list.items[i].as.string;
            if (!scratch(c, "#!SET#!_", 8) || !scratch(c, cat->key->bytes, cat->key->size) ||
                !scratch(c, index, (size_t)n) || !scratch_sym(cat, base, &key) ||
                !add_entry(cat, false, key, string_node(value, F_SHARED))) return false;
        }
        return true;
    }
    if (substitutions) {
        if (!build_scope(cat, substitutions, &storage)) return false;
        for (size_t i = 0; i < storage.count; i++)
            if (storage.items[i].state == UNSEEN && !check_cycles(cat, &storage, &storage.items[i], 0))
                return false;
        scope = &storage;
    } else if (variations) {
        /* Only the text of a string that does not vary may name what is not there. */
        storage = (Scope){.stamp = ++c->stamp};
        scope = &storage;
    }
    cat->path_count = 0;
    cat->in_device = cat->in_width = cat->has_fallback = cat->partial = false;
    for (size_t i = 0; scope && i < scope->count; i++)
        cat->partial |= !has_other(scope->items[i].variations);
    if (variations) {
        if (!compile_variations(cat, scope, NULL, variations, &v)) return false;
        return !v.present || add_entry(cat, true, cat->key, v.node);
    }
    if (!compile_text(cat, scope, NULL, member(unit, "value"), &v)) return false;
    return !v.present || add_entry(cat, scope != NULL, cat->key, v.node);
}

/* An argument that some localization of a string uses. */
typedef struct {
    uint32_t number;
    bool unused;                /* declared by a substitution, but not in its text */
    uint32_t order;             /* among equal arguments, the lowest goes first */
    const Sym *language;        /* NULL for the source language */
    Slice type, label;
} Argument;

typedef struct {
    Catalog *cat;
    Argument *items;
    size_t count, cap;
    const Node *substitutions;  /* of the current localization, or NULL */
    uint32_t stamp;             /* carried by their names */
    uint32_t *starts, *queue;   /* first argument of each, or 0; those a text referred to */
    size_t queued, taken;
    bool *placed, *done;        /* the text that refers to it gave it a number; counted */
    bool blocked;
} Arguments;

static bool add_argument(Arguments *a, uint32_t number, Slice type, Slice label) {
    if (!grow((void **)&a->items, &a->cap, sizeof *a->items, a->count + 1)) return no_memory(a->cat->c);
    a->items[a->count++] = (Argument){.number = number, .type = type, .label = label};
    return true;
}

/* `own` is the substitution that the text belongs to; its arguments count from
 * its own one. A reference takes a number too, unless its substitution has one. */
static bool text_arguments(Arguments *a, const Sym *text, uint32_t start, const Node *own) {
    Scan s = scan_text(text);
    Token t;
    uint32_t next = start;
    const Node *format = member(own, "formatSpecifier");
    Slice type = format ? format_type(format->as.string) : (Slice){(const uint8_t *)"arg", 3};
    while (next_token(&s, &t)) {
        if (t.kind == K_ARG) {
            if (!add_argument(a, start, type, (Slice){0})) return false;
        } else if (t.kind != K_TEXT && t.kind != K_REFERENCE) {
            Slice own_type = t.kind == K_SPEC ? t.type : (Slice){(const uint8_t *)"arg", 3};
            if (!add_argument(a, t.number ? t.number : next++, own_type, t.label)) return false;
        } else if (t.kind == K_REFERENCE) {
            bool ascii;
            utf8_valid(t.name.bytes, t.name.size, false, &ascii);
            Sym *name = intern(a->cat->c, t.name.bytes, t.name.size, ascii);
            if (!name || !find_same(a->cat->c, name)) return false;
            name = name->same;
            bool known = a->substitutions && name->stamp == a->stamp;
            uint32_t number = t.number ? t.number : known && a->starts[name->index] ? 0 : next++;
            if (!known || !number || a->placed[name->index]) continue;
            a->starts[name->index] = number;
            a->placed[name->index] = true;
            a->queue[a->queued++] = name->index;
        }
    }
    return true;
}

static bool body_arguments(Arguments *a, const Node *body, uint32_t start, const Node *own) {
    const Node *variations = member(body, "variations");
    const Node *text = member(member(body, "stringUnit"), "value");
    if (!variations) return !text || text_arguments(a, text->as.string, start, own);
    for (size_t i = 0; i < variations->as.list.count; i++) {
        const Node *cases = &variations->as.list.items[2 * i + 1];
        for (size_t k = 0; k < cases->as.list.count; k++)
            if (!body_arguments(a, &cases->as.list.items[2 * k + 1], start, own)) return false;
    }
    return true;
}

static int compare_slices(Slice a, Slice b) {
    int order = memcmp(a.bytes, b.bytes, a.size < b.size ? a.size : b.size);
    return order ? order : (a.size > b.size) - (a.size < b.size);
}

typedef struct {
    Slice rest;
    enum { AT_START, IN_ACRONYM, IN_WORD, AT_WORD } state;
} Symbol;

/* The next letter of the symbol that a label turns into: words are joined, and
 * each but the first is capitalized. Returns 0 at the end. */
static unsigned symbol_letter(Symbol *s) {
    while (s->rest.size) {
        unsigned b = *s->rest.bytes++, letter = b | 0x20;
        s->rest.size--;
        bool upper = b >= 'A' && b <= 'Z', lower = b >= 'a' && b <= 'z';
        if (upper || lower) {
            bool raise = s->state == AT_WORD, lead = s->state == AT_START || raise;
            bool drop = upper && (s->state == AT_START || s->state == IN_ACRONYM);
            s->state = upper && (lead || s->state == IN_ACRONYM) ? IN_ACRONYM : IN_WORD;
            return raise ? letter & 0xdf : drop ? letter : b;
        }
        if (is_digit((uint8_t)b) || b >= 0x80) {
            s->state = b < 0x80 ? AT_WORD : IN_WORD;
            return b;
        }
        if (s->state == AT_START && b == '_' && !(s->rest.size && is_digit(*s->rest.bytes))) return b;
        if (s->state != AT_START) s->state = AT_WORD;
    }
    return 0;
}

/* Whether two labels turn into one symbol, or how the symbols are ordered. */
static int compare_labels(Slice a, Slice b) {
    Symbol s = {a, AT_START}, t = {b, AT_START};
    for (;;) {
        unsigned x = symbol_letter(&s), y = symbol_letter(&t);
        if (x != y) return x < y ? -1 : 1;
        if (!x) return 0;
    }
}

#define ORDER_BY(a, b) if ((a) != (b)) return (a) < (b) ? -1 : 1

static int compare_arguments(const void *a, const void *b) {
    const Argument *x = a, *y = b;
    ORDER_BY(x->number, y->number);
    if (x->language != y->language)
        return !x->language ? -1 : !y->language ? 1 : compare_syms(y->language, x->language);
    ORDER_BY(x->unused, y->unused);
    ORDER_BY(x->order, y->order);
    int order = compare_slices(x->type, y->type);
    return order ? order : compare_slices(x->label, y->label);
}

static int compare_by_label(const void *a, const void *b) {
    return compare_slices(((const Argument *)a)->label, ((const Argument *)b)->label);
}

static int compare_by_symbol(const void *a, const void *b) {
    int order = compare_labels(((const Argument *)a)->label, ((const Argument *)b)->label);
    return order ? order : compare_by_label(a, b);
}

/* Leave one entry per argument from items[base] on. Uses that differ block;
 * a mere declaration gives way to a use. */
static void merge_arguments(Arguments *a, size_t base) {
    size_t kept = base;
    if (a->count - base > 1) qsort(a->items + base, a->count - base, sizeof *a->items, compare_arguments);
    for (size_t i = base; i < a->count; i++) {
        const Argument *last = kept > base ? &a->items[kept - 1] : NULL, *x = &a->items[i];
        if (!last || last->number != x->number) a->items[kept++] = *x;
        else if (!x->unused) a->blocked |= compare_slices(last->type, x->type) || compare_slices(last->label, x->label);
    }
    a->count = kept;
}

/* Within one text no two arguments may have the same label. */
static void check_labels(Arguments *a, size_t base) {
    Argument *items = a->items + base;
    size_t count = a->count - base;
    if (count > 1) qsort(items, count, sizeof *items, compare_by_label);
    for (size_t i = 1; i < count; i++)
        a->blocked |= items[i].label.size && !compare_by_label(&items[i], &items[i - 1]);
}

/* Different labels, wherever they are used, may not turn into the same symbol. */
static void check_symbols(Arguments *a) {
    if (a->count > 1) qsort(a->items, a->count, sizeof *a->items, compare_by_symbol);
    for (size_t i = 1; i < a->count; i++) {
        Slice label = a->items[i].label, last = a->items[i - 1].label;
        a->blocked |= compare_slices(label, last) && !compare_labels(label, last) && compare_labels(label, (Slice){0});
    }
}

static bool substitution_arguments(Arguments *a, size_t index) {
    const Node *body = &a->substitutions->as.list.items[2 * index + 1], *format = member(body, "formatSpecifier");
    size_t base = a->count;
    uint32_t start = a->starts[index];
    if (a->done[index]) return true;
    a->done[index] = true;
    if (!body_arguments(a, body, start ? start : 1, body)) return false;
    merge_arguments(a, base);
    if (!format || !start) return true;
    /* Its own argument has the declared type, whatever its text says. */
    Slice type = format_type(format->as.string);
    for (size_t i = base; i < a->count; i++) {
        if (a->items[i].number != start) continue;
        a->items[i].type = type;
        a->items[i].label = (Slice){0};
        return true;
    }
    if (!add_argument(a, start, type, (Slice){0})) return false;
    a->items[a->count - 1].unused = true;
    return true;
}

static bool localization_arguments(Arguments *a, const Node *body, const Sym *language) {
    Ctx *c = a->cat->c;
    size_t base = a->count, count = 0;
    const Node *all = member(body, "substitutions");
    a->substitutions = NULL;
    if (all && all->as.list.count) {
        count = all->as.list.count;
        a->substitutions = all;
        a->stamp = ++c->stamp;
        a->queued = a->taken = 0;
        a->starts = arena(c, count * sizeof *a->starts);
        a->queue = arena(c, count * sizeof *a->queue);
        a->placed = arena(c, count * sizeof *a->placed);
        a->done = arena(c, count * sizeof *a->done);
        if (!a->starts || !a->queue || !a->placed || !a->done) return false;
        for (size_t i = 0; i < count; i++) {
            Sym *name = all->as.list.items[2 * i].as.string->same;
            const Node *number = member(&all->as.list.items[2 * i + 1], "argNum");
            name->stamp = a->stamp;
            name->index = (uint32_t)i;
            a->starts[i] = !number ? 0 : number->kind == N_INT ? (uint32_t)number->as.integer
                                                               : (uint32_t)number->as.real;
            a->placed[i] = a->done[i] = false;
        }
    }
    /* The texts of a set only have to be sound, each on its own. */
    const Node *values = member(member(body, "stringSet"), "values");
    for (size_t i = 0; values && i < values->as.list.count; i++) {
        if (!text_arguments(a, values->as.list.items[i].as.string, 1, NULL)) return false;
        merge_arguments(a, base);
        check_labels(a, base);
        a->count = base;
    }
    if (!body_arguments(a, body, 1, NULL)) return false;
    for (size_t i = 0; i <= count; i++) {
        while (a->substitutions && a->taken < a->queued)
            if (!substitution_arguments(a, a->queue[a->taken++])) return false;
        if (i == count) break;
        if (!substitution_arguments(a, i)) return false;
    }
    merge_arguments(a, base);
    check_labels(a, base);
    for (size_t i = base; i < a->count; i++) {
        a->items[i].language = language;
        a->items[i].unused = false;
    }
    return true;
}

/* Whether a manually managed string takes well-formed arguments. Such strings
 * are given an entry in every language, because code refers to them by symbol. */
static bool has_arguments(Catalog *cat, const Node *localizations, bool *result) {
    static const char *const types[] = {"@", "d", "u", "f", "g", "ld", "lu", "lf", "lld", "llu"};
    Arguments a = {.cat = cat};
    bool good = cat->source_body || text_arguments(&a, cat->key, 1, NULL);
    /* The key stands in for the source text, but its last use of an argument
     * decides, without regard to the others. */
    for (size_t i = 0; i < a.count; i++) a.items[i].order = UINT32_MAX - (uint32_t)i;
    for (size_t i = 0; good && localizations && i < localizations->as.list.count; i++) {
        const Node *language = &localizations->as.list.items[2 * i], *body = language + 1;
        if (body->kind != N_NULL)
            good = localization_arguments(&a, body, body == cat->source_body ? NULL : language->as.string);
    }
    /* The source language decides what an argument is, or else the last language. */
    uint32_t last = 0;
    if (good) check_symbols(&a);
    if (good && a.count > 1) qsort(a.items, a.count, sizeof *a.items, compare_arguments);
    for (size_t i = 0; good && i < a.count; i++) {
        const Argument x = a.items[i];
        if (x.number == last) continue;
        size_t k = 0;
        while (k < COUNT(types) && !slice_is(x.type, types[k])) k++;
        a.blocked |= x.number != last + 1 || k == COUNT(types);
        last = x.number;
    }
    free(a.items);
    *result = good && last && !a.blocked;
    return good;
}

static bool compile_entry(Catalog *cat, const Node *name) {
    const Node *entry = name + 1, *localizations = member(entry, "localizations");
    const Node *extraction = member(entry, "extractionState"), *symbol = member(entry, "generatesSymbol");
    cat->key = name->as.string;
    cat->source_body = NULL;
    for (size_t i = 0; localizations && i < localizations->as.list.count; i++) {
        const Node *language = &localizations->as.list.items[2 * i];
        if (language[1].kind != N_NULL && language->as.string->language - 1 == cat->source)
            cat->source_body = language + 1;
    }
    for (size_t i = 0; localizations && i < localizations->as.list.count; i++) {
        const Node *language = &localizations->as.list.items[2 * i];
        if (language[1].kind == N_NULL || language->as.string->language == NO_LANGUAGE) continue;
        cat->language = language->as.string->language - 1;
        Language *l = &cat->languages[cat->language];
        if (l->seen == entry) return cat_fail(cat, language, "two localizations use the same language directory");
        l->seen = entry;
        if (!compile_localization(cat, entry, language + 1)) return false;
    }
    bool manual = extraction && is_text(extraction->as.string, "manual");
    if (!manual && !(extraction && is_text(extraction->as.string, "migrated"))) return true;
    bool has_source = cat->source_body != NULL, everywhere = false;
    if (manual && !(symbol && !symbol->as.integer) &&
        !has_arguments(cat, localizations, &everywhere)) return false;
    if (!everywhere && has_source) return true;
    Node key = *name;
    Sym *text;
    if (!expand_sym(cat, NULL, NULL, &key, REFS_ANY, &text)) return false;
    for (uint32_t i = everywhere ? 0 : cat->source; i < cat->language_count; i++) {
        if (cat->languages[i].seen == entry) continue;
        cat->language = i;
        if (!add_entry(cat, false, cat->key, string_node(text, F_SHARED))) return false;
        if (!everywhere) break;
    }
    return true;
}

static bool same_letters(const Sym *a, const Sym *b) {
    size_t i = 0;
    while (i < a->size && i < b->size &&
           (a->bytes[i] == b->bytes[i] ||
            ((a->bytes[i] ^ b->bytes[i]) == 0x20 && (a->bytes[i] | 0x20) >= 'a'))) i++;
    return a->size == b->size && i == a->size;
}

static bool write_language(Catalog *cat, const Language *l, const Sym *name, const char *table, AcOutputs *out) {
    for (int k = 0; k < 2; k++) {
        const Entries *e = k ? &l->dicts : &l->strings;
        if (!e->count) continue;
        Node dict = {.kind = N_DICT, .as.list = {e->items, e->count}};
        size_t n = name->size + strlen(table) + 24;
        AcOutput *file = &out->items[out->count];
        file->path = malloc(n);
        if (!file->path) return no_memory(cat->c);
        out->count++;
        snprintf(file->path, n, "%.*s.lproj/%s.strings%s", (int)name->size, (const char *)name->bytes, table,
                 k ? "dict" : "");
        if (!write_plist(cat->c, &dict, ORDER_SORTED, &file->contents)) return false;
    }
    return true;
}

static bool compile_catalog(Catalog *cat, const char *table, AcOutputs *out) {
    static const char *const words[] = {
        "NSStringLocalizedFormatKey", "NSStringFormatSpecTypeKey", "NSStringPluralRuleType",
        "NSStringFormatValueTypeKey", "NSStringDeviceSpecificRuleType", "NSStringVariableWidthRuleType", "value"
    };
    Ctx *c = cat->c;
    Node root;
    const Node *source, *strings, *version;
    if (!parse_json(c, &root)) return false;
    if (root.kind != N_DICT) return cat_fail(cat, &root, "expected an object");
    version = member(&root, "version");
    if (!typed(cat, &root, "sourceLanguage", N_STRING, REQUIRED, &source) ||
        !typed(cat, &root, "strings", N_DICT, REQUIRED, &strings)) return false;
    if (!version) return cat_fail(cat, &root, "missing required key 'version'");
    if (version->kind == N_BOOL || version->kind == N_ARRAY || version->kind == N_DICT)
        return cat_fail(cat, version, "expected a string for 'version'");
    for (size_t i = 0; i < W_COUNT; i++)
        if (!slice_node(cat, (Slice){(const uint8_t *)words[i], strlen(words[i])}, &cat->words[i])) return false;
    if (!find_language(cat, source, true)) return false;
    cat->source = source->as.string->language - 1;
    size_t count = strings->as.list.count;
    for (size_t i = 0; i < count; i++) {
        const Node *name = &strings->as.list.items[2 * i];
        cat->key = name->as.string;
        cat->language = UINT32_MAX;
        if (!check_entry(cat, name + 1)) return false;
        const Node *localizations = member(name + 1, "localizations");
        for (size_t k = 0; localizations && k < localizations->as.list.count; k++) {
            const Node *language = &localizations->as.list.items[2 * k];
            if (language[1].kind == N_NULL) continue;
            if (!find_language(cat, language, false)) return false;
            if (language->as.string->language != NO_LANGUAGE)
                cat->languages[language->as.string->language - 1].localized = true;
        }
    }
    for (size_t i = 0; i < count; i++)
        if (!compile_entry(cat, &strings->as.list.items[2 * i])) return false;
    cat->key = NULL;
    if (!cat->language_count) return true;
    out->items = calloc(cat->language_count + 1, 2 * sizeof *out->items);
    if (!out->items) return no_memory(c);
    /* The source language is also written under the exact name the catalog gives
     * it, which `iw` or `zh_Hans` would lose. Names that differ only in case
     * are one directory on the usual volume, so those stay canonical. */
    const Sym *given = source->as.string;
    for (size_t i = 0; i < cat->language_count; i++) {
        const Language *l = &cat->languages[i];
        bool canonical = i != cat->source || l->localized;
        if (canonical && !write_language(cat, l, l->name, table, out)) return false;
        if ((!canonical || (i == cat->source && !same_letters(given, l->name))) &&
            !write_language(cat, l, given, table, out)) return false;
    }
    qsort(out->items, out->count, sizeof *out->items, compare_outputs);
    return true;
}

bool ac_xcstrings_compile(const void *data, size_t size, const char *table, AcOutputs *out, AcError *err) {
    if (err) memset(err, 0, sizeof *err);
    if (!out) return set_error(err, AC_ERR_ARGUMENT, "no output list");
    *out = (AcOutputs){0};
    if (!data && size) return set_error(err, AC_ERR_ARGUMENT, "no input data");
    if (!table || !*table || strchr(table, '/')) return set_error(err, AC_ERR_ARGUMENT, "invalid table name");
    if (!size) return set_error(err, AC_ERR_SYNTAX, "input is empty");
    if (size > INPUT_LIMIT) return set_error(err, AC_ERR_LIMIT, "input is too large");
    Ctx c = {.strict = true};
    Catalog cat = {.c = &c, .budget = ((size_t)64 << 20) + size * 16};
    bool good = decode_json(&c, data, size) && compile_catalog(&cat, table, out);
    if (!good) {
        report(&c, err);
        ac_outputs_free(out);
    }
    for (size_t i = 0; i < cat.language_count; i++) {
        free(cat.languages[i].strings.items);
        free(cat.languages[i].dicts.items);
    }
    free(cat.languages);
    ctx_free(&c);
    return good;
}

/* FILES */

static bool io_error(AcError *err, const char *action, const char *path) {
    return set_error(err, errno == ENOMEM ? AC_ERR_MEMORY : AC_ERR_IO, "cannot %s '%s': %s", action, path,
                     strerror(errno));
}

static bool read_all(int fd, const char *path, AcBuffer *out, AcError *err) {
    struct stat st;
    size_t cap = 0;
    *out = (AcBuffer){0};
    if (fstat(fd, &st)) return io_error(err, "read", path);
    if (!S_ISREG(st.st_mode)) return set_error(err, AC_ERR_IO, "'%s' is not a regular file", path);
    if ((uintmax_t)st.st_size > INPUT_LIMIT) return set_error(err, AC_ERR_LIMIT, "'%s' is too large", path);
    size_t need = (size_t)st.st_size + 1;
    for (;;) {
        if (out->size > INPUT_LIMIT) {
            ac_buffer_free(out);
            return set_error(err, AC_ERR_LIMIT, "'%s' is too large", path);
        }
        if (!grow((void **)&out->data, &cap, 1, need)) {
            ac_buffer_free(out);
            return set_error(err, AC_ERR_MEMORY, "out of memory");
        }
        ssize_t n = read(fd, out->data + out->size, cap - out->size);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            io_error(err, "read", path);
            ac_buffer_free(out);
            return false;
        }
        if (!n) return true;
        out->size += (size_t)n;
        need = out->size + 1;
    }
}

static bool read_file(const char *path, AcBuffer *out, AcError *err) {
    *out = (AcBuffer){0};
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return io_error(err, "open", path);
    bool good = read_all(fd, path, out, err);
    close(fd);
    return good;
}

static bool write_all(int fd, const uint8_t *p, size_t size) {
    while (size) {
        ssize_t n = write(fd, p, size < (size_t)1 << 30 ? size : (size_t)1 << 30);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return false;
        p += n;
        size -= (size_t)n;
    }
    return true;
}

/* Write a sibling temporary and rename it over `name`, so that readers see the
 * old file or the new one. The contents come from `from` when that is >= 0. */
static bool replace_at(int dir, const char *name, const char *path, const uint8_t *data, size_t size, int from,
                       AcError *err) {
    char temporary[64];
    int fd = -1;
    struct stat st;
    if (from >= 0 && fstat(from, &st)) return io_error(err, "read", path);
    mode_t mode = from >= 0 && st.st_mode & 0111 ? 0755 : 0644;
    for (unsigned i = 0; fd < 0 && i < 10000; i++) {
        snprintf(temporary, sizeof temporary, ".ac-%ld-%u.tmp", (long)getpid(), i);
        fd = openat(dir, temporary, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode);
        if (fd < 0 && errno != EEXIST) break;
    }
    if (fd < 0) return io_error(err, "create", path);
    bool good = true;
    if (from < 0) {
        good = write_all(fd, data, size);
    } else {
        uint8_t buffer[16384];
        for (;;) {
            ssize_t n = read(from, buffer, sizeof buffer);
            if (n < 0 && errno == EINTR) continue;
            good = n >= 0 && write_all(fd, buffer, (size_t)n);
            if (!good || !n) break;
        }
    }
    int saved = errno;
    if (close(fd) && good) {
        good = false;
        saved = errno;
    }
    if (good && renameat(dir, temporary, dir, name)) {
        good = false;
        saved = errno;
    }
    if (good) return true;
    unlinkat(dir, temporary, 0);
    errno = saved;
    return io_error(err, "write", path);
}

static bool replace_file(const char *path, const AcBuffer *contents, AcError *err) {
    const char *slash = strrchr(path, '/'), *name = slash ? slash + 1 : path;
    if (!*name) return set_error(err, AC_ERR_ARGUMENT, "'%s' does not name a file", path);
    size_t n = !slash ? 1 : slash == path ? 1 : (size_t)(slash - path);
    char *parent = malloc(n + 1);
    if (!parent) return set_error(err, AC_ERR_MEMORY, "out of memory");
    memcpy(parent, slash ? path : ".", n);
    parent[n] = 0;
    int dir = open(parent, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    free(parent);
    if (dir < 0) return io_error(err, "create", path);
    bool good = replace_at(dir, name, path, contents->data, contents->size, -1, err);
    close(dir);
    return good;
}

static bool compile_file(const char *input, const char *output, AcInputFormat format, bool table, AcError *err) {
    if (err) memset(err, 0, sizeof *err);
    if (!input || !output) return set_error(err, AC_ERR_ARGUMENT, "missing path");
    AcBuffer in, out;
    if (!read_file(input, &in, err)) return false;
    bool good = compile_plist(in.data, in.size, format, table ? A_TABLE : A_PLIST, &out, err);
    ac_buffer_free(&in);
    if (!good) return false;
    good = replace_file(output, &out, err);
    ac_buffer_free(&out);
    return good;
}

bool ac_plist_compile_file(const char *input, const char *output, AcInputFormat format, AcError *err) {
    return compile_file(input, output, format, false, err);
}

bool ac_strings_compile_file(const char *input, const char *output, AcError *err) {
    return compile_file(input, output, AC_INPUT_AUTO, true, err);
}

/* STAGING */

/* Everything is compiled before anything is written, so a bad source file
 * leaves the bundle alone. Paths are opened one component at a time without
 * following links; a link in the source is resolved first and has to point
 * back into the tree. */

typedef struct {
    char *path;                 /* relative to the bundle */
    char *source;               /* tree-relative file to copy, or NULL for contents */
    AcBuffer contents;
} StagedFile;

typedef struct Ancestor {
    const struct Ancestor *up;
    dev_t device;
    ino_t inode;
    unsigned depth;
} Ancestor;

typedef struct {
    char **items;
    size_t count, cap;
} Names;

typedef struct {
    AcError *err;
    char *where;                /* the source file an error belongs to */
    char *root_path;
    int root;
    bool has_bundle;
    dev_t bundle_device;
    ino_t bundle_inode;
    StagedFile *files;
    size_t count, cap, visited;
    Names tables, catalogs;     /* directory/name keys, for conflicts */
    AcStageStats stats;
} Stage;

static bool stage_memory(Stage *s) { return set_error(s->err, AC_ERR_MEMORY, "out of memory"); }

/* `a/b`, or a copy of the other when one is empty. */
static char *join_path(const char *a, const char *b) {
    size_t n = strlen(a), m = strlen(b);
    char *p = malloc(n + m + 2);
    if (!p) return NULL;
    memcpy(p, a, n);
    if (n && m) p[n++] = '/';
    memcpy(p + n, b, m + 1);
    return p;
}

static bool add_name(Names *names, char *name) {
    if (!name || !grow((void **)&names->items, &names->cap, sizeof *names->items, names->count + 1)) {
        free(name);
        return false;
    }
    names->items[names->count++] = name;
    return true;
}

static void free_names(Names *names) {
    for (size_t i = 0; i < names->count; i++) free(names->items[i]);
    free(names->items);
}

static int compare_names(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static bool ends_with(const char *name, const char *suffix) {
    size_t n = strlen(name), m = strlen(suffix);
    if (n <= m) return false;
    for (size_t i = 0; i < m; i++) {
        char ch = name[n - m + i];
        if ((ch >= 'A' && ch <= 'Z' ? ch | 0x20 : ch) != suffix[i]) return false;
    }
    return true;
}

static bool is_lproj(const char *name) {
    size_t n = strlen(name);
    return n > 6 && !strcmp(name + n - 6, ".lproj");
}

/* Open `path` below `base` without following any symbolic link. With `create`,
 * missing parents are made and the parent directory itself is returned. */
static int open_beneath(int base, const char *path, int flags, bool create) {
    int dir = -1;
    for (;;) {
        char name[NAME_MAX + 1];
        const char *slash = strchr(path, '/');
        size_t n = slash ? (size_t)(slash - path) : strlen(path);
        int parent = dir < 0 ? base : dir, next = -1;
        if (create && !slash) return dir < 0 ? openat(base, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC) : dir;
        if (n > NAME_MAX) {
            errno = ENAMETOOLONG;
        } else {
            memcpy(name, path, n);
            name[n] = 0;
            if (!create || !mkdirat(parent, name, 0755) || errno == EEXIST)
                next = openat(parent, n ? name : ".", O_NOFOLLOW | O_CLOEXEC |
                              (slash ? O_RDONLY | O_DIRECTORY : flags));
        }
        int saved = errno;
        if (dir >= 0) close(dir);
        errno = saved;
        if (next < 0 || !slash) return next;
        dir = next;
        path = slash + 1;
    }
}

static bool add_file(Stage *s, char *path, char *source, AcBuffer contents) {
    if (!path || !grow((void **)&s->files, &s->cap, sizeof *s->files, s->count + 1)) {
        free(path);
        free(source);
        ac_buffer_free(&contents);
        return stage_memory(s);
    }
    s->files[s->count++] = (StagedFile){path, source, contents};
    return true;
}

static bool stage_catalog(Stage *s, const char *dir, const char *name, const AcBuffer *in) {
    char *table = strdup(name);
    if (!table) return stage_memory(s);
    table[strlen(table) - strlen(".xcstrings")] = 0;
    AcOutputs outputs;
    bool good = ac_xcstrings_compile(in->data, in->size, table, &outputs, s->err);
    if (good && !add_name(&s->catalogs, join_path(dir, table))) good = stage_memory(s);
    for (size_t i = 0; good && i < outputs.count; i++) {
        AcBuffer contents = outputs.items[i].contents;
        outputs.items[i].contents = (AcBuffer){0};
        good = add_file(s, join_path(dir, outputs.items[i].path), NULL, contents);
    }
    s->stats.catalogs++;
    ac_outputs_free(&outputs);
    free(table);
    return good;
}

/* `lproj_parent` is the directory holding the enclosing .lproj, or NULL. */
static bool stage_file(Stage *s, const char *dir, const char *name, const char *source, const char *lproj_parent) {
    bool strings = ends_with(name, ".strings"), dict = ends_with(name, ".stringsdict");
    bool catalog = ends_with(name, ".xcstrings");
    if (catalog && lproj_parent)
        return set_error(s->err, AC_ERR_ARGUMENT, "a string catalog cannot be inside an .lproj directory");
    char *path = join_path(dir, name);
    if (!path) return stage_memory(s);
    if (!catalog && !strings && !dict && !ends_with(name, ".plist")) {
        /* Copied while the bundle is written; make sure now that it will open. */
        int probe = open_beneath(s->root, source, O_RDONLY | O_NONBLOCK, false);
        if (probe < 0) {
            io_error(s->err, "open", path);
            free(path);
            return false;
        }
        close(probe);
        char *copy = strdup(source);
        if (!copy) {
            free(path);
            return stage_memory(s);
        }
        s->stats.copied++;
        return add_file(s, path, copy, (AcBuffer){0});
    }
    AcBuffer in = {0}, out = {0};
    int fd = open_beneath(s->root, source, O_RDONLY | O_NONBLOCK, false);
    bool good = fd >= 0 ? read_all(fd, path, &in, s->err) : io_error(s->err, "open", path);
    if (fd >= 0) close(fd);
    if (good && catalog) {
        good = stage_catalog(s, dir, name, &in);
        free(path);
    } else {
        /* A project may hold an empty table; the build system accepts it. */
        bool empty = (strings || dict) && !in.size;
        good = good && compile_plist(empty ? (const void *)"\n" : in.data, empty ? 1 : in.size, AC_INPUT_AUTO,
                                     strings || dict ? A_STAGED_TABLE : A_STAGED_PLIST, &out, s->err);
        if (good && (strings || dict)) {
            char *key = join_path(lproj_parent, name);
            if (key) *strrchr(key, '.') = 0;
            if (!add_name(&s->tables, key)) good = stage_memory(s);
        }
        s->stats.strings += strings;
        s->stats.plists += !strings;
        if (good) {
            good = add_file(s, path, NULL, out);
        } else {
            free(path);
            ac_buffer_free(&out);
        }
    }
    ac_buffer_free(&in);
    return good;
}

static bool stage_directory(Stage *s, const char *path, const char *source, const char *lproj_parent,
                            const Ancestor *up);

/* Follow a link to its tree-relative target. */
static char *resolve_link(Stage *s, const char *source, struct stat *st) {
    char *full = join_path(s->root_path, source), *real = full ? realpath(full, NULL) : NULL, *target = NULL;
    size_t n = strlen(s->root_path);
    if (!full) {
        stage_memory(s);
    } else if (!real || lstat(real, st)) {
        io_error(s->err, "follow link", source);
    } else if (strncmp(real, s->root_path, n) || (n > 1 && real[n] != '/')) {
        set_error(s->err, AC_ERR_IO, "symbolic link '%s' leads outside the source directory", source);
    } else {
        target = strdup(real + n + (n > 1));
        if (!target) stage_memory(s);
    }
    free(full);
    free(real);
    return target;
}

static bool stage_entry(Stage *s, const char *dir, const char *name, const char *source, struct stat st,
                        const char *lproj_parent, const Ancestor *up) {
    char *target = NULL;
    bool wanted = lproj_parent || is_lproj(name) || ends_with(name, ".xcstrings"), good = true;
    if (++s->visited > 1000000) return set_error(s->err, AC_ERR_LIMIT, "too many files");
    if (S_ISLNK(st.st_mode)) {
        if (!wanted) return true;
        target = resolve_link(s, source, &st);
        if (!target) return false;
        source = target;
    }
    if (S_ISDIR(st.st_mode)) {
        char *path = join_path(dir, name);
        if (!lproj_parent && is_lproj(name)) lproj_parent = dir;
        good = path ? stage_directory(s, path, source, lproj_parent, up) : stage_memory(s);
        free(path);
    } else if (lproj_parent || ends_with(name, ".xcstrings")) {
        good = S_ISREG(st.st_mode) ? stage_file(s, dir, name, source, lproj_parent)
                                   : set_error(s->err, AC_ERR_IO, "'%s' is not a regular file", source);
    }
    free(target);
    return good;
}

static bool skipped_name(const char *name) {
    static const char *const names[] = {".", "..", ".DS_Store", ".git", ".svn", ".hg", "CVS"};
    for (size_t i = 0; i < COUNT(names); i++)
        if (!strcmp(name, names[i])) return true;
    return false;
}

static bool stage_directory(Stage *s, const char *path, const char *source, const char *lproj_parent,
                            const Ancestor *up) {
    Ancestor self = {.up = up, .depth = up ? up->depth + 1 : 0};
    struct stat st;
    Names names = {0};
    bool good = true;
    if (self.depth > 64) return set_error(s->err, AC_ERR_LIMIT, "'%s' is nested too deeply", path);
    int fd = open_beneath(s->root, source, O_RDONLY | O_DIRECTORY, false);
    if (fd < 0 || fstat(fd, &st)) {
        good = io_error(s->err, "open", source);
        if (fd >= 0) close(fd);
        return good;
    }
    self.device = st.st_dev;
    self.inode = st.st_ino;
    for (const Ancestor *a = up; good && a; a = a->up)
        if (a->device == self.device && a->inode == self.inode)
            good = set_error(s->err, AC_ERR_IO, "symbolic link '%s' leads back to a directory around it", path);
    /* The bundle may sit inside the source tree; its contents are not input. */
    if (!good || (s->has_bundle && st.st_dev == s->bundle_device && st.st_ino == s->bundle_inode)) {
        close(fd);
        return good;
    }
    DIR *dir = fdopendir(fd);
    if (!dir) {
        io_error(s->err, "read", source);
        close(fd);
        return false;
    }
    struct dirent *e;
    while (good && (errno = 0, e = readdir(dir)))
        if (!skipped_name(e->d_name) && !add_name(&names, strdup(e->d_name))) good = stage_memory(s);
    if (good && errno) good = io_error(s->err, "read", source);
    qsort(names.items, names.count, names.count ? sizeof *names.items : 1, compare_names);
    closedir(dir);
    for (size_t i = 0; good && i < names.count; i++) {
        char *child = join_path(source, names.items[i]), *full = child ? join_path(s->root_path, child) : NULL;
        char *where = join_path(path, names.items[i]);
        if (!full || !where) {
            good = stage_memory(s);
            free(where);
        } else {
            free(s->where);
            s->where = where;
            good = lstat(full, &st) ? io_error(s->err, "read", child)
                                    : stage_entry(s, path, names.items[i], child, st, lproj_parent, &self);
        }
        free(full);
        free(child);
    }
    free_names(&names);
    return good;
}

static int compare_files(const void *a, const void *b) {
    return strcmp(((const StagedFile *)a)->path, ((const StagedFile *)b)->path);
}

static bool check_conflicts(Stage *s) {
    if (s->tables.count) qsort(s->tables.items, s->tables.count, sizeof(char *), compare_names);
    for (size_t i = 0; s->tables.count && i < s->catalogs.count; i++)
        if (bsearch(&s->catalogs.items[i], s->tables.items, s->tables.count, sizeof(char *), compare_names))
            return set_error(s->err, AC_ERR_ARGUMENT,
                             "'%s.xcstrings' cannot coexist with .strings or .stringsdict tables of the same name",
                             s->catalogs.items[i]);
    if (s->count) qsort(s->files, s->count, sizeof *s->files, compare_files);
    for (size_t i = 1; i < s->count; i++)
        if (!strcmp(s->files[i].path, s->files[i - 1].path))
            return set_error(s->err, AC_ERR_ARGUMENT, "two inputs produce '%s'", s->files[i].path);
    return true;
}

static bool make_directories(const char *path, AcError *err) {
    char *copy = strdup(path);
    if (!copy) return set_error(err, AC_ERR_MEMORY, "out of memory");
    bool good = true;
    for (char *p = copy + 1; good && p[-1]; p++) {
        char ch = *p;
        if ((ch && ch != '/') || p[-1] == '/') continue;
        *p = 0;
        good = !mkdir(copy, 0755) || errno == EEXIST || errno == EISDIR;
        *p = ch;
        if (!good) io_error(err, "create directory", path);
        if (!ch) break;
    }
    free(copy);
    return good;
}

static bool write_files(Stage *s, const char *bundle_dir) {
    if (!make_directories(bundle_dir, s->err)) return false;
    int base = open(bundle_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (base < 0) return io_error(s->err, "open", bundle_dir);
    bool good = true;
    for (size_t i = 0; good && i < s->count; i++) {
        const StagedFile *f = &s->files[i];
        const char *slash = strrchr(f->path, '/');
        int from = f->source ? open_beneath(s->root, f->source, O_RDONLY | O_NONBLOCK, false) : -1;
        if (f->source && from < 0) {
            good = io_error(s->err, "open", f->source);
            break;
        }
        int dir = open_beneath(base, f->path, 0, true);
        good = dir >= 0 ? replace_at(dir, slash ? slash + 1 : f->path, f->path, f->contents.data,
                                     f->contents.size, from, s->err)
                        : io_error(s->err, "create", f->path);
        if (dir >= 0) close(dir);
        if (from >= 0) close(from);
        s->stats.outputs += good;
    }
    close(base);
    return good;
}

/* Stage, and on failure hand back the source file at fault in *where. */
static bool stage_tree(const char *source_dir, const char *bundle_dir, AcStageStats *stats, char **where,
                       AcError *err) {
    AcError local;
    struct stat st, bundle;
    *where = NULL;
    if (stats) *stats = (AcStageStats){0};
    if (!err) err = &local;
    memset(err, 0, sizeof *err);
    if (!source_dir || !*source_dir || !bundle_dir || !*bundle_dir)
        return set_error(err, AC_ERR_ARGUMENT, "missing directory");
    Stage s = {.err = err, .root = -1};
    s.root_path = realpath(source_dir, NULL);
    if (s.root_path) s.root = open(s.root_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (s.root < 0 || fstat(s.root, &st)) {
        io_error(err, "open", source_dir);
        if (s.root >= 0) close(s.root);
        free(s.root_path);
        return false;
    }
    s.has_bundle = !stat(bundle_dir, &bundle);
    if (s.has_bundle) {
        s.bundle_device = bundle.st_dev;
        s.bundle_inode = bundle.st_ino;
    }
    const char *name = strrchr(s.root_path, '/');
    bool good = true;
    if (s.has_bundle && st.st_dev == bundle.st_dev && st.st_ino == bundle.st_ino)
        good = set_error(err, AC_ERR_ARGUMENT, "source and bundle are the same directory");
    else if (is_lproj(name ? name + 1 : s.root_path))
        good = set_error(err, AC_ERR_ARGUMENT, "source is an .lproj directory; use the one that contains it");
    if (good) {
        good = stage_directory(&s, "", "", NULL, NULL);
        if (!good) {
            *where = s.where;
            s.where = NULL;
        }
        good = good && check_conflicts(&s) && write_files(&s, bundle_dir);
    }
    if (good && stats) *stats = s.stats;
    for (size_t i = 0; i < s.count; i++) {
        free(s.files[i].path);
        free(s.files[i].source);
        ac_buffer_free(&s.files[i].contents);
    }
    free(s.files);
    free_names(&s.tables);
    free_names(&s.catalogs);
    free(s.where);
    free(s.root_path);
    close(s.root);
    return good;
}

bool ac_stage_lproj(const char *source_dir, const char *bundle_dir, AcStageStats *stats, AcError *err) {
    char *where;
    bool good = stage_tree(source_dir, bundle_dir, stats, &where, err);
    if (!good && where && err) {
        char message[sizeof err->message];
        memcpy(message, err->message, sizeof message);
        snprintf(err->message, sizeof err->message, "%.*s: %.*s", 120, where, 130, message);
    }
    free(where);
    return good;
}

/* The platform's constant strings, as described above taggable(): 24,712 ASCII
 * strings of eight bytes or more on macOS 27.3 (26C62). To rebuild after an OS
 * update, load the system frameworks, walk each image's __cfstring section,
 * and keep the strings that CFStringCreateWithBytes answers with an
 * __NSCFConstantString. A fingerprint is the 64-bit FNV-1a hash of the text,
 * its halves combined by exclusive or; the digits are those of base 64. */
static const uint16_t constant_index[257] = {
    0, 98, 201, 303, 385, 482, 585, 669, 764, 857, 941, 1032, 1132, 1226, 1327, 1424, 1529, 1637, 1729, 1805,
    1894, 1978, 2070, 2167, 2255, 2365, 2462, 2553, 2643, 2730, 2815, 2896, 3004, 3101, 3182, 3262, 3359, 3449,
    3531, 3624, 3707, 3819, 3914, 4016, 4130, 4241, 4331, 4427, 4516, 4629, 4702, 4796, 4905, 5006, 5097, 5198,
    5306, 5403, 5502, 5593, 5678, 5790, 5892, 5978, 6063, 6159, 6258, 6360, 6469, 6572, 6668, 6767, 6862, 6967,
    7067, 7182, 7281, 7365, 7461, 7560, 7656, 7776, 7869, 7966, 8083, 8178, 8265, 8344, 8434, 8530, 8621, 8708,
    8790, 8892, 9001, 9094, 9199, 9311, 9401, 9485, 9578, 9671, 9771, 9871, 9970, 10053, 10145, 10236, 10326,
    10435, 10525, 10610, 10686, 10789, 10891, 10983, 11079, 11176, 11276, 11376, 11486, 11587, 11676, 11790,
    11895, 12002, 12107, 12194, 12303, 12389, 12491, 12596, 12671, 12766, 12865, 12947, 13067, 13156, 13247,
    13331, 13433, 13505, 13617, 13725, 13819, 13926, 14030, 14114, 14213, 14310, 14409, 14494, 14581, 14670,
    14777, 14872, 14961, 15049, 15151, 15241, 15330, 15426, 15530, 15636, 15738, 15838, 15917, 16031, 16105,
    16223, 16316, 16410, 16502, 16596, 16682, 16771, 16857, 16941, 17038, 17137, 17248, 17328, 17456, 17564,
    17688, 17783, 17873, 17971, 18059, 18150, 18235, 18322, 18416, 18523, 18627, 18720, 18832, 18938, 19039,
    19137, 19232, 19332, 19481, 19594, 19703, 19785, 19872, 19969, 20082, 20191, 20305, 20412, 20494, 20601,
    20694, 20794, 20899, 21010, 21104, 21207, 21301, 21382, 21468, 21558, 21663, 21751, 21843, 21944, 22043,
    22154, 22247, 22330, 22421, 22526, 22625, 22704, 22788, 22881, 22983, 23090, 23202, 23293, 23380, 23472,
    23555, 23638, 23728, 23839, 23933, 24035, 24137, 24244, 24347, 24436, 24521, 24615, 24712
};
static const char constant_prints[98849] =
    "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"
    "/iEXAPE3BRQ+B/2eC2HODHiZDLYQDeEVDz3mE0PJG5PIHXwhHkElHtF7ILTIJHeOJRhQJrx2KklTMMtRMaeXM1/2Oo8qPPNvPro4P2mzQBJySJia"
    "Sah/TUpOTaTcUQTNUZO/Ux9oXOL/YVeZY/JNZVoSZlvTaDSTa0pRb+TRcPFBeBVBeTeMfQl/grDjhYTyhZGxhcWKiBl4jo15kQ8ZkWNtkufRmdBf"
    "ml3EnOwbnnAknxBOoRCPpAsRpbnxqMuAqeqhqxs+rZ6usWDjs+w7tJqDuibBvAa3vVVHviYnwFAbxoF8yiS0yip+0s9u2Uj3271x3FfF3NVl4mPH"
    "4piF4vv/58uS6efA6wbc8OKl80wd90+c+AXr+E9T+KlD+yqj+9ky/7UEAaOxAlvxBAMJCgNUCvx2Dd60EsHoFuiFGW4wGdzdH0dfI3zhKHq/Kl4n"
    "LzlBMRfaMZp6OBCCPJpwPhrhP1NtRSOJRmRDRr0eR3zoSrzvTXsaTa/kTfwEThrWTpxpUo+YVE1xVjsTWS+1XUGIX/6bYO+9ZK0eaa9SalBgaszB"
    "avScbGQUcNMvdLqZdwbseGxUep3qexwgezQ9e3mTfw/GiS80iWaXiyl+jQ/QkAdXkFJ1kOPKkhK4kpUpkpualVfClo4Gl91DmCUYmRPhqGi0q6Xo"
    "rlX0r/HdtKLMtOPouGjLuJ42uccIu/zvvp2pwxu0xWneyEWoy1pFzry80Qzy0jtH0t/g2Y6J32Ls347b4qck6WBF7d1I7rcK8MA88i8k8kBw89bz"
    "9MrCBmxnDZquDrxHD+mPEQ0FGkrZHhsNIOPbIZXOI4m1METyMFIINGrnOJuPOVnQO5aTPNwJPjawQrKhQ1spREm6RPsMRYPlRf6vSGgrTr0xT2DR"
    "T+cuUTYgUgdqUlS0VfJjViVIWNZkW12BW//ZXMBzXPnmYIB/YipyZYFXaf27anxCbobpbuUmcriudHuddvO5fSzKfkvggUNTg264g7zOhFT6iNKh"
    "iddMisujkBdVk1ldk+Z/lGpklIWTmaiSm4ifnMibnTlhnaPrnaSNnaU4nakOnau5navSna50nbuPoCHnoT8QopdvpPhopXITplndqykfsLQxsgv5"
    "tb3puR+Qu3VNvo9TwMd8w757yIoGyXqLytmdy7L50CUl2YdE2mIb3DIe3zG84n9W5EZu5kIb6wi/7If88ygK9Fa+9+5q+KNk+10H/bas/iIH/mjv"
    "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";

#ifdef ASSET_COMPILE_MAIN

static int complain(const char *path, const AcError *err) {
    fputs(path, stderr);
    if (err->line) fprintf(stderr, ":%u:%u", (unsigned)err->line, (unsigned)err->column);
    fprintf(stderr, ": error: %s\n", err->message);
    return 1;
}

static int catalog_command(const char *input, const char *output) {
    AcError err;
    AcBuffer in;
    AcOutputs outputs;
    const char *slash = strrchr(input, '/'), *name = slash ? slash + 1 : input;
    if (!read_file(input, &in, &err)) return complain(input, &err);
    char *table = strdup(name);
    if (table && ends_with(table, ".xcstrings")) table[strlen(table) - strlen(".xcstrings")] = 0;
    bool good = ac_xcstrings_compile(in.data, in.size, table, &outputs, &err);
    free(table);
    ac_buffer_free(&in);
    if (!good) return complain(input, &err);
    Stage s = {.err = &err, .root = -1};
    for (size_t i = 0; good && i < outputs.count; i++) {
        AcBuffer contents = outputs.items[i].contents;
        outputs.items[i].contents = (AcBuffer){0};
        good = add_file(&s, strdup(outputs.items[i].path), NULL, contents);
    }
    ac_outputs_free(&outputs);
    good = good && write_files(&s, output);
    for (size_t i = 0; i < s.count; i++) {
        free(s.files[i].path);
        ac_buffer_free(&s.files[i].contents);
    }
    free(s.files);
    return good ? 0 : complain(output, &err);
}

static int stage_command(const char *source, const char *bundle) {
    AcError err;
    AcStageStats stats;
    char *where;
    if (stage_tree(source, bundle, &stats, &where, &err)) {
        printf("%u written: %u strings, %u plists, %u catalogs, %u copied\n", (unsigned)stats.outputs,
               (unsigned)stats.strings, (unsigned)stats.plists, (unsigned)stats.catalogs, (unsigned)stats.copied);
        return 0;
    }
    char *path = where ? join_path(source, where) : NULL;
    int status = complain(path ? path : source, &err);
    free(path);
    free(where);
    return status;
}

int main(int argc, char **argv) {
    static const char *const formats[] = {"auto", "xml", "json", "text", "binary"};
    AcError err;
    if (argc == 4 && !strcmp(argv[1], "strings"))
        return ac_strings_compile_file(argv[2], argv[3], &err) ? 0 : complain(argv[2], &err);
    if (argc == 4 && !strcmp(argv[1], "xcstrings")) return catalog_command(argv[2], argv[3]);
    if (argc == 4 && !strcmp(argv[1], "stage")) return stage_command(argv[2], argv[3]);
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "plist")) {
        size_t format = 0;
        while (argc == 5 && format < COUNT(formats) && strcmp(argv[4], formats[format])) format++;
        if (format < COUNT(formats))
            return ac_plist_compile_file(argv[2], argv[3], (AcInputFormat)format, &err) ? 0
                                                                                         : complain(argv[2], &err);
    }
    fprintf(stderr, "usage: %s plist INPUT OUTPUT [auto|xml|json|text|binary]\n"
                    "       %s strings INPUT OUTPUT\n"
                    "       %s xcstrings INPUT BUNDLE\n"
                    "       %s stage SOURCE BUNDLE\n", argv[0], argv[0], argv[0], argv[0]);
    return 2;
}

#endif
