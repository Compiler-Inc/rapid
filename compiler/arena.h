#ifndef RAPIDC_ARENA_H
#define RAPIDC_ARENA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct StrView {
    const char *ptr;
    uint32_t len;
} StrView;

static inline StrView sv_make(const char *ptr, uint32_t len) {
    StrView s;
    s.ptr = ptr;
    s.len = len;
    return s;
}

static inline StrView sv_empty(void) {
    return sv_make("", 0);
}

static inline StrView sv_from_cstr(const char *s) {
    if (!s) return sv_empty();
    return sv_make(s, (uint32_t)strlen(s));
}

static inline bool sv_eq(StrView a, StrView b) {
    if (a.len != b.len) return false;
    if (a.len == 0) return true;
    return memcmp(a.ptr, b.ptr, a.len) == 0;
}

static inline bool sv_eq_cstr(StrView a, const char *b) {
    if (!b) return a.len == 0;
    size_t blen = strlen(b);
    if (a.len != blen) return false;
    if (blen == 0) return true;
    return memcmp(a.ptr, b, blen) == 0;
}

static inline bool sv_starts_with_cstr(StrView a, const char *prefix) {
    size_t plen = strlen(prefix);
    if (a.len < plen) return false;
    return memcmp(a.ptr, prefix, plen) == 0;
}

uint32_t sv_hash(StrView s);

typedef struct ArenaBlock {
    struct ArenaBlock *next;
    size_t cap;
    size_t used;
    unsigned char data[];
} ArenaBlock;

typedef struct Arena {
    ArenaBlock *head;
    ArenaBlock *cur;
    size_t default_block_size;
    size_t total_allocated;
    size_t total_used;
} Arena;

void arena_init(Arena *a, size_t initial_block_size);
void arena_reset(Arena *a);
void arena_free(Arena *a);
void *arena_alloc(Arena *a, size_t size, size_t align);
void *arena_alloc_zero(Arena *a, size_t size, size_t align);
char *arena_copy_bytes(Arena *a, const char *src, size_t len);
StrView arena_copy_sv(Arena *a, StrView s);
char *arena_copy_cstr(Arena *a, const char *s);

#define ARENA_ALLOC(a, T) ((T *)arena_alloc_zero((a), sizeof(T), _Alignof(T)))
#define ARENA_ALLOC_N(a, T, n) \
    ((T *)arena_alloc_zero((a), sizeof(T) * (size_t)(n), _Alignof(T)))

#endif /* RAPIDC_ARENA_H */
