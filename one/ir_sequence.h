#ifndef RAPIDC_ONE_IR_SEQUENCE_H
#define RAPIDC_ONE_IR_SEQUENCE_H

#include "ir.h"

/* Inspect the original call boundaries before expansion into iterator loops. */
bool ir_sequence_reuse(IrModule *m, IrFunc *f, Arena *arena);
bool ir_sequence_distances(IrModule *m, IrFunc *f, Arena *arena);

/* Expose compositions before inlining the individual constructors. */
bool ir_sequence_adapter(IrModule *m, const IrFunc *f);
bool ir_sequence_expand(IrModule *m, IrFunc *f);
bool ir_sequence_scalarize_callback(IrModule *m, IrFunc *f, Arena *arena);

/* Preserve projections for witness thunks emitted after their accessors. */
void ir_sequence_record_access(IrModule *m, IrFunc *f);
bool ir_sequence_forward_copy(IrModule *m, IrFunc *f);

/* Specialize annotated count operations before inlining their accessors. */
bool ir_array_count_semantics(OneCx *cx, const Dcl *property);
bool ir_array_specialize_count(IrModule *m, IrFunc *f);

/* True when the non-native storage edge is statically unreachable. */
bool ir_array_native_guard(OneCx *cx, const IrValue *cond);

/* Forward read-only views once ownership transfers have been simplified. */
bool ir_array_borrow_views(IrFunc *f, const bool *pinned);

#endif
