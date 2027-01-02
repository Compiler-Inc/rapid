#ifndef RAPIDC_ONE_IR_SEQUENCE_H
#define RAPIDC_ONE_IR_SEQUENCE_H

#include "ir.h"

struct IrLoop;

/* Inspect the original call boundaries before expansion into iterator loops. */
bool ir_sequence_reuse(IrModule *m, IrFunc *f, Arena *arena);
bool ir_sequence_scalar_step(const IrInst *i);
bool ir_sequence_reduce_region(OneCx *cx, const struct IrLoop *loop, IrInst *call, IrInst **start, IrInst **after);
typedef struct {
    IrInst *load, *end;
    IrFunc *combine;
    uint64_t initial;
} IrMapReduction;
bool ir_sequence_map_reduction(OneCx *cx, IrInst *map, const Ty *element, IrMapReduction *p);
bool ir_sequence_distances(IrModule *m, IrFunc *f, Arena *arena);
bool ir_sequence_witness(IrModule *m, const IrInst *call, DclKnown proto, IrConv self);
typedef enum {
    IR_WINDOW_DROP_FIRST, IR_WINDOW_DROP_LAST, IR_WINDOW_PREFIX, IR_WINDOW_SUFFIX
} IrWindowKind;
/* Branch to ready with the checked boundary for a half-open integer range. */
IrValue *ir_sequence_limit(IrB *b, IrWindowKind kind, bool sized, IrValue *lo, IrValue *hi,
                           IrValue *n, IrBlock *ready);
bool ir_sequence_windows(IrModule *m, IrFunc *f, Arena *arena);
const IrInst *ir_sequence_writer(const IrInst *read, const IrValue *slot);
void ir_sequence_split(IrInst *first, IrBlock *tail);

/* Expose compositions before inlining the individual constructors. */
bool ir_sequence_adapter(IrModule *m, const IrFunc *f);
bool ir_sequence_expand(IrModule *m, IrFunc *f);
bool ir_sequence_scalarize_callback(IrModule *m, IrFunc *f, Arena *arena);
bool ir_uncurry_predicates(IrModule *m, IrFunc *f);
bool ir_bind_callbacks(IrModule *m, IrFunc *f, Arena *arena);
IrFunc *ir_plain_callback(IrModule *m, const IrInst *cap);
IrFunc *ir_lazy_callback(IrModule *m, const IrInst *use, const IrValue *slot,
                         DclKnown operation, const Ty *callback);
bool ir_borrow_callbacks(IrFunc *f, Arena *arena, const bool *pinned);
bool ir_borrow_boxed_payloads(IrFunc *f, const bool *pinned);
bool ir_clone_callback_body(IrFunc *to, IrFunc *from, const bool *bound, IrFunc *fn, Arena *arena);
bool ir_specialize_callback_fields(IrModule *m, IrFunc *f, Arena *arena);
bool ir_local_callback_state(IrFunc *f, Arena *arena);

/* Preserve projections for witness thunks emitted after their accessors. */
void ir_sequence_record_access(IrModule *m, IrFunc *f);
bool ir_sequence_forward_copy(IrModule *m, IrFunc *f);

/* Specialize annotated count operations before inlining their accessors. */
bool ir_array_count_semantics(OneCx *cx, const Dcl *property);
bool ir_array_specialize_count(IrModule *m, IrFunc *f);
bool ir_array_endpoints(IrModule *m, IrFunc *f);
bool ir_array_append_run(IrModule *m, IrInst *call);
const IrInst *ir_array_copy_access(const IrInst *access, unsigned uses);
bool ir_array_count_read(OneCx *cx, const IrInst *access);
bool ir_array_private_update(OneCx *cx, const IrInst *read, const IrInst *write,
                             const IrValue *callback, const Ty *element);
bool ir_array_private_growth(IrFunc *f, IrInst *call, IrValue *dst, bool allow_take);
bool ir_array_expand_appends(IrModule *m, IrFunc *f);
bool ir_array_collect(IrModule *m, IrFunc *f, Arena *arena);
bool ir_sequence_filters(IrModule *m, IrFunc *f, Arena *arena);

/* Bind the storage operations using the same element substitutions. */
typedef struct { IrFunc *fn; const Substs *subs; } IrArrayMethod;
bool ir_array_method(IrModule *m, DclKnown op, const Ty *element, IrArrayMethod *out);
IrValue *ir_array_run_extent(IrB *b, IrValue *lo, IrValue *hi, IrValue *count, IrValue **total);
bool ir_array_reserve_run(IrModule *m, IrInst *call, IrValue *dst, IrValue *src,
                          const DclList *fields, const IrArrayMethod *reserve);
void ir_array_reserve(IrB *b, const IrArrayMethod *method, IrValue *dst, IrValue *count);

/* Initialize a nonempty run of trivial elements. An ascending run starts
 * at a raw integer and must have a representable last element. */
void ir_array_fill(IrB *b, IrValue *dst, IrValue *value, bool ascending, IrValue *count, IrBlock *done);

/* Keep the byte view alive and immutable until the last use of the span. */
bool ir_text_byte_view(OneCx *cx, const Ty *view, bool *sliced);
void ir_text_forward_owner(OneCx *cx, IrInst *use, IrValue *slot, bool sliced);
IrValue *ir_text_byte_bounds(IrB *b, IrValue *start, IrValue *end, IrValue *size,
                             IrValue **first, IrValue **length);
IrValue *ir_text_bytes(IrB *b, IrValue *view, bool sliced, IrBlock *slow, IrValue **count);

/* The owner must stay alive throughout all accesses via these pointers. */
typedef struct { const Dcl *path[3]; } IrNativeArray;
IrValue *ir_array_available(IrB *b, IrValue *dst, const IrNativeArray *layout,
                            IrValue *count, bool local, IrValue **previous);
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
