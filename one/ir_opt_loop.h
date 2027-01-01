/*
 * ir_opt_loop.h: general ownership- and IEEE-754-preserving loop optimizer.
 *
 * Implements the canonical loop optimization pipeline on verified canonical IR:
 *   1. LoopRotate         - convert header-tested while loops into bottom-tested
 *                           do-while loops behind a preheader guard.
 *   2. LICM               - hoist loop-invariant pure expressions, alias-proven
 *                           trivial loads, and promote non-escaping trivial
 *                           alloc_stack accumulators into SSA block parameters.
 *   3. SimpleLoopUnswitch - hoist loop-invariant cond_br branches out of small
 *                           single-latch natural loops.
 *   4. IndVarSimplify     - canonical induction variable analysis (SCEV-lite),
 *                           general range-based bounds & overflow-check removal,
 *                           linear exit-value folding, and pointer strength
 *                           reduction (LSR).
 *   5. LoopDeletion       - remove provably terminating side-effect-free dead
 *                           loops.
 *   6. LoopUnroll         - full unroll for small constant-trip loops and 2x/4x
 *                           partial unroll for tight bottom-tested loops.
 *   7. LoopIdiomRecognize - recognize contiguous trivial copy loops and lower
 *                           disjoint copies to int_memcpy_*.
 *
 * Strict guarantees:
 *   - IEEE-754 bit-exact floating-point semantics (no FMA contraction, no
 *     reassociation, no NaN/-0.0-altering identities).
 *   - Exact trap order, ownership, borrow lifetimes, and stack LIFO order.
 *   - Zero hardcoded stdlib symbols or benchmark-specific patterns.
 */
#ifndef RAPIDC_ONE_IR_OPT_LOOP_H
#define RAPIDC_ONE_IR_OPT_LOOP_H

#include "ir.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum IrLoopPassFlag {
    IR_LOOP_ROTATE      = 1u << 0,
    IR_LOOP_LICM        = 1u << 1,
    IR_LOOP_UNSWITCH    = 1u << 2,
    IR_LOOP_INDVAR      = 1u << 3,
    IR_LOOP_DELETE      = 1u << 4,
    IR_LOOP_UNROLL      = 1u << 5,
    IR_LOOP_IDIOM       = 1u << 6,
    IR_LOOP_ALL         = (1u << 7) - 1u,
} IrLoopPassFlag;

/* Run the selected general loop passes on a verified canonical function. */
bool ir_opt_loop_pass_with(IrModule *m, IrFunc *f, Arena *arena, uint32_t flags);

/* Run the default general loop pipeline under -O / -Osize. */
bool ir_opt_loop_pass(IrModule *m, IrFunc *f, Arena *arena);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_IR_OPT_LOOP_H */
