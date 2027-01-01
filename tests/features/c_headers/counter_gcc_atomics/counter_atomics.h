#pragma once
#include <stdbool.h>
#include <stdint.h>

#define JOIN_INNER(A, B) A ## B
#define JOIN(A, B) JOIN_INNER(A, B)
#define SWIFT_RENAME(name) __attribute__((swift_name(#name)))

#define DEF_ATOMIC(T) \
  SWIFT_RENAME(loadAtomic(_:)) \
  static inline T JOIN(load_atomic_, __COUNTER__)(T *const _Nonnull src) { \
    return __atomic_load_n(src, __ATOMIC_SEQ_CST); \
  } \
  SWIFT_RENAME(storeAtomic(_:_:)) \
  static inline void JOIN(store_atomic_, __COUNTER__)(T *_Nonnull dst, T val) { \
    __atomic_store_n(dst, val, __ATOMIC_SEQ_CST); \
  } \
  SWIFT_RENAME(casAtomic(_:_:_:)) \
  static inline bool JOIN(cas_atomic_, __COUNTER__)(T *_Nonnull dst, T *_Nonnull expected, T desired) { \
    return __atomic_compare_exchange_n(dst, expected, desired, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); \
  }

DEF_ATOMIC(int32_t)
DEF_ATOMIC(void const *_Nullable)
