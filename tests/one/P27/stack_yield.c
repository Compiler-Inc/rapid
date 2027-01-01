#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The yield-once entry takes its buffer in x0 and returns the continuation
 * in x0 and the yielded integer in x1. */
typedef struct {
    void (*finish)(void *buffer, uint32_t aborting);
    uint64_t sample;
} Yielded;

extern Yielded stack_yield(void *buffer, uint64_t a, uint64_t b, uint64_t *result);

static __attribute__((noinline)) void clobber(int byte) {
    unsigned char pad[16384];
    memset(pad, byte, sizeof(pad));
    __asm__ volatile("" : : "r"(pad) : "memory");
}

/* Two invocations share the same call site while both contexts are live.
 * Give each exactly 32 bytes aligned to 8, with a guard on each side. */
static int exercise(uint64_t seed, uint32_t first) {
    _Alignas(16) uint64_t storage[2][6];
    uint64_t a[] = {seed, ~seed};
    uint64_t b[] = {seed * 17 + 1, seed * 31 - 3};
    uint64_t result[] = {0, 0};
    Yielded pending[2];
    memset(storage, 0xcc, sizeof(storage));
    const uint64_t guard = UINT64_C(0xcccccccccccccccc);
    for (unsigned i = 0; i < 2; ++i) {
        pending[i] = stack_yield(storage[i] + 1, a[i], b[i], &result[i]);
        if (!pending[i].finish || pending[i].sample != ((a[i] ^ 7) + b[i]) || result[i]) return 1;
    }
    for (unsigned n = 0; n < 2; ++n) {
        unsigned i = n ^ first;
        clobber(n ? 0x5a : 0xa5);
        pending[i].finish(storage[i] + 1, i);
        if (result[i] != ((a[i] ^ (i ? 73 : 41)) + b[i])) return 2 + (int)i;
        if (storage[i][0] != guard || storage[i][5] != guard) return 4;
        if (!n && result[i ^ 1]) return 5;
    }
    return 0;
}

int main(void) {
    const uint64_t seeds[] = {0, 1, UINT64_MAX, UINT64_C(1) << 63, UINT64_C(0x123456789abcdef0)};
    for (unsigned k = 0; k < sizeof(seeds) / sizeof(seeds[0]); ++k) {
        for (unsigned first = 0; first < 2; ++first) {
            int error = exercise(seeds[k], first);
            if (error) {
                fprintf(stderr, "stack_yield seed %u order %u check %d failed\n", k, first, error);
                return error;
            }
        }
    }
    puts("P27 stack closures survived resume and abort");
    return 0;
}
