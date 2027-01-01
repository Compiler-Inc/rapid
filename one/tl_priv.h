/*
 * tl_priv.h: what the files tl_*.c share. Nobody else includes this.
 */
#ifndef RAPIDC_ONE_TL_PRIV_H
#define RAPIDC_ONE_TL_PRIV_H

#include "tl.h"

/* ---- Remembered answers: OneModule.lowered ---- */

typedef struct TlKey { uint32_t what; const void *a, *b, *c, *d; } TlKey;
enum { TL_KEY_CLASS = 1, TL_KEY_CLASS_OUTSIDE, TL_KEY_VALUE, TL_KEY_FUNC, TL_KEY_PARTS,
       TL_KEY_INFO, TL_KEY_ENUM, TL_KEY_FIELD, TL_KEY_OFFSETS, TL_KEY_HEIGHT };
/* The place for the answer; *known tells whether it is there. The place is good until the next call. */
const void **tl_remember(OneCx *cx, TlKey key, bool *known);
/* A place for what tl_info.c keeps for rt_layout; NULL at the start. */
void **tl_layout_state(OneCx *cx);
/* An answer that mentions an opened type or a pack element belongs to one function and is not kept (ty.h). */
static inline bool tl_may_keep(const Ty *t) { return !(t->flags & (TY_HAS_OPENED | TY_HAS_PACK_ELEMENT)); }

/* ---- tl_class.c ---- */

/* As tl_class, but as code of another module sees the type. Signatures follow this one: with library evolution a public
 * type that is not frozen is passed behind an address even inside its own module, where its fields are known. */
TlClass tl_class_outside(OneCx *cx, const Ty *t, const GenSig *sig);
bool tl_needs_sig(const Ty *t);         /* whether an abstract type means nothing without the signature around it */
/* The protocols of an existential without the markers: is it just Swift.Error, which is a box of its own? */
bool tl_is_error_box(OneCx *cx, const Ty *t);

/* ---- tl_pattern.c ---- */

/* Everything is as for an unconstrained T: said so, or the pattern is a type parameter that may be anything. */
bool tl_is_opaque(OneCx *cx, TlPattern p);
/* Dynamic Self replaced by the class: signatures do not mention it. */
const Ty *tl_without_self(OneCx *cx, const Ty *t);
/* Every parameter $d_i becomes $(d + by)_i. */
const Ty *tl_shift_params(OneCx *cx, const Ty *t, uint32_t by);
const Ty *tl_subst_witness(OneCx *cx, const Ty *t, const Ty *self, const GenSig *in, uint32_t own_depth);
const Ty *tl_array_of(OneCx *cx, const Ty *element);
/* The thrown type of a function pattern; `orig` NULL and not opaque: exact. */
TlPattern tl_thrown(OneCx *cx, TlPattern func);
/* Of a value in memory: the type of a stored property, or the payload of an enum case. tl_of_decl gives a case as a function. */

/* Pairs the items of a list with those of its pattern. An expansion in the pattern takes as many items as there are too
 * many. */
typedef struct TlPair {
    const Ty *const *types;        /* one item, or those that an expansion stands for */
    uint32_t count;
    bool pack;                     /* the item of the pattern is an expansion; `pattern` is that of one element */
    TlPattern pattern;
} TlPair;
/* `items` with `count` types and as many patterns or `pattern_count` others. False: it cannot be told. */
bool tl_pair(OneCx *cx, const Ty *const *items, uint32_t count, const TlPattern *patterns, uint32_t pattern_count,
             TlPair **pairs, uint32_t *pair_count);
/* The same for the values that `t` consists of, itself if it is no tuple. `p` may be a tuple with packs that `t` has filled. */
bool tl_pair_elements(OneCx *cx, const Ty *t, TlPattern p, TlPair **pairs, uint32_t *pair_count);

/* ---- tl_sig.c ---- */

typedef enum TlPass { TL_BORROW = 0, TL_TAKE, TL_CHANGE } TlPass;

/* One formal parameter. */
typedef struct TlSlot {
    const Ty *type;                /* a variadic one is an Array already */
    TlPass pass;
    bool consuming;                /* taken because the declaration says so, not because all of its kind are */
    bool sending, isolated;
    bool lent;                     /* the result may borrow from it: it is not escapable, or @_lifetime says so */
    bool of_value;                 /* of a function value: not measured how such a parameter goes that has to have a place */
} TlSlot;

/* A function before its values are given conventions. */
typedef struct TlShape {
    ONE_VEC(TlSlot) params;        /* self is the last one */
    const Ty *result;              /* NULL: none */
    ONE_VEC(const Ty *) outs;      /* results that are memory whatever their type is */
    bool yields;
    TlSlot yield;
    const Ty *thrown;              /* NULL: throws nothing */
    IrRep rep;
    bool async, caller_iso, sending_result, borrow_result, mutate_result;
    const GenSig *sig;
    const Dcl *witness_proto;
} TlShape;

bool tl_shape(OneCx *cx, const Dcl *d, TlEntry entry, uint32_t index, TlShape *out);

/* The result borrows from this value, which then goes by its address, although it could be in registers: a small string holds
 * its bytes itself. The value has to stay in that place for as long as the result is used, see lw_end_call. */
typedef enum TlPlace { TL_PLACE_NONE = 0, TL_PLACE_NEEDED, TL_PLACE_UNKNOWN } TlPlace;
TlPlace tl_needs_place(OneCx *cx, const TlSlot *slot, TlClass k, const GenSig *sig);

/* A signature that is being put together. */
typedef struct TlBuild {
    OneCx *cx;
    IrSig out;
    ONE_VEC(IrSlotTy) params;
    ONE_VEC(IrSlotTy) results;
    IrSlotTy error, yield;
    bool ok;
} TlBuild;
void tl_add_param(TlBuild *b, TlSlot slot, TlPattern p);
const IrSig *tl_finish(TlBuild *b);
/* `sig`, or NULL if every parameter in it stands for a known type. */
const GenSig *tl_open_sig(OneCx *cx, const GenSig *sig);

/* ---- tl_sig_foreign.c ---- */

/* A formal function type with the conventions of a block or a C function. `cocoa_bool`: Bool is Objective-C's BOOL. */
const IrSig *tl_foreign_value(OneCx *cx, const Ty *func, const GenSig *sig, IrRep rep);
const IrSig *tl_foreign_func(OneCx *cx, TlFuncRef f);

#endif /* RAPIDC_ONE_TL_PRIV_H */
