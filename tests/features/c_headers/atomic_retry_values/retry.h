#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

static inline float update_ratio(float input) {
    _Atomic(float) cell;
    atomic_init(&cell, input);
    float first = atomic_exchange(&cell, 6.25f);
    float expected = 8.0f;
    bool accepted = atomic_compare_exchange_strong(&cell, &expected, 11.0f);
    bool retried = atomic_compare_exchange_strong(&cell, &expected, 10.0f);
    return first + expected + (accepted ? -1.0f : 1.0f) + (retried ? atomic_load(&cell) : 0.0f);
}

typedef struct { uint64_t left, right; } SlotPair;

static inline uint64_t update_pairs(uint64_t initial) {
    _Atomic(SlotPair) state;
    atomic_init(&state, ((SlotPair){initial, 2}));
    SlotPair old = atomic_exchange(&state, ((SlotPair){4, 8}));
    SlotPair expected = {0, 0};
    bool first = atomic_compare_exchange_strong(&state, &expected, ((SlotPair){16, 32}));
    bool again = atomic_compare_exchange_strong(&state, &expected, ((SlotPair){64, 128}));
    SlotPair now = atomic_load(&state);
    return first || !again ? 0 : old.left + old.right + expected.left + expected.right + now.left + now.right;
}

static inline int flip_bits(int bits) {
    _Atomic(int) state;
    atomic_init(&state, bits);
    int prior = __c11_atomic_fetch_nand(&state, 3, memory_order_relaxed);
    return prior + atomic_load(&state);
}
