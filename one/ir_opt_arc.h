/*
 * ir_opt_arc.h: ownership-preserving OSSA / ARC and escape-promotion passes.
 *
 * Runs on verified canonical IR at -O / -Osize. Every rewrite preserves exact
 * reference-count balance, deinit order, exclusivity, traps, LIFO stack order,
 * and debug scopes (when debug_variables is enabled), and leaves the function
 * verifiable by ir_verify_func().
 */
#ifndef RAPIDC_ONE_IR_OPT_ARC_H
#define RAPIDC_ONE_IR_OPT_ARC_H

#include "ir.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Runs OSSA / ARC and escape-promotion optimizations on canonical function f:
 *   1. Small acyclic @owned / box / class-initializer inlining.
 *   2. Direct non-escaping partial_apply call devirtualization.
 *   3. Release hoisting (move destroy_value to last use without reordering).
 *   4. Copy-value + destroy-value elimination (move forwarding) & init-store fold.
 *   5. Branch-aware retain sinking (sink copy_value into consuming arms).
 *   6. CapturePromotion (immutable alloc_box forwarding & dead box removal).
 *   7. AllocBoxToStack (non-escaping alloc_box -> LIFO alloc_stack).
 *   8. DeadObjectElimination & StackPromotion (non-escaping alloc_ref removal /
 *      field scalarization to LIFO alloc_stack).
 *   9. Non-escaping alloc_stack load [copy] + store [assign] -> take/init &
 *      slot take-last / unique take-next.
 *  10. Escape- and dominator-based AccessEnforcement (dynamic check stripping).
 *  11. CopyToBorrow (copy_value + destroy_value -> begin_borrow + end_borrow).
 *  12. CoroElide (redundant consecutive hop_to_executor elimination).
 * Returns true if f was modified. */
bool ir_opt_arc_pass(IrModule *m, IrFunc *f, Arena *arena);
bool ir_opt_reuse_unique(IrModule *m, IrFunc *f, Arena *a);
bool ir_opt_arc_projections(IrFunc *f);
bool ir_opt_arc_is_readonly_stdlib(const IrFunc *callee);

/* Fold the final copy into a move after static accesses have closed. */
bool ir_opt_arc_transfer(IrFunc *f);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_IR_OPT_ARC_H */
