/*
 * ir_opt_cfg.h: general memory optimization and CFG simplification passes for
 * canonical IR.
 *
 * Includes:
 *   1. Global RLE (redundant load elimination / store-to-load forwarding across
 *      dominators, diamonds, and loops, alias-safe).
 *   2. Post-dominator / backward-liveness DSE (dead store elimination on
 *      provably non-escaping alloc_stack slots, preserving observable writes,
 *      calls, throws, and aliasing).
 *   3. TempRValueElimination (eliminate copy_addr temporaries when src is dead).
 *   4. SimplifyCFG (eliminate empty trampolines, merge linear blocks, convert
 *      branch diamonds to select_enum / branchless select, hoist/sink common ops).
 *   5. General JumpThreading (thread correlated predicates through join blocks
 *      and branches when single-use and side-effect safe).
 */
#ifndef RAPIDC_ONE_IR_OPT_CFG_H
#define RAPIDC_ONE_IR_OPT_CFG_H

#include "ir.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Runs the full memory & CFG optimization suite to a bounded fixed point.
 * Returns true if f was modified. */
bool ir_opt_cfg_pass(IrModule *m, IrFunc *f, Arena *arena);

/* Drop disconnected paths, their operand uses and dead debug locations. */
bool ir_opt_cfg_remove_unreachable(IrFunc *f, Arena *arena);

/* Individual pass entry points. */
bool ir_opt_cfg_rle(IrModule *m, IrFunc *f, Arena *arena);
bool ir_opt_cfg_dse(IrModule *m, IrFunc *f, Arena *arena);
bool ir_opt_cfg_temp_rvalue_elim(IrModule *m, IrFunc *f, Arena *arena);
bool ir_opt_cfg_simplify(IrModule *m, IrFunc *f, Arena *arena);
bool ir_opt_cfg_jump_thread(IrModule *m, IrFunc *f, Arena *arena);
bool ir_opt_cfg_fold_switches(IrModule *m, IrFunc *f, Arena *arena);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_IR_OPT_CFG_H */
