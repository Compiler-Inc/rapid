/*
 * ir_opt_mem.h: general CFG-wide Mem2Reg (pruned SSA construction with
 * dominance-frontier block parameters) and recursive SROA (trivial structs,
 * tuples, and address-to-value lowering for trivial enums).
 *
 * Runs on verified canonical IR at -O / -Osize. Every rewrite preserves exact
 * observable behavior, traps and their order, aliasing soundness, ownership,
 * stack LIFO order, and debug scopes (when debug_variables is enabled), and
 * leaves the function verifiable by ir_verify_func().
 */
#ifndef RAPIDC_ONE_IR_OPT_MEM_H
#define RAPIDC_ONE_IR_OPT_MEM_H

#include "ir.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Runs recursive SROA on non-escaping trivial aggregate alloc_stack slots
 * (structs, tuples, and address-based trivial enums).
 * Returns true if f was modified. */
bool ir_opt_sroa_pass(IrModule *m, IrFunc *f, Arena *arena);

/* Narrow trivial aggregate reads at their original program point. */
bool ir_opt_mem_project(IrModule *m, IrFunc *f, Arena *arena);
/* Pass trivial fields across joins and split projected aggregate borrows. */
bool ir_opt_mem_split_values(IrModule *m, IrFunc *f, Arena *a);

/* Runs CFG-wide pruned-SSA Mem2Reg on non-escaping trivial alloc_stack slots,
 * inserting block parameters at iterated dominance frontiers and removing
 * trivial phis.
 * Returns true if f was modified. */
bool ir_opt_mem2reg_pass(IrModule *m, IrFunc *f, Arena *arena);

/* Runs the combined fixpoint loop: recursive SROA + local aggregate folding +
 * CFG-wide Mem2Reg. Returns true if f was modified. */
bool ir_opt_mem_pass(IrModule *m, IrFunc *f, Arena *arena);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_IR_OPT_MEM_H */
