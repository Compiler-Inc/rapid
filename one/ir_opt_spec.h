/*
 * ir_opt_spec.h: concrete collection operations and higher-order functions.
 */
#ifndef RAPIDC_ONE_IR_OPT_SPEC_H
#define RAPIDC_ONE_IR_OPT_SPEC_H

#include "ir.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Runs specialization and concrete Array HOF rewrites on canonical function f.
 * Returns true if f was modified. */
bool ir_opt_spec_func(IrModule *m, IrFunc *f, Arena *arena);
bool ir_opt_spec_literal_maps(IrModule *m, IrFunc *f, Arena *arena);
bool ir_opt_spec_fuses_array(const IrFunc *callee);
bool ir_opt_spec_uses_layout(OneCx *cx, const Dcl *type);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_IR_OPT_SPEC_H */
