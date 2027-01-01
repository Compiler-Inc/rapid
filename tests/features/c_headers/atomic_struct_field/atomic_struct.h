#ifndef ATOMIC_STRUCT_H
#define ATOMIC_STRUCT_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
  _Atomic(bool) value;
} AtomicFlag;

typedef struct {
  _Atomic(const void *_Nullable) value;
} AtomicRef;

typedef struct {
  int32_t tag;
  _Atomic(bool) ready;
} TaggedAtomic;

AtomicFlag *_Nonnull flag_create(bool v);
bool flag_get(AtomicFlag *_Nonnull f);
void flag_set(AtomicFlag *_Nonnull f, bool v);
void flag_destroy(AtomicFlag *_Nonnull f);

const void *_Nullable ref_get(const AtomicRef *_Nonnull r);
void ref_set(AtomicRef *_Nonnull r, const void *_Nullable p);

#endif
