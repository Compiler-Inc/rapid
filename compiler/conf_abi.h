/*
 * conf_abi.h - where every argument and result of a Swift function is.
 *
 * Input is a signature in its own generic terms: a type parameter is opaque, whatever it stands for later. The
 * convention therefore follows from the declaration alone, and two functions can call each other without a thunk only
 * if their declarations give the same convention. This file knows nothing about protocols or thunks.
 *
 * The rules (arm64, swiftcc):
 *   - A parameter that is a tuple is taken apart into its elements, at any depth. A tuple that stands for a type
 *     parameter is not. What is left is a leaf, and each leaf has one ConfSlot.
 *   - A leaf without storage, for example an empty struct or the metatype of a struct, takes nothing.
 *   - A leaf whose type is address-only (type parameters, opaque existentials, weak references, resilient types and
 *     everything that contains one) and every inout travels as an address.
 *   - Any other leaf is split into units. Floating point fields have a unit each. The other bytes that share an
 *     aligned word travel together in the smallest aligned unit that covers them. More than four units: the value
 *     travels as an address.
 *   - Units take x0-x7 and d0-d7 in order. When those are used up they go to the stack, aligned to their own size.
 *     A value may be split between registers and stack.
 *   - Results: all leaves that are not address-only form one tuple that is split in the same way into x0-x3 and
 *     d0-d3, or, with more than four units, goes to one buffer whose address is in x8 (in x0 if several leaves
 *     are address-only). Address-only leaves are written to addresses that come before the other arguments. If
 *     there is exactly one address and nothing else is returned, it is in x8.
 *   - After the parameters come the generic arguments that the callee cannot find elsewhere, then the address for a
 *     typed error that is not returned in registers, then Self and its table for witnesses.
 *   - self is in x20 if it is a class reference, a metatype or an address; else it is the last ordinary parameter.
 *   - x21 is the error (an `any Error` box, or 1 for a typed error) or zero.
 *   - A coroutine takes the address of its 32-byte buffer first and returns the continuation before what it yields.
 */
#ifndef CONF_ABI_H
#define CONF_ABI_H

#include "rt_type.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Bytes [offset, offset + size) of a value, in one register or stack slot. Only [first, end) belong to the value. */
typedef struct {
    uint32_t offset, size;      /* 1, 2, 4, 8, 16 */
    uint32_t first, end;
    bool fp;
} ConfUnit;

typedef enum { CONF_IN_X = 0, CONF_IN_D, CONF_ON_STACK } ConfWhere;

typedef struct {
    ConfUnit unit;
    ConfWhere where;
    uint8_t reg;                /* a 16-byte integer also takes the next one */
    uint32_t stack;             /* from the first stack argument */
} ConfPlace;

typedef enum { CONF_PASS_NOTHING = 0, CONF_PASS_DIRECT, CONF_PASS_ADDRESS } ConfPassing;

/* One leaf. */
typedef struct {
    const RtType *type;         /* in terms of the signature */
    bool opaque;                /* lowered as the value of a type parameter: see ConfSignature.opaque */
    ConfPassing passing;
    bool formal_address;        /* ADDRESS because of the type or inout, and not only because of the size */
    bool is_inout;
    bool owned;                 /* a parameter that the callee consumes; true for results, false for yields */
    ConfPlace *places;          /* of the units, or one for the address */
    size_t nplaces;
    uint32_t offset;            /* results that are not formal addresses: position in the combined tuple. The units of
                                 * all direct results are in ConfAbi.returned, relative to that tuple */
} ConfSlot;

typedef enum {
    CONF_G_METADATA = 0,        /* metadata of `type` */
    CONF_G_TABLE,               /* witness table of type: proto */
    CONF_G_SELF_VALUE,          /* metadata of the generic struct or enum that self is; replaces its arguments */
    CONF_G_WITNESS_SELF,        /* the last two arguments of a witness */
    CONF_G_WITNESS_TABLE,
} ConfGenericKind;

typedef struct {
    ConfGenericKind kind;
    const RtType *type;         /* in terms of the signature */
    const RtDecl *proto;
    ConfPlace place;
} ConfGenericArg;

typedef enum {
    CONF_REP_PLAIN = 0,         /* functions and methods */
    CONF_REP_WITNESS,           /* entry of a witness table; Self is PARAM(0,0) */
    CONF_REP_CLOSURE,           /* the function pointer of a thick function: x20 is the context */
} ConfRep;

typedef enum {
    CONF_SELF_NONE = 0,
    CONF_SELF_BORROWED,
    CONF_SELF_OWNED,
    CONF_SELF_INOUT,
    CONF_SELF_METATYPE,         /* `self` is the instance type */
} ConfSelf;

typedef enum { CONF_ERR_NONE = 0, CONF_ERR_ANY, CONF_ERR_DIRECT, CONF_ERR_ADDRESS } ConfErrorPassing;

typedef struct {
    ConfRep rep;
    const RtGenericSig *sig;            /* NULL or empty if not generic */
    const RtRequirement *also;          /* more requirements that are known to hold, for example what a protocol
                                         * promises about its associated types. They tell what is a class or
                                         * equal to another type, and get no arguments */
    size_t nalso;
    const RtElem *params;               /* without self */
    size_t nparams;
    bool default_owned;                 /* parameters without a written ownership are consumed: inits, setters */
    const RtType *result;               /* NULL for () */
    const RtType *yields;               /* of a coroutine, else NULL */
    bool yields_inout;
    bool throws, async;
    const RtType *error;                /* typed throws */
    ConfSelf self_kind;
    const RtType *self;
    bool opaque;                        /* the value of a type parameter that stands for a function: every parameter
                                         * and the result are passed like type parameters, and tuples stay whole */
} ConfSignature;

typedef struct {
    ConfSlot *params;                   /* leaves in order; self is the last one */
    size_t nparams;
    const ConfSlot *self;               /* or NULL */
    ConfSlot *results;                  /* results or yields */
    size_t nresults;
    ConfPlace *returned;                /* units of the direct results */
    size_t nreturned;
    bool buffered;                      /* the direct results are written to the address in `buffer` (x8) */
    ConfPlace buffer;
    uint32_t direct_size, direct_align; /* of the combined tuple of direct results */
    ConfGenericArg *generics;
    size_t ngenerics;
    ConfErrorPassing error_passing;
    ConfSlot error;                     /* for DIRECT and ADDRESS */
    bool coroutine;                     /* x0 is the buffer, and the continuation on return */
    bool context;                       /* x20 is the context of a closure */
    bool async;                         /* x22 is the async context; an error returns in x20. The places are those of
                                         * the async convention, which has no x8 */
    uint32_t stack_bytes;               /* rounded up to 16 */
} ConfAbi;

/* False after a refusal. Everything lives in the arena. */
bool conf_abi(RtEmit *e, const ConfSignature *s, ConfAbi *out);

/* The signature of a declared function, accessor or initializer. `d` is a FUNC, VAR or SUBSCRIPT; `kind` says which
 * of its functions. Self is that of d->parent: of a protocol and its extensions PARAM(0,0). For a protocol the
 * representation is that of a witness table entry. */
bool conf_signature(RtEmit *e, const RtDecl *d, RtMethodKind kind, ConfSignature *out);
/* The signature of a function type when a value of that type is called. */
void conf_closure_signature(const RtType *t, const RtGenericSig *sig, bool opaque, ConfSignature *out);

/* How a type is represented in the signature's terms. */
typedef enum { CONF_REPR_EMPTY = 0, CONF_REPR_LOADABLE, CONF_REPR_ADDRESS_ONLY } ConfRepr;
bool conf_repr(RtEmit *e, const RtType *t, const ConfSignature *s, bool opaque, ConfRepr *out);
/* Units of a loadable type, or false after a refusal. */
bool conf_units(RtEmit *e, const RtType *t, const ConfSignature *s, bool opaque, ConfUnit **units, size_t *n);
/* A type parameter or associated type that is known to be a class. */
bool conf_is_class_bound(const RtType *t, const ConfSignature *s);
/* The metatype of the type has a single value and takes no storage. */
bool conf_thin_metatype(const RtType *instance);
/* The type is a class whose objects use Swift's reference counting. */
bool conf_native_class(const RtType *t);
/* The protocol has a witness table, and is class-bound. */
bool conf_has_table(const RtDecl *proto);
bool conf_proto_class_bound(const RtDecl *proto);

/* Replaces what a same-type requirement of `sig` or `also` makes equal to another type in the parameters, results and
 * error by that type. conf_abi does this for itself; do it first when the types are compared with the places. */
void conf_resolve(RtEmit *e, ConfSignature *s);

/* `t` with PARAM replaced by args[ordinal of the parameter in sig]; parameters without an argument stay. */
const RtType *conf_substitute(RtEmit *e, const RtType *t, const RtGenericSig *sig, const RtType *const *args,
                              size_t nargs);
bool conf_same_type(const RtType *a, const RtType *b);

#ifdef __cplusplus
}
#endif

#endif /* CONF_ABI_H */
