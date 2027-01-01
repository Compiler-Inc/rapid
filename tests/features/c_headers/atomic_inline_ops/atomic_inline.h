#ifndef ATOMIC_INLINE_H
#define ATOMIC_INLINE_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct {
  int32_t a;
  int32_t b;
} SmallPair;

typedef struct {
  int64_t lo;
  int64_t hi;
} WidePair;

typedef struct {
  _Atomic(bool) flag;
  _Atomic(int32_t) count;
  _Atomic(uint64_t) wide;
  _Atomic(const void *_Nullable) ref;
  _Atomic(int32_t *_Nullable) cursor;
  _Atomic(float) fval;
  _Atomic(SmallPair) pair8;
  _Atomic(WidePair) pair16;
} AtomicState;

AtomicState *_Nonnull atomic_state_create(void);
void atomic_state_destroy(AtomicState *_Nonnull s);

static inline void atomic_state_init(AtomicState *_Nonnull s, int32_t c, uint64_t w, float f) {
  atomic_init(&s->flag, false);
  atomic_init(&s->count, c);
  atomic_init(&s->wide, w);
  atomic_init(&s->ref, (const void *)0);
  atomic_init(&s->cursor, (int32_t *)0);
  atomic_init(&s->fval, f);
  atomic_init(&s->pair8, ((SmallPair){1, 2}));
  atomic_init(&s->pair16, ((WidePair){10, 20}));
}

static inline bool atomic_flag_ops(AtomicState *_Nonnull s) {
  atomic_store_explicit(&s->flag, true, memory_order_release);
  bool a = atomic_load_explicit(&s->flag, memory_order_acquire);
  bool old = atomic_exchange(&s->flag, false);
  bool exp = true;
  bool fail = atomic_compare_exchange_strong(&s->flag, &exp, true);
  bool ok = atomic_compare_exchange_weak_explicit(&s->flag, &exp, true,
                                                  memory_order_acq_rel,
                                                  memory_order_relaxed);
  s->flag &= true;
  bool d = s->flag;
  s->flag = false;
  s->flag |= true;
  s->flag ^= true;
  return a && old && !fail && !exp && ok && d && !s->flag;
}

static inline int32_t atomic_count_ops(AtomicState *_Nonnull s) {
  int32_t p0 = atomic_fetch_add(&s->count, 5);
  int32_t p1 = atomic_fetch_sub_explicit(&s->count, 2, memory_order_acq_rel);
  int32_t p2 = atomic_fetch_or(&s->count, 0x10);
  int32_t p3 = atomic_fetch_and(&s->count, 0x1f);
  int32_t p4 = atomic_fetch_xor(&s->count, 0x05);
  int32_t old = atomic_exchange(&s->count, 40);
  int32_t exp = 99;
  bool f0 = atomic_compare_exchange_strong(&s->count, &exp, 77);
  bool ok = atomic_compare_exchange_strong(&s->count, &exp, 50);
  int32_t _Atomic *ptr = &s->count;
  int32_t d0 = *ptr;
  *ptr = 60;
  int32_t d1 = (*ptr)++;
  int32_t d2 = ++(*ptr);
  *ptr += 3;
  *ptr -= 1;
  atomic_thread_fence(memory_order_seq_cst);
  atomic_signal_fence(memory_order_acq_rel);
  return p0 + p1 + p2 + p3 + p4 + old + exp + (f0 ? 1 : 0) + (ok ? 2 : 0) + d0 + d1 + d2 + *ptr;
}

static inline uint64_t atomic_wide_ops(AtomicState *_Nonnull s) {
  uint64_t a = atomic_fetch_add(&s->wide, 100);
  uint64_t b = atomic_fetch_sub(&s->wide, 25);
  uint64_t c = atomic_exchange(&s->wide, 500);
  uint64_t exp = 400;
  bool fail = atomic_compare_exchange_strong(&s->wide, &exp, 999);
  bool ok = atomic_compare_exchange_strong(&s->wide, &exp, 777);
  return a + b + c + (fail ? 1 : 0) + (ok ? 2 : 0) + atomic_load(&s->wide);
}

static inline bool atomic_ptr_ops(AtomicState *_Nonnull s, int32_t *_Nonnull buf) {
  atomic_store(&s->ref, buf);
  const void *old_ref = atomic_exchange(&s->ref, buf + 1);
  const void *exp_ref = buf;
  bool fail_ref = atomic_compare_exchange_strong(&s->ref, &exp_ref, buf + 2);
  bool ok_ref = atomic_compare_exchange_strong(&s->ref, &exp_ref, buf + 2);

  atomic_store(&s->cursor, buf);
  int32_t *c0 = atomic_fetch_add(&s->cursor, 2);
  int32_t *c1 = atomic_fetch_sub(&s->cursor, 1);
  int32_t *c2 = atomic_load(&s->cursor);
  return old_ref == buf && !fail_ref && exp_ref == buf + 1 && ok_ref &&
         atomic_load(&s->ref) == buf + 2 && c0 == buf && c1 == buf + 2 && c2 == buf + 1;
}

static inline float atomic_float_ops(AtomicState *_Nonnull s) {
  atomic_store(&s->fval, 2.5f);
  float old = atomic_exchange(&s->fval, 3.5f);
  float exp = 1.0f;
  bool fail = atomic_compare_exchange_strong(&s->fval, &exp, 9.0f);
  bool ok = atomic_compare_exchange_strong(&s->fval, &exp, 4.0f);
  return old + exp + (fail ? 100.0f : 0.0f) + (ok ? atomic_load(&s->fval) : 0.0f);
}

static inline int64_t atomic_pair_ops(AtomicState *_Nonnull s) {
  SmallPair p8 = atomic_load(&s->pair8);
  SmallPair p8_old = atomic_exchange(&s->pair8, ((SmallPair){3, 4}));
  SmallPair p8_exp = {9, 9};
  bool p8_fail = atomic_compare_exchange_strong(&s->pair8, &p8_exp, ((SmallPair){5, 6}));
  bool p8_ok = atomic_compare_exchange_strong(&s->pair8, &p8_exp, ((SmallPair){5, 6}));
  SmallPair p8_fin = atomic_load(&s->pair8);

  WidePair p16 = atomic_load(&s->pair16);
  WidePair p16_old = atomic_exchange(&s->pair16, ((WidePair){30, 40}));
  WidePair p16_exp = {90, 90};
  bool p16_fail = atomic_compare_exchange_strong(&s->pair16, &p16_exp, ((WidePair){50, 60}));
  bool p16_ok = atomic_compare_exchange_strong(&s->pair16, &p16_exp, ((WidePair){50, 60}));
  WidePair p16_fin = atomic_load(&s->pair16);

  return (int64_t)(p8.a + p8.b + p8_old.a + p8_old.b + (p8_fail ? 1 : 0) + (p8_ok ? 2 : 0) + p8_fin.a + p8_fin.b) +
         p16.lo + p16.hi + p16_old.lo + p16_old.hi + (p16_fail ? 1 : 0) + (p16_ok ? 2 : 0) + p16_fin.lo + p16_fin.hi;
}

static inline bool atomic_lock_free_check(AtomicState *_Nonnull s) {
  return atomic_is_lock_free(&s->count) && atomic_is_lock_free(&s->wide) && atomic_is_lock_free(&s->pair16);
}

#endif
