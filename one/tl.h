/*
 * tl.h: type lowering. How a type is held, passed and called. Lowering (lw_*) and emission (em_*) both ask here, so
 * they cannot disagree.
 */
#ifndef RAPIDC_ONE_TL_H
#define RAPIDC_ONE_TL_H

#include "ir.h"

#ifdef __cplusplus
extern "C" {
#endif

struct TtBody;             /* tt.h */

/* ---- What kind of value a lowered type is (tl_class.c) ----
 * Needs no layout: it follows from the declarations alone. The IR builder, ir_verify, the initialization pass and all
 * of lw_* use only this, so they work before sizes are known, and in the first days of the work. */

typedef struct TlClass {
    bool known;            /* false: nothing below may be used; the user refuses */
    bool address_only;     /* the size is not known here, or its bits may not be moved: only behind addresses */
    bool trivial;          /* copying is copying bits, destroying is nothing */
    bool single_ref;       /* one strong Swift or Objective-C reference */
    bool copyable;
} TlClass;
/* `sig` is the signature that dependent types belong to, or NULL. */
TlClass tl_class(OneCx *cx, const Ty *lowered, const GenSig *sig);

/* ---- Layout (tl_info.c) ---- */

typedef struct TlInfo {
    TlClass is;            /* exactly tl_class; `is.known` false: nothing here may be used */
    bool fixed;            /* size and alignment are known now */
    bool takable;          /* may be moved by copying its bits */
    bool raw_layout;       /* @_rawLayout: no fields; the runtime's record has flags and a layout of its own */
    bool addressable;      /* something in it is @_addressableForDependencies: who borrows from it needs the place where it is */
    uint32_t size, stride, align;   /* if fixed */
    uint64_t extra_inhabitants;     /* if fixed */
} TlInfo;
const TlInfo *tl_info(OneCx *cx, const Ty *lowered, const GenSig *sig);
/* Values of this type may end before the program does: a Span, or an Optional of one. What it was made from has to live on. */
bool tl_may_not_escape(OneCx *cx, const Ty *t, const GenSig *sig);
/* After an answer that is not known: what is missing, for the refusal. */
const char *tl_info_gap(OneCx *cx, const Ty *lowered, const GenSig *sig);

/* `in` is always the signature that dependent types belong to: a class-bound T and an unconstrained T are the same Ty.
 * Offset of a stored property, tuple element or payload; false: only the runtime knows it. */
bool tl_field_offset(OneCx *cx, const Ty *aggregate, const Dcl *field, uint32_t index, const GenSig *in,
                     uint32_t *offset);

/* The type that a stored property of the struct or class `t` has in memory, lowered; unknown if it is not known. */
const Ty *tl_field_type(OneCx *cx, const Ty *t, const Dcl *field, const GenSig *in);

/* The parts a loadable value has: struct fields, tuple elements. count 0: it has no parts to take apart. */
bool tl_parts(OneCx *cx, const Ty *lowered, const GenSig *in, const Ty *const **types, uint32_t *count);

/* How the cases of an enum of fixed size are told apart. In a value of case c every TlBits b of c holds:
 * (the little-endian number of b.size bytes at b.offset) & b.mask == b.value.
 * To make a value of c, store the payload if there is one, then set these bits and leave the others in those bytes. */
typedef struct TlBits { uint32_t offset; uint8_t size; uint64_t mask, value; } TlBits;    /* size 1, 2, 4 or 8 */
typedef struct TlCase {
    const Dcl *decl;
    const Ty *payload;             /* lowered, at offset 0; the box for an indirect case. NULL: none */
    uint32_t tag;                  /* the number that the runtime gives it: cases with payload first. `open`: the place in the list */
    const TlBits *bits;            /* none for the only case, and for the payload case if the others are values that its
                                    * payload never has: then it is what no other case is */
    uint32_t bit_count;
} TlCase;
typedef struct TlEnum {
    const TlCase *cases;           /* in the order of dcl_cases */
    uint32_t case_count;
    uint32_t payload_size;         /* the largest; bytes behind it hold only a tag */
    bool open;                     /* of C or @objc: a value can be a number that no case has. Each case has its bits */
} TlEnum;
/* NULL: not of fixed size, or not known. */
const TlEnum *tl_enum(OneCx *cx, const Ty *lowered, const GenSig *in);

/* A formal type whose values have the same size and are copied, moved and destroyed the same way as those of `lowered`: the
 * runtime can be asked for its metadata to do such a thing to a tuple or Optional with a lowered function in it. Not the
 * type of the value: casts, existentials and generic arguments take their formal types from the instruction. */
const Ty *tl_layout_type(OneCx *cx, const Ty *lowered);

/* ---- Abstraction (tl_pattern.c) ----
 * A generic function sees a T only behind an address; a function value passed as a T must follow that. The pattern is
 * the most general declared type that a value was made for. NULL as pattern: the type itself, nothing abstract. */

typedef struct TlPattern {
    const Ty *orig;        /* as declared; may mention parameters of `sig` */
    const GenSig *sig;
    bool opaque;           /* everything is as for an unconstrained T, functions included */
} TlPattern;
static inline TlPattern tl_exact(void) { TlPattern p = {NULL, NULL, false}; return p; }
static inline TlPattern tl_opaque(void) { TlPattern p = {NULL, NULL, true}; return p; }
TlPattern tl_of_decl(OneCx *cx, const Dcl *decl);                         /* of its interface type */
TlPattern tl_of_stored(OneCx *cx, const Dcl *decl);                       /* of what a stored property or variable holds */
TlPattern tl_param(OneCx *cx, TlPattern func, uint32_t index);
TlPattern tl_result(OneCx *cx, TlPattern func);
TlPattern tl_elem(OneCx *cx, TlPattern tuple, uint32_t index);
TlPattern tl_wrapped(OneCx *cx, TlPattern optional);

/* The type as code holds it. Changed are, at the top and inside tuples and Optional, and nowhere else:
 *   a function type   becomes TY_LFUNC;
 *   a metatype        gets a representation: THIN if the type is a struct, enum or tuple and known here and the pattern
 *                     is not opaque; else THICK. OBJC only in signatures of C and Objective-C;
 *   Optional<P.Type>  its payload follows the same rule.
 * Measured: as an argument UInt8.Type has no bits and UInt8.Type? one tag byte; in generic storage, where the pattern is
 * opaque, both take 8 bytes (MemoryLayout). So one formal type has two lowered ones with layouts of their own, and nobody
 * may ask for the size of a formal metatype. P14 measures the other metatypes before anything relies on them. The
 * arguments of all other generic types stay as they are: an Array<() -> Void> is lowered already. */
const Ty *tl_lower(OneCx *cx, const Ty *type, TlPattern pattern);

/* ---- Signatures (tl_sig.c) ---- */

typedef enum TlEntry {     /* the different functions that one declaration has */
    TL_ENTRY_SELF = 0,     /* function, accessor, local function, closure */
    TL_ENTRY_ALLOC,        /* init that makes the object (fC) */
    TL_ENTRY_INIT,         /* init on given memory or a class instance (fc) */
    TL_ENTRY_DEALLOC, TL_ENTRY_DESTROY, TL_ENTRY_ISOLATED_DEALLOC,
    TL_ENTRY_CASE,         /* enum case as a function */
    TL_ENTRY_DEFAULT_ARG,  /* generator number `index` */
    TL_ENTRY_STORED_INIT,  /* initial value of a stored property */
    TL_ENTRY_GLOBAL_INIT,  /* runs once */
    TL_ENTRY_ADDRESSOR,
    TL_ENTRY_OBJC,         /* @objc thunk */
    TL_ENTRY_WITNESS,      /* thunk for the requirement `decl` in `conf`; its signature is the requirement's */
    TL_ENTRY_VTABLE_THUNK, /* `decl` overrides `base` and its abstraction differs; the signature is that of `base` */
    TL_ENTRY_CURRY,        /* method used as a value */
    TL_ENTRY_DISPATCH,     /* dispatch thunk of a resilient class or protocol */
    TL_ENTRY_ASYNC_MAIN,
} TlEntry;

typedef struct TlFuncRef {
    const Dcl *decl;
    TlEntry entry;
    uint32_t index;
    bool foreign;          /* called with C or Objective-C conventions */
    const DclConf *conf;   /* WITNESS, else NULL */
    const Dcl *base;       /* VTABLE_THUNK: the overridden method, else NULL */
    const struct TtConstant *constant;      /* a copy of a library function for one call (tt.h), else NULL */
} TlFuncRef;

/* The lowered signature under which that function is defined and called. NULL: not known, the caller refuses.
 * A tuple parameter becomes one parameter for each element, at any depth, and a tuple result one result for each. How
 * direct results share registers is a matter of one_abi.h: together they lie as the tuple does in memory. */
const IrSig *tl_sig_of(OneCx *cx, TlFuncRef f);
/* Which parameter of a C function is self, if a header names it into a type and it is called on a value. UINT32_MAX: it
 * has none. False: not known, and dcl_why says why. */
bool tl_c_self(OneCx *cx, const Dcl *d, uint32_t *at);
/* Of a closure body or a local function: captures come last. */
const IrSig *tl_sig_of_body(OneCx *cx, const struct TtBody *body);
/* After NULL from the one or the other: what is missing, for the refusal. */
const char *tl_sig_gap(OneCx *cx, TlFuncRef f);
const char *tl_sig_gap_of_body(OneCx *cx, const struct TtBody *body);
/* Where an Objective-C method that throws has its NSError **, or an async one its completion handler, among the formal
 * parameters; of C functions too. The header, the declaration it overrides or implements, or its stated selector says so.
 * In rec_objc_name.c, beside the selectors. False: not known. */
bool objc_added_place(OneCx *cx, const Dcl *f, uint32_t *place);
/* Of a function value of that type. */
const IrSig *tl_sig_of_value(OneCx *cx, const Ty *func_type, TlPattern pattern);
/* The signature without its last `captures` parameters, as a value: result of partial_apply. */
const IrSig *tl_sig_applied(OneCx *cx, const IrSig *sig, uint32_t captures);
/* Whether two signatures have the same registers and ownership, so that a conversion needs no thunk. */
bool tl_same_abi(OneCx *cx, const IrSig *a, const IrSig *b);
/* The slots of each parameter in front of self: `given` to the thunk of an override, `taken` by the override. They differ where a
 * tuple becomes an Optional. */
typedef struct TlSlotPair { uint32_t given, taken; } TlSlotPair;
bool tl_override_slots(OneCx *cx, TlFuncRef thunk, const TlSlotPair **pairs, uint32_t *count);
/* How a closure captures a variable, as a type and a convention. */
bool tl_capture(OneCx *cx, uint32_t tt_capture_kind, const Ty *type, IrSlotTy *out);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_TL_H */
