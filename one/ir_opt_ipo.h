/*
 * ir_opt_ipo.h: unified interprocedural optimization, specialization,
 * devirtualization, closure specialization, signature optimization, and
 * cost-model multi-block inlining for canonical IR.
 *
 * Strictly general and semantics-preserving: zero hardcoded symbol shortcuts.
 * Respects ONE_LEVEL_NONE (no-op), ONE_LEVEL_SIZE (tight budgets), debug
 * variable scopes, ownership/ARC invariants, stack LIFO balance, trap order,
 * and ir_verify_func() invariants.
 */
#ifndef RAPIDC_ONE_IR_OPT_IPO_H
#define RAPIDC_ONE_IR_OPT_IPO_H

#include "ir.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Runs unified IPO passes (class/super devirtualization, closure devirt and
 * specialization with constant capture propagation, general transitive generic
 * and existential specialization, cost-model multi-block/loop inlining,
 * function signature opts, and read-only static global folding) on canonical
 * function f. Returns true if f was modified. */
bool ir_opt_ipo_func(IrModule *m, IrFunc *f, Arena *arena);
bool ir_opt_ipo_discover(IrModule *m, IrFunc *f, Arena *arena);
bool ir_opt_ipo_intrinsic(IrModule *m, const IrInst *wm, const IrSig *sig);

/* Module-level read-only global & dead private clone helper (safe for tests
 * and whole-module callers; never shifts IrModule.funcs indices). */
bool ir_opt_ipo_module(IrModule *m);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_IR_OPT_IPO_H */
