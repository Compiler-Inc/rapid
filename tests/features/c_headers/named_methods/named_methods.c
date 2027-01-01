#include "named_methods.h"
#include <stdlib.h>

CounterHandle counter_create(int32_t start) {
  int32_t *p = (int32_t *)malloc(sizeof(int32_t));
  *p = start;
  return (CounterHandle){p};
}

void counter_add(CounterHandle h, int32_t delta) {
  *(int32_t *)h.opaque += delta;
}

int32_t counter_value(CounterHandle h) {
  return *(int32_t *)h.opaque;
}

void counter_destroy(CounterHandle h) {
  free(h.opaque);
}
