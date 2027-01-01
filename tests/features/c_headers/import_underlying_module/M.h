#include <stdint.h>

struct IncPair {
    int32_t a;
    int32_t b;
};

static inline int32_t inc_add_pair(struct IncPair p) {
    return p.a + p.b;
}
