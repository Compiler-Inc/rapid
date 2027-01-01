/*
 * ir_opt_scalar.h: global scalar SSA optimization suite for canonical IR.
 *
 * Implements six ownership-, trap-, and debug-scope-preserving passes:
 *   1. SCCP: Sparse Conditional Constant Propagation across CFG + block params.
 *   2. InstCombine: worklist peephole canonicalizer & algebraic combiner.
 *   3. Reassociate: wrapping integer associative/commutative tree flattening.
 *   4. GVN: dominator-tree scoped value numbering & safe pure-load CSE.
 *   5. CVP: dominator-tree correlated value / range constraint elimination.
 *   6. BDCE + ADCE: demanded-bits and aggressive dead-code elimination.
 *
 * Every pass preserves exact observable behavior including trap semantics
 * (div/rem by zero, signed MIN / -1, shift >= width, overflow cond_fail order),
 * IEEE-754 floating-point exactness, ownership, borrows, stack LIFO order,
 * and debug-variable scopes.
 */
#ifndef RAPIDC_ONE_IR_OPT_SCALAR_H
#define RAPIDC_ONE_IR_OPT_SCALAR_H

#include "ir.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum IrScalarOptPass {
    IR_SCALAR_SCCP        = 1u << 0,
    IR_SCALAR_INSTCOMBINE = 1u << 1,
    IR_SCALAR_REASSOCIATE = 1u << 2,
    IR_SCALAR_GVN         = 1u << 3,
    IR_SCALAR_CVP         = 1u << 4,
    IR_SCALAR_BDCE        = 1u << 5,
    IR_SCALAR_ADCE        = 1u << 6,
    IR_SCALAR_ALL         = 0x7Fu,
} IrScalarOptPass;

/* Runs only the selected scalar SSA passes on a verified canonical function. */
bool ir_opt_scalar_pass_with(IrModule *m, IrFunc *f, Arena *arena, uint32_t mask);

/* Runs the full global scalar SSA suite on a verified canonical function. */
bool ir_opt_scalar_pass(IrModule *m, IrFunc *f, Arena *arena);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_IR_OPT_SCALAR_H */
