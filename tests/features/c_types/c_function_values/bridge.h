#include <stdint.h>

typedef struct {
    int64_t a;
    int64_t b;
    int64_t c;
    int64_t d;
} CFVQuad;

static inline int32_t cfv_triple(int32_t x) {
    return x * 3 + 1;
}

static inline CFVQuad cfv_make_quad(int64_t x, int64_t y) {
    CFVQuad q = { x, y, x + y, x * y };
    return q;
}

static inline int64_t cfv_sum_quad(CFVQuad q) {
    return q.a + q.b + q.c + q.d;
}
