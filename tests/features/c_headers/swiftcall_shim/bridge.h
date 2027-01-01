#include <stdint.h>

__attribute__((swiftcall)) __attribute__((visibility("hidden")))
void shim_bump_n(void *ptr, uint32_t n);

__attribute__((swiftcall)) __attribute__((visibility("hidden")))
int32_t shim_add_pair(int32_t a, int32_t b);
