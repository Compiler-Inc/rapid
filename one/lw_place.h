/*
 * lw_place.h: what the files of places and accessors share: lw_place.c, lw_subscript.c, lw_assign.c, lw_accessor.c.
 * Everybody else sees only the LwPlace functions of lw.h.
 */
#ifndef RAPIDC_ONE_LW_PLACE_H
#define RAPIDC_ONE_LW_PLACE_H

#include "lw.h"

#define PLACE_ACC(which) (1u << (which))

/* From lw_value.c. Proposed for lw.h (REVIEW_BUILDERS.md, P17); these lines go when they are there. */
const Ty *lw_lowered(LwFn *f, const Ty *formal, TlPattern pattern);         /* tl_lower, under the signature of `f` */
bool lw_spread(LwFn *f, LwVal v, const Ty *lowered, const IrSlotTy *slots, uint32_t count, uint32_t *at, LwVal *out);
bool lw_gather(LwFn *f, const LwVal *parts, const Ty *lowered, const IrSlotTy *slots, uint32_t count, uint32_t *at,
               LwVal *out);

typedef enum PlaceKind {
    PLACE_MEMORY = 0,       /* `addr` */
    PLACE_FIELD,            /* stored property of the class instance in self or borrowed from base */
    PLACE_STRUCT_PART,      /* stored property `field` of `base` */
    PLACE_TUPLE_PART,       /* element `index` of `base` */
    PLACE_UNWRAPPED,        /* what the Optional `base` holds; traps if it holds nothing, at every use */
    PLACE_OPENED,           /* the value inside the existential `base`; `formal` is the opened type */
    PLACE_VALUE,            /* `self`, a value: it can only be read */
    PLACE_ACCESSOR,         /* getter, setter or coroutine of `ref`, whose self is `base` or `self` */
    PLACE_KEYPATH           /* what the key path `args` leads to in `base` (lw_keypath.c) */
} PlaceKind;

/* Finding a place evaluates its bases and indexes and touches no memory of it. Each use then makes its own accesses. */
struct LwPlace {
    PlaceKind kind;
    const Ty *formal;       /* TY_REF for weak and unowned storage */
    TlPattern pattern;      /* how the declaration abstracts function values in what it holds */
    SrcLoc loc;
    IrValue *addr;
    bool is_dynamic;        /* MEMORY: others can reach it too, so an access is checked at run time */
    bool is_bare;           /* no access is needed: it never changes, or somebody holds an access already */
    LwPlace *base;
    LwVal self;
    const Dcl *field;
    uint32_t index;
    const TtRef *ref;
    DclStorage storage;
    const LwVal *args;      /* subscripts: one per argument */
    const Ty *const *arg_types;
    uint32_t arg_count;
    bool is_pinned;         /* used more than once: indexes are copied instead of given away */
    bool may_init;          /* a property of self in an init, with an init accessor */
    LwPlace *memory;        /* of an observed local variable: what its setter does is done where it is used */
    bool by_entry;               /* only through the functions that others can call, whatever is written in the source */
    const TtLoad *load;     /* hop and effects of this one read */
};

static inline const Ty *place_value_type(const Ty *formal) {
    return formal->kind == TY_REF ? formal->as.ref.type : formal;
}

/* lw_place.c. `access` is what the place is for: `x?` tests x at once and holds it from then on. */
LwPlace *place_find(LwFn *f, const TtExpr *e, IrAccess access);
LwPlace *place_new(LwFn *f, PlaceKind kind, const Ty *formal);
LwPlace *place_of_value(LwFn *f, LwVal v, const Ty *formal);
bool place_in_memory(const LwPlace *p);
IrValue *place_address(LwFn *f, LwPlace *p, IrAccess access);            /* place_in_memory only; may hold a TY_REF */
bool place_read_value(LwFn *f, LwPlace *p, LwWant want, LwVal *out);     /* weak and unowned ones as strong */
bool place_strong(LwFn *f, LwVal storage, LwVal *out);                   /* the same for a value of TY_REF */
void place_store_ref(LwFn *f, LwVal strong, IrValue *into, uint32_t how);   /* IR_F_INIT or IR_F_ASSIGN; consumes */
/* The memory of a stored property, whatever accessors it has. `self` is a class instance, `base` holds a struct. */
/* @NSCopying: outside an init the new value is copied first, which nothing here does yet. True after a refusal. */
bool place_refuse_copying(LwFn *f, const DclStorage *st);
LwPlace *place_of_storage(LwFn *f, const Dcl *storage, const Ty *formal, LwPlace *base, LwVal self);

bool place_is_global(LwFn *f, const TtExpr *e);                          /* names the memory of one */

/* lw_subscript.c */
bool place_indexes(LwFn *f, const TtCall *call, LwPlace *into);
bool place_get(LwFn *f, LwPlace *p, LwWant want, LwVal *out);
bool place_set(LwFn *f, LwPlace *p, LwVal value);
IrValue *place_modify(LwFn *f, LwPlace *p);
IrValue *place_return_addr(LwFn *f, LwPlace *p, bool mutate);
bool place_set_observed(LwFn *f, LwPlace *p, LwVal value);               /* lw_accessor.c: `memory` and its observers */
bool place_call_observer(LwFn *f, LwPlace *p, DclAcc which, LwVal value);   /* value.v NULL: it takes none */
/* An argument or yielded value as its slot wants it; NULL after a refusal. */
IrValue *place_operand(LwFn *f, LwVal v, const IrSlotTy *slot);
bool place_observed_in_place(LwFn *f, const Dcl *storage, const DclStorage *st, bool *out);
bool place_adapt(LwFn *f, LwVal *v, const Ty *formal, TlPattern from, TlPattern to);
/* A result that outlives the temporaries and accesses made for it. */
typedef struct Outlive { LwScope scope; LwWant want, inner; IrValue *memory; const Ty *formal; } Outlive;
bool place_outlive_begin(LwFn *f, const Ty *formal, LwWant want, Outlive *o);
LwVal place_outlive_end(LwFn *f, const Outlive *o, LwVal v);
bool lw_makes_temporary(LwFn *f, const TtExpr *e);                       /* lw_assign.c */
bool lw_member_of_value(LwFn *f, const TtExpr *e, LwWant want, LwVal *out);

/* lw_call.c: what the body of a local function captures, into the slots from *at on. */
bool lw_pass_captures(LwFn *f, const TtBody *local, const IrSlotTy *slots, uint32_t count, uint32_t *at, LwVal *out);

/* lw_closure.c: the name of a closure or local function. */
const char *lw_body_symbol(OneCx *cx, const TtBody *body);

/* lw_accessor.c: what the setter of an observed local variable does; its parameters and captures are bound. */
bool lw_observed_setter(LwFn *f, const TtBody *body);

/* Proposed for lw.h (REVIEW_BUILDERS.md, P19): what lw_file calls for the `init` of a property. */
bool lw_init_accessor(IrModule *m, const TtBody *body);

/* Proposed for lw.h with `void lw_bind_hole_place(LwFn *f, uint32_t hole, LwPlace *place);` (REVIEW_BUILDERS.md, P19). An OPEN
 * whose value is a place opens it at each use of the placeholder: `q.v = f()` calls f before the access to `q` begins. */
LwPlace *lw_place_opened(LwFn *f, LwPlace *existential, const Ty *opened);
LwPlace *lw_hole_place(LwFn *f, uint32_t hole);         /* NULL: the placeholder stands for a value */

#endif /* RAPIDC_ONE_LW_PLACE_H */
