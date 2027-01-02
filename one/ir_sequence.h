#ifndef RAPIDC_ONE_IR_SEQUENCE_H
#define RAPIDC_ONE_IR_SEQUENCE_H

#include "ir.h"

struct IrLoop;

/* Inspect the original call boundaries before expansion into iterator loops. */
bool ir_sequence_reuse(IrModule *m, IrFunc *f, Arena *arena);
bool ir_sequence_scalar_step(const IrInst *i);
bool ir_sequence_reduce_region(OneCx *cx, const struct IrLoop *loop, IrInst *call, IrInst **start, IrInst **after);
bool ir_sequence_distances(IrModule *m, IrFunc *f, Arena *arena);
void ir_sequence_split(IrInst *first, IrBlock *tail);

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
bool ir_array_endpoints(IrModule *m, IrFunc *f);
bool ir_array_expand_appends(IrModule *m, IrFunc *f);
bool ir_array_collect(IrModule *m, IrFunc *f, Arena *arena);
bool ir_sequence_filter_counts(IrModule *m, IrFunc *f, Arena *arena);

/* Bind the storage operations using the same element substitutions. */
typedef struct { IrFunc *fn; const Substs *subs; } IrArrayMethod;
bool ir_array_method(IrModule *m, DclKnown op, const Ty *element, IrArrayMethod *out);
void ir_array_reserve(IrB *b, const IrArrayMethod *method, IrValue *dst, IrValue *count);

/* The owner must stay alive throughout all accesses via these pointers. */
typedef struct { const Dcl *path[3]; } IrNativeArray;
bool ir_array_layout(OneCx *cx, const Ty *ty, IrNativeArray *layout);
bool ir_native_array(OneCx *cx, const Ty *ty, IrNativeArray *layout);
IrValue *ir_checked_storage(IrB *b, IrValue *array, const IrNativeArray *layout, IrValue **slow);
IrValue *ir_native_storage(IrB *b, IrValue *array, const IrNativeArray *layout);
IrValue *ir_native_count(IrB *b, IrValue *storage);
IrValue *ir_native_capacity(IrB *b, IrValue *storage);
IrValue *ir_native_elements(IrB *b, IrValue *storage, const Ty *element);

/* True when the non-native storage edge is statically unreachable. */
bool ir_array_native_guard(OneCx *cx, const IrValue *cond);

/* Forward read-only views once ownership transfers have been simplified. */
bool ir_array_borrow_views(IrFunc *f, const bool *pinned);

#endif
