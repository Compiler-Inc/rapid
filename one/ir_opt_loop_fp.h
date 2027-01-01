/*
 * ir_opt_loop_fp.h: canonical counted floating-point and guarded Array loop optimizations.
 */
#ifndef RAPIDC_ONE_IR_OPT_LOOP_FP_H
#define RAPIDC_ONE_IR_OPT_LOOP_FP_H

#include "ir.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Runs two ownership- and IEEE-754-preserving loop optimizations on a verified
 * canonical function under -O / -Osize:
 *   1. Hoists loop-invariant native + uniqueness checks for inline-lowered
 *      concrete trivial Swift.Array accesses when all other calls in the loop
 *      are read-only Array getter/count slow paths on disjoint storage.
 *   2. Versions canonical counted FP dot-product loops
 *        sum = init; while j < n { sum += a[base_a + j] * b[base_b + j]; j &+= 1 }
 *      behind an exact preheader range guard, falling back to the unmodified
 *      loop for non-native, empty, negative-base, or out-of-bounds cases.
 */
bool ir_opt_loop_fp_pass(IrModule *m, IrFunc *f, Arena *arena);
bool ir_opt_fp_intrinsics(IrModule *m, IrFunc *f, Arena *arena, bool early);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_IR_OPT_LOOP_FP_H */
