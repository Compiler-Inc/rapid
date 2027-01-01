#include "atomic_inline.h"
#include <stdlib.h>

AtomicState *atomic_state_create(void) {
  return (AtomicState *)calloc(1, sizeof(AtomicState));
}

void atomic_state_destroy(AtomicState *s) {
  free(s);
}
