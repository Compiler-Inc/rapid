#include "bridge.h"

void shim_bump_n(void *ptr, uint32_t n) {
    int32_t *count = (int32_t *)ptr;
    *count += (int32_t)n;
}

int32_t shim_add_pair(int32_t a, int32_t b) {
    return a + b;
}
