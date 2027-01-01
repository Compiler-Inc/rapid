#include "atomic_struct.h"
#include <stdlib.h>

AtomicFlag *flag_create(bool v) {
  AtomicFlag *f = (AtomicFlag *)malloc(sizeof(AtomicFlag));
  f->value = v;
  return f;
}

bool flag_get(AtomicFlag *f) { return f->value; }
void flag_set(AtomicFlag *f, bool v) { f->value = v; }
void flag_destroy(AtomicFlag *f) { free(f); }

const void *ref_get(const AtomicRef *r) { return r->value; }
void ref_set(AtomicRef *r, const void *p) { r->value = p; }
