#include <stdint.h>
#include "parts/counter.h"
typedef struct { int32_t x; double y; } Reading;
int readings_made(void);
Reading make_reading(int32_t x, double y);
double sum(const Reading *_Nonnull all, int count);
