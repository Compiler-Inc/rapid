#include "arena.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ARENA_MAX_BLOCK_SIZE (4u * 1024u * 1024u)
#define ARENA_MIN_BLOCK_SIZE (4u * 1024u)
#define ARENA_DEFAULT_LIMIT_BYTES ((size_t)2048u * 1024u * 1024u)

static _Atomic size_t g_arena_live_bytes = 0;
static _Atomic int g_arena_limit_init = 0;
static _Atomic size_t g_arena_limit_bytes = ARENA_DEFAULT_LIMIT_BYTES;

static size_t arena_limit_bytes(void) {
    if (atomic_load_explicit(&g_arena_limit_init, memory_order_acquire))
        return atomic_load_explicit(&g_arena_limit_bytes, memory_order_relaxed);
    size_t limit = ARENA_DEFAULT_LIMIT_BYTES;
    const char *env = getenv("RAPIDC_MAX_MEM_MB");
    if (env && env[0]) {
        char *end = NULL;
        unsigned long long mb = strtoull(env, &end, 10);
        if (end && *end == '\0') {
            if (mb == 0) limit = SIZE_MAX;
            else if (mb <= SIZE_MAX / (1024u * 1024u))
                limit = (size_t)mb * 1024u * 1024u;
        }
    }
    atomic_store_explicit(&g_arena_limit_bytes, limit, memory_order_relaxed);
    atomic_store_explicit(&g_arena_limit_init, 1, memory_order_release);
    return limit;
}

uint32_t sv_hash(StrView s) {
    const unsigned char *p = (const unsigned char *)s.ptr;
    size_t len = s.len;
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

static ArenaBlock *arena_new_block(size_t cap) {
    size_t limit = arena_limit_bytes();
    if (limit != SIZE_MAX) {
        size_t cur = atomic_load_explicit(&g_arena_live_bytes, memory_order_relaxed);
        for (;;) {
            if (cap > limit || cur > limit - cap) {
                fprintf(stderr,
                        "rapidc: error: memory limit exceeded (%zu MiB, set RAPIDC_MAX_MEM_MB to override)\n",
                        limit / (1024u * 1024u));
                fflush(stderr);
                exit(2);
            }
            if (atomic_compare_exchange_weak_explicit(
                    &g_arena_live_bytes, &cur, cur + cap,
                    memory_order_relaxed, memory_order_relaxed))
                break;
        }
    } else {
        atomic_fetch_add_explicit(&g_arena_live_bytes, cap, memory_order_relaxed);
    }
    ArenaBlock *b = (ArenaBlock *)malloc(sizeof(ArenaBlock) + cap);
    if (!b) {
        atomic_fetch_sub_explicit(&g_arena_live_bytes, cap, memory_order_relaxed);
        return NULL;
    }
    b->next = NULL;
    b->cap = cap;
    b->used = 0;
    return b;
}

void arena_init(Arena *a, size_t initial_block_size) {
    if (initial_block_size < ARENA_MIN_BLOCK_SIZE) {
        initial_block_size = 64u * 1024u;
    }
    a->head = NULL;
    a->cur = NULL;
    a->default_block_size = initial_block_size;
    a->total_allocated = 0;
    a->total_used = 0;
}

void arena_reset(Arena *a) {
    size_t keep_cap = a->default_block_size > (256u * 1024u) ? a->default_block_size : (256u * 1024u);
    if (keep_cap > 1024u * 1024u) keep_cap = 1024u * 1024u;
    size_t kept = 0;
    ArenaBlock *prev = NULL;
    ArenaBlock *b = a->head;
    while (b) {
        if (b->cap <= keep_cap && (kept == 0 || kept <= keep_cap - b->cap)) {
            b->used = 0;
            kept += b->cap;
            prev = b;
            b = b->next;
            continue;
        }
        break;
    }
    if (prev) prev->next = NULL;
    else a->head = NULL;
    while (b) {
        ArenaBlock *next = b->next;
        atomic_fetch_sub_explicit(&g_arena_live_bytes, b->cap, memory_order_relaxed);
        a->total_allocated -= b->cap;
        free(b);
        b = next;
    }
    a->cur = a->head;
    a->total_used = 0;
}

void arena_free(Arena *a) {
    ArenaBlock *b = a->head;
    while (b) {
        ArenaBlock *next = b->next;
        atomic_fetch_sub_explicit(&g_arena_live_bytes, b->cap, memory_order_relaxed);
        free(b);
        b = next;
    }
    a->head = NULL;
    a->cur = NULL;
    a->total_allocated = 0;
    a->total_used = 0;
}

/* Offset of the next free byte whose address is a multiple of `align`: the data of a block need not begin at one. */
static inline size_t aligned_offset(const ArenaBlock *b, size_t align) {
    uintptr_t at = (uintptr_t)b->data + b->used;
    return b->used + (size_t)(-at & (align - 1));
}

void *arena_alloc(Arena *a, size_t size, size_t align) {
    if (size == 0) size = 1;
    if (align == 0) align = 1;

    ArenaBlock *b = a->cur;
    while (b) {
        size_t off = aligned_offset(b, align);
        if (off <= b->cap && size <= b->cap - off) {
            void *p = b->data + off;
            a->total_used += (off - b->used) + size;
            b->used = off + size;
            a->cur = b;
            return p;
        }
        b = b->next;
    }

    if (size > SIZE_MAX - align - sizeof(ArenaBlock)) return NULL;
    size_t next_cap = a->default_block_size;
    if (a->cur) {
        size_t doubled = a->cur->cap * 2;
        if (doubled > next_cap) next_cap = doubled;
        if (next_cap > ARENA_MAX_BLOCK_SIZE) next_cap = ARENA_MAX_BLOCK_SIZE;
    }
    size_t needed = size + align;
    if (needed > next_cap) next_cap = needed;

    ArenaBlock *nb = arena_new_block(next_cap);
    if (!nb) return NULL;
    if (!a->head) {
        a->head = nb;
    } else {
        ArenaBlock *tail = a->cur ? a->cur : a->head;
        while (tail->next) tail = tail->next;
        tail->next = nb;
    }
    a->cur = nb;
    a->total_allocated += next_cap;

    size_t off = aligned_offset(nb, align);
    void *p = nb->data + off;
    nb->used = off + size;
    a->total_used += off + size;
    return p;
}

void *arena_alloc_zero(Arena *a, size_t size, size_t align) {
    void *p = arena_alloc(a, size, align);
    if (p) memset(p, 0, size);
    return p;
}

char *arena_copy_bytes(Arena *a, const char *src, size_t len) {
    char *dst = (char *)arena_alloc(a, len + 1, 1);
    if (!dst) return NULL;
    if (len > 0 && src) memcpy(dst, src, len);
    dst[len] = '\0';
    return dst;
}

StrView arena_copy_sv(Arena *a, StrView s) {
    char *p = arena_copy_bytes(a, s.ptr, s.len);
    if (!p) return sv_empty();
    return sv_make(p, s.len);
}

char *arena_copy_cstr(Arena *a, const char *s) {
    if (!s) return arena_copy_bytes(a, "", 0);
    return arena_copy_bytes(a, s, strlen(s));
}
