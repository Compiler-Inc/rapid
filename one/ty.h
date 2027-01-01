/*
 * ty.h: the one type model of the new path. Checker answers, typed tree, IR and emitter all use it.
 *
 * Types, signatures, substitutions and conformances are interned: equal means the same pointer. They are immutable
 * and live as long as the module: always in OneModule.arena, never in OneCx.arena. Aliases and other spellings are
 * gone, so there is one Ty per type. Generic parameters are (depth, index), never names. Optional, Array, String and
 * Int are ordinary nominal types.
 *
 * Reduced types. Under a signature with `T.Element == Int` the types T.Element and Int are the same type, but pointers
 * can only be compared if one of them is always chosen. So every type in a TtBody or IrFunc, and every answer of dcl.h,
 * is REDUCED under the signature it lives in: ty_reduce(t, sig) == t. Every function here that can make a dependent type
 * takes that signature as its parameter `in` and returns a reduced type. Both verifiers check it.
 *
 * Formal and lowered types. A formal type is what the language means; a lowered one says how code holds a value. Only
 * tl_lower makes lowered ones: it changes function types (LFUNC), metatypes (a representation) and BLOCK_STORAGE, at
 * the top and inside tuples and Optional. The arguments of other generic types stay formal, as do Substs and Conf.
 * TY_HAS_LOWERED marks lowered types; nobody may ask the runtime for metadata of such a type.
 *
 * TY_UNKNOWN means "not known here". It is an answer of queries only. A typed tree or IR that holds it is refused.
 */
#ifndef RAPIDC_ONE_TY_H
#define RAPIDC_ONE_TY_H

#include "one.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Ty Ty;
typedef struct Dcl Dcl;           /* dcl.h */
typedef struct GenSig GenSig;
typedef struct Substs Substs;
typedef struct Conf Conf;
struct IrSig;                     /* ir.h: lowered function signature */
struct DclConf;                   /* dcl.h: a conformance as declared */

typedef enum TyKind {
    TY_UNKNOWN = 0,
    TY_BUILTIN,         /* Builtin.Int64, Builtin.RawPointer, ... */
    TY_NOMINAL,         /* struct, enum, class, actor, C and Objective-C types: declaration + all generic arguments */
    TY_TUPLE,           /* () is the empty one; there is no tuple of one unlabeled element */
    TY_FUNC,            /* as the language sees it */
    TY_LFUNC,           /* a function value as code sees it: conventions fixed. IR only; may be nested in other types */
    TY_METATYPE,        /* T.Type of a concrete or generic T */
    TY_EXIST,           /* any P & Q, Any, AnyObject, any P<Int> */
    TY_EXIST_META,      /* any P.Type */
    TY_PARAM,           /* generic parameter */
    TY_ASSOC,           /* base.Name for a base that is a parameter, an opened or an opaque type */
    TY_OPAQUE,          /* the `some` result number `index` of a declaration, not looked through */
    TY_OPENED,          /* the type inside an opened existential; valid in the function that opened it */
    TY_PACK,            /* the elements given for one parameter pack */
    TY_PACK_EXPANSION,  /* repeat pattern, inside tuples, packs and parameter lists */
    TY_SELF,            /* dynamic Self of a class; `base` is the class type */
    TY_REF,             /* storage of weak, unowned and unowned(unsafe) references */
    TY_INTEGER,         /* an integer used as generic argument */
    TY_ERROR_BOX,       /* storage behind an `any Error` value, for projecting it */
    TY_PACK_ELEMENT,    /* the current element of one parameter pack: valid where an open_pack_element dominates */
    TY_BLOCK_STORAGE,   /* an Objective-C block on the stack: header, then a capture of type `inner`. IR only */
    TY_KIND_COUNT
} TyKind;

typedef enum TyOwn {
    TY_OWN_DEFAULT = 0, TY_OWN_BORROWING, TY_OWN_CONSUMING, TY_OWN_INOUT,
    TY_OWN_SHARED       /* `__shared`: passed like BORROWING, but a name says it, and so the types differ */
} TyOwn;

typedef enum TyRep { TY_REP_THICK = 0, TY_REP_THIN, TY_REP_C, TY_REP_BLOCK } TyRep;

/* How a metatype value is held. Part of the identity of METATYPE and EXIST_META. Formal types say NONE; a lowered type
 * never does, and ir_verify refuses one that does. THIN: a single possible value, so no bits at all: no register, no
 * storage. EXIST_META is never thin. */
typedef enum TyMetaRep { TY_META_NONE = 0, TY_META_THIN, TY_META_THICK, TY_META_OBJC } TyMetaRep;

typedef enum TyIso {
    TY_ISO_NONE = 0,       /* nonisolated */
    TY_ISO_CALLER,         /* nonisolated(nonsending): runs on the actor of the caller */
    TY_ISO_GLOBAL_ACTOR,
    TY_ISO_ERASED,         /* @isolated(any) */
    TY_ISO_PARAM,          /* a parameter is marked isolated; ty_func sets this, see there */
} TyIso;

typedef enum TyRefKind { TY_REF_WEAK = 0, TY_REF_UNOWNED, TY_REF_UNMANAGED } TyRefKind;

/* What occurs anywhere inside a type: tested before substituting, opening or asking for metadata. */
enum {
    TY_HAS_UNKNOWN = 1u << 0,
    TY_HAS_PARAM   = 1u << 1,
    TY_HAS_ASSOC   = 1u << 2,
    TY_HAS_OPENED  = 1u << 3,
    TY_HAS_OPAQUE  = 1u << 4,
    TY_HAS_PACK    = 1u << 5,   /* packs, expansions or pack parameters */
    TY_HAS_SELF    = 1u << 6,
    TY_HAS_LOWERED = 1u << 7,   /* LFUNC, a metatype with a representation, BLOCK_STORAGE */
    TY_HAS_EXIST   = 1u << 8,
    TY_HAS_PACK_ELEMENT = 1u << 9,
};

typedef struct TyElem {
    StrView label;          /* empty if none */
    const Ty *type;
} TyElem;

typedef struct TyParam {
    const Ty *type;         /* for a variadic parameter the element type */
    TyOwn own;
    bool variadic, autoclosure, isolated, sending;
    /* Whether a closure may escape is said once, by TyFunc.escaping of `type`. */
} TyParam;

typedef struct TyFunc {
    const TyParam *params;
    uint32_t param_count;
    const Ty *result;       /* never NULL */
    const Ty *thrown;       /* NULL: throws nothing, also for `throws(Never)`; `any Error` for plain throws. An IrSig
                             * is different: there an error of type Never stays, see ir.h */
    const Ty *global_actor; /* TY_ISO_GLOBAL_ACTOR */
    TyIso iso;
    TyRep rep;
    bool async, sendable, escaping, sending_result;
} TyFunc;

/* ---- Generic signatures ---- */

/* Names are not here, since signatures are interned: ask dcl_generic_name. */
typedef struct GenParam {
    bool is_pack, is_value;         /* `each T`, `let N: Int` */
    bool not_copyable, not_escapable;   /* `~Copyable`, `~Escapable`: what every other parameter is without saying so */
} GenParam;

typedef enum GenReqKind {
    GEN_CONFORMS = 0, GEN_SAME_TYPE, GEN_SUPERCLASS, GEN_ANY_OBJECT,
    GEN_SAME_SHAPE,         /* the packs `subject` and `type` have equal lengths: `repeat (each A, each B)` */
    GEN_INVERSE,            /* the associated type `subject` need not conform to `proto`: `Element: ~Copyable` */
} GenReqKind;

typedef struct GenReq {
    GenReqKind kind;
    const Ty *subject;      /* PARAM or ASSOC */
    const Dcl *proto;       /* CONFORMS, INVERSE */
    const Ty *type;         /* SAME_TYPE, SUPERCLASS, SAME_SHAPE */
} GenReq;

/* Of a declaration and all its contexts. Minimal, and in the order that the ABI prescribes. */
struct GenSig {
    const uint32_t *depth_counts;   /* parameters declared at each depth, outermost first */
    uint32_t depth_count;
    const GenParam *params;         /* all depths, one after the other */
    uint32_t param_count;
    const GenReq *reqs;
    uint32_t req_count;
    uint32_t conf_count;            /* number of GEN_CONFORMS among them */
    uint32_t id;
};

/* ---- Substitutions and conformances ---- */

/* Replacements for the parameters of `sig`, and for each CONFORMS requirement, in order, the conformance used. */
struct Substs {
    const GenSig *sig;
    const Ty *const *types;         /* sig->param_count */
    const Conf *const *confs;       /* sig->conf_count */
    uint32_t id;
};

typedef enum ConfKind {
    CONF_CONCRETE = 0,  /* stated by a type or extension: `stated`, with `subs` for its generic parameters */
    CONF_ABSTRACT,      /* known from a requirement on the parameter, associated, opened, opaque or pack element type */
    CONF_SELF,          /* an existential that conforms to its own protocol (Error, @objc protocols) */
    CONF_INHERITED,     /* `base` is the conformance of a superclass */
    CONF_PACK,          /* one conformance per element of a pack */
    CONF_BUILTIN,       /* given by the runtime, for tuples and the like */
    CONF_MARKER,        /* Sendable, Copyable, ...: no witness table */
} ConfKind;

struct Conf {
    ConfKind kind;
    const Ty *type;                 /* what conforms */
    const Dcl *proto;
    const struct DclConf *stated;   /* CONCRETE: the declared conformance, with its isolation; one record each */
    const Substs *subs;             /* CONCRETE: for stated->sig; NULL if that is not generic */
    const Conf *base;               /* INHERITED */
    const Conf *const *elems;       /* PACK */
    uint32_t elem_count;
    uint32_t flags;                 /* TY_HAS_* of `type` and `subs` */
    uint32_t id;
};

/* ---- Types ---- */

struct Ty {
    TyKind kind;
    uint32_t flags;                 /* TY_HAS_* */
    uint32_t id;                    /* dense, in order of creation: index for side tables */
    TyMetaRep meta;                 /* METATYPE, EXIST_META; NONE for all other kinds */
    union {
        StrView builtin;                                     /* "Int64", "RawPointer", "Vec4xFPIEEE32" */
        struct { const Dcl *decl; const Ty *const *args; uint32_t arg_count; } nominal; /* outermost context first */
        struct { const TyElem *elems; uint32_t count; } tuple;
        TyFunc func;
        const struct IrSig *lfunc;
        struct {
            const Ty *inner;        /* METATYPE, EXIST_META, PACK_EXPANSION, SELF, ERROR_BOX or BLOCK_STORAGE */
            const Ty *repeat_pack;  /* shape of an expansion when an alias discarded its pack parameter */
        };
        struct {
            const Dcl *const *protos; uint32_t proto_count;        /* in ABI order; marker protocols included */
            const Ty *superclass;
            const GenReq *reqs; uint32_t req_count;          /* any P<Int>: same-type, on PARAM(0,0).Name */
            bool any_object;                                 /* written, or implied by a class-bound protocol */
            uint8_t inverses;                                /* TY_NOT_*: then nothing else is written */
        } exist;
        struct { uint32_t depth, index; bool is_pack; } param;
        struct { const Ty *base; const Dcl *assoc; } assoc;        /* `assoc` declares it, in its protocol */
        struct { const Dcl *owner; uint32_t index; const Substs *subs; } opaque;
        /* `id` counts in one function, together with those of pack elements: the same Ty in two functions means two
         * types. So nothing that is kept for the module may hold one. A request of the file may (rq.h): what it makes is
         * generic over the opened type, which sym_rt_type turns into a parameter. */
        struct { uint32_t id; const Ty *exist; } opened;
        /* One open_pack_element opens all packs of one shape under one id: `pack` (a PARAM with is_pack) tells them
         * apart. An associated type of an element is an ASSOC with this type as base. */
        struct { uint32_t id; const Ty *pack; } pack_element;
        struct { const Ty *const *elems; uint32_t count; } pack;
        struct { TyRefKind kind; const Ty *type; } ref;      /* weak: `type` is the Optional */
        int64_t integer;
    } as;
};

typedef struct TyTable TyTable;
TyTable *ty_table_new(Arena *arena);

/* ---- Making types: each returns the interned type; inputs are copied ---- */

const Ty *ty_unknown(OneCx *cx);
const Ty *ty_builtin(OneCx *cx, const char *name);
const Ty *ty_nominal(OneCx *cx, const Dcl *decl, const Ty *const *args, uint32_t arg_count);
const Ty *ty_tuple(OneCx *cx, const TyElem *elems, uint32_t count);   /* one unlabeled element gives that element */
const Ty *ty_void(OneCx *cx);
/* Which element of the tuple `from` becomes each one of `to`, a tuple with as many: labels decide. NULL: they do not fit. */
const uint32_t *ty_tuple_order(OneCx *cx, const Ty *from, const Ty *to);
/* Brings the ways to say the same thing into one: `thrown` Never becomes NULL; with an isolated parameter `iso` becomes
 * TY_ISO_PARAM; `global_actor` is dropped unless `iso` asks for it. TY_ISO_PARAM without an isolated parameter, a global
 * actor that is missing, or an isolated parameter next to another isolation contradict: refused as BUG, TY_UNKNOWN. */
const Ty *ty_func(OneCx *cx, const TyFunc *f);
const Ty *ty_lfunc(OneCx *cx, const struct IrSig *sig);
const Ty *ty_metatype(OneCx *cx, const Ty *instance);                 /* formal; of an EXIST or EXIST_META gives EXIST_META */
const Ty *ty_metatype_as(OneCx *cx, const Ty *metatype, TyMetaRep rep);   /* the same with that representation */
/* `(any P).Type`, the type of `T.self` for T = any P: a METATYPE of an EXIST. Otherwise the same as ty_metatype. */
const Ty *ty_metatype_exact(OneCx *cx, const Ty *instance);
enum { TY_NOT_COPYABLE = 1u << 0, TY_NOT_ESCAPABLE = 1u << 1 };
const Ty *ty_exist_inverse(OneCx *cx, uint32_t inverses);    /* any ~Copyable, any ~Copyable & ~Escapable */
const Ty *ty_exist(OneCx *cx, const Dcl *const *protos, uint32_t proto_count, const Ty *superclass, bool any_object,
                   const GenReq *reqs, uint32_t req_count);
/* How symbols write the subject of a requirement of `any P<A>`: `Element` of Collection, which repeats it, where the type
 * itself has that of Sequence. NULL: it is not known which one is meant. */
const Ty *ty_exist_subject(OneCx *cx, const Ty *exist, const GenReq *req);
const Ty *ty_param(OneCx *cx, uint32_t depth, uint32_t index, bool is_pack);
const Ty *ty_assoc(OneCx *cx, const Ty *base, const Dcl *assoc, const GenSig *in);  /* resolved if it can be */
const Ty *ty_opaque(OneCx *cx, const Dcl *owner, uint32_t index, const Substs *subs);
const Ty *ty_opened(OneCx *cx, uint32_t id, const Ty *exist);
const Ty *ty_pack(OneCx *cx, const Ty *const *elems, uint32_t count);
const Ty *ty_pack_expansion(OneCx *cx, const Ty *pattern);
const Ty *ty_pack_expansion_over(OneCx *cx, const Ty *pattern, const Ty *pack);
const Ty *ty_dynamic_self(OneCx *cx, const Ty *cls);
const Ty *ty_ref(OneCx *cx, TyRefKind kind, const Ty *type);
const Ty *ty_integer(OneCx *cx, int64_t value);
const Ty *ty_number(OneCx *cx, StrView text);        /* a generic argument written as an integer literal; NULL: another text */
const Ty *ty_optional(OneCx *cx, const Ty *wrapped);
const Ty *ty_error_box(OneCx *cx, const Ty *type);
const Ty *ty_pack_element(OneCx *cx, uint32_t id, const Ty *pack);
const Ty *ty_block_storage(OneCx *cx, const Ty *lowered_capture);

/* ---- Looking at types ---- */

static inline bool ty_is(const Ty *t, TyKind k) { return t && t->kind == k; }
static inline bool ty_known(const Ty *t) { return t && !(t->flags & TY_HAS_UNKNOWN); }
static inline bool ty_is_dependent(const Ty *t) {
    return (t->flags & (TY_HAS_PARAM | TY_HAS_ASSOC | TY_HAS_OPENED | TY_HAS_PACK_ELEMENT | TY_HAS_SELF)) != 0;
}
/* Does any part of the type refer to a parameter at this depth or deeper? */
bool ty_has_param_from(const Ty *t, uint32_t outer_depths);
bool ty_is_void(const Ty *t);
bool ty_is_never(OneCx *cx, const Ty *t);
const Ty *ty_wrapped(OneCx *cx, const Ty *t);       /* T for Optional<T>, else NULL */
const Dcl *ty_decl(const Ty *t);                    /* declaration of a nominal type (or of dynamic Self), or NULL */
bool ty_is_class(OneCx *cx, const Ty *t, const GenSig *sig);  /* one strong reference, class-bound parameters too */
bool ty_is_object_existential(const Ty *t);         /* AnyObject, @objc protocols: a pointer to an object, no table beside it */
/* The superclass with its arguments, NULL for a root class. TY_UNKNOWN if it cannot be told. */
const Ty *ty_superclass(OneCx *cx, const Ty *t, const GenSig *sig);
/* The arguments of a nominal type for its own signature, with conformances; NULL if it is not generic. */
const Substs *ty_nominal_substs(OneCx *cx, const Ty *t, const GenSig *in);
/* The type of stored property, case payload or member `d` in a value of type `base`. */
const Ty *ty_of_member(OneCx *cx, const Ty *base, const Dcl *d, const GenSig *in);

/* ---- Signatures and substitutions ----
 * `in` is the signature in whose terms the result is (NULL outside generic code): results are reduced under it, and
 * conformances of dependent types are looked up in it. Opened types bring their own requirements along. */

/* Any order in; minimal and in ABI order out. NULL if the requirements contradict or are not understood. */
const GenSig *ty_sig(OneCx *cx, const uint32_t *depth_counts, uint32_t depth_count, const GenParam *params,
                     const GenReq *reqs, uint32_t req_count);
/* What a protocol demands, in terms of its Self ($0_0). NULL: not known. */
const GenSig *ty_req_sig(OneCx *cx, const Dcl *proto);
/* Finds the conformances. NULL if one is missing or not known. */
const Substs *ty_substs(OneCx *cx, const GenSig *sig, const Ty *const *types, const GenSig *in);
const Substs *ty_substs_with(OneCx *cx, const GenSig *sig, const Ty *const *types, const Conf *const *confs);
const Substs *ty_substs_identity(OneCx *cx, const GenSig *sig);
/* `count` types for as many parameters without requirements: the arguments of a Builtin function. */
const Substs *ty_substs_plain(OneCx *cx, const Ty *const *types, uint32_t count);
/* First inner, then outer. */
const Substs *ty_substs_compose(OneCx *cx, const Substs *inner, const Substs *outer, const GenSig *in);
struct DclWitness;
/* Substitutions of a concrete implementation at one application of its requirement.
 * A successful non-generic implementation has *out == NULL. */
bool ty_witness_substs(OneCx *cx, const Conf *self, const struct DclWitness *w,
                       const Substs *application, const Substs **out);
/* `subs` NULL: t. A PACK_ELEMENT follows its pack only if that becomes another parameter pack; else TY_UNKNOWN. */
const Ty *ty_subst(OneCx *cx, const Ty *t, const Substs *subs, const GenSig *in);
const Conf *ty_subst_conf(OneCx *cx, const Conf *c, const Substs *subs, const GenSig *in);
/* Replaces one opened type by another type (for closing over the result of an opened call). */
const Ty *ty_replace_opened(OneCx *cx, const Ty *t, uint32_t opened_id, const Ty *by);
/* Use the caller's requirements when rebuilding dependent types and opaque substitutions. */
const Ty *ty_replace_opened_in(OneCx *cx, const Ty *t, uint32_t opened_id, const Ty *by, const GenSig *in);
/* The same for dynamic Self: what a member that says `Self` has for a receiver of type `by`. */
const Ty *ty_replace_self(OneCx *cx, const Ty *t, const Ty *by, const GenSig *in);
/* What a value of type `t` is where nobody knows the opened type: `any P` for it, `any P.Type` for its metatype. Unknown
 * if an associated type of it is named. */
const Ty *ty_close_opened(OneCx *cx, const Ty *t, uint32_t opened_id);
/* The representative of `t` under the same-type requirements of `sig` and of the opened types in it (`any P<Int>`), at
 * any depth of the type. Idempotent. Cheap for types without ASSOC and for signatures without such requirements. What
 * stands in a lowered signature with generics of its own is reduced under those, not under `sig`. */
const Ty *ty_reduce(OneCx *cx, const Ty *t, const GenSig *sig);

/* ---- Conformances ---- */

typedef enum TyAnswer { TY_NO = 0, TY_YES, TY_CANNOT_TELL } TyAnswer;
/* `sig`: the signature that dependent types belong to, or NULL. *out is set for TY_YES only. */
TyAnswer ty_conforms(OneCx *cx, const Ty *t, const Dcl *proto, const GenSig *sig, const Conf **out);
/* The type that a conformance gives for an associated type of its protocol or of an inherited one. */
const Ty *ty_witness_type(OneCx *cx, const Conf *c, const Dcl *assoc, const GenSig *in);
/* The conformance of that type to a protocol that the requirement signature demands. */
const Conf *ty_witness_conf(OneCx *cx, const Conf *c, const Ty *subject, const Dcl *proto, const GenSig *in);
/* The conformance to an inherited protocol that is part of `c`. NULL also where a conditional one needs more than the
 * substitutions in `c` say; ty_conforms with the signature around it then answers. */
const Conf *ty_base_conf(OneCx *cx, const Conf *c, const Dcl *base_proto);

/* ---- Text ----
 * As in source, with full names: "Swift.Int", "M.Box<Swift.Int>", "Swift.Optional<$0_0>", "any M.P & M.Q",
 * "(M.A, x: M.B)", "(inout M.A) async throws -> ()", "$0_1" for PARAM(0,1), "$0_1.[M.P]Element" for ASSOC,
 * "@opened(3, any M.P)", "@element(3, each $0_0)", "@opaque(M.f(), 0)", "Builtin.Int64". Lowered: "@thin M.A.Type",
 * "@thick M.A.Type", "@objc_metatype M.C.Type", "@block_storage <type>"; function values as in ir.h. Others:
 * "@sil_weak T", "@sil_unowned T", "@sil_unmanaged T" for TY_REF, "@dynamic_self M.C" for TY_SELF, "AnyObject",
 * "any AnyObject.Type", "(any M.P).Type" for ty_metatype_exact. Several inverses: "$0_0: ~Swift.Copyable &
 * ~Swift.Escapable".
 *   A formal function type without a mark escapes, wherever it stands, also as a parameter; "@noescape" says that it does
 * not, and "@escaping" is read and never written. The other marks: "@Sendable", "@isolated(any)",
 * "nonisolated(nonsending)", a global actor as "@M.Actor", "@formal(c)", "@formal(block)", "@formal(thin)"; in front of a
 * parameter "@autoclosure", "sending", "isolated", "consuming", "borrowing".
 *
 * Signature      <$0_0, each $0_1, let $0_2, $1_0: ~Swift.Copyable where $0_0: Swift.Hashable, $0_0: M.Base,
 *                 $0_0.[Swift.Sequence]Element == Swift.Int, $1_0: AnyObject, $0_1 ~ $0_3>
 *                Whether `: X` means a protocol or a superclass follows from X. `~` between packs: the same shape.
 * Substitutions  <Swift.Int, Pack{Swift.Int, M.A}>, one type per parameter. The conformances are looked up when they
 *                are read. Only where that would give another one do they follow, in order: <T1, T2 | C1, C2>.
 * Conformance    M.A: M.P                                  looked up in the signature around it
 *                M.Box<$0_0>: M.P module M <$0_0>          CONCRETE, stated in module M, with its substitutions
 *                $0_0: M.P abstract      any M.P: M.P self      M.A: Swift.Sendable marker      (M.A, M.B): M.P builtin
 *                M.Sub: M.P inherited (M.Base: M.P)        Pack{M.A, M.B}: M.P pack (M.A: M.P, M.B: M.P) */
void ty_print(OneText *out, const Ty *t);
void ty_print_sig(OneText *out, const GenSig *sig);
void ty_print_substs(OneText *out, const Substs *subs);
void ty_print_conf(OneText *out, const Conf *c);
const char *ty_str(OneCx *cx, const Ty *t);         /* in cx->arena; for messages */
/* Reads what ty_print writes; `*text` moves past it. Names are looked up in the module, its imports and the test
 * prelude. NULL with *why set otherwise. */
const Ty *ty_parse(OneCx *cx, const char **text, const GenSig *in, const char **why);
const GenSig *ty_parse_sig(OneCx *cx, const char **text, const char **why);
/* `sig` is that of the declaration the substitutions are for. */
const Substs *ty_parse_substs(OneCx *cx, const char **text, const GenSig *sig, const GenSig *in, const char **why);
const Conf *ty_parse_conf(OneCx *cx, const char **text, const GenSig *in, const char **why);
/* A lowered function type starts with `@convention` or another `@` word: ty_parse then calls ir_parse_sig, and that
 * calls ty_parse for each parameter. */

/* lw_pack.c: the first pack parameter in `t` outside of expansions in it, NULL for none; how many expansions lie in each
 * other in it; and `pattern` in the round that opens elements under the number `id`: `each T` becomes the element, while an
 * expansion in it keeps its packs. */
const Ty *ty_first_pack(const Ty *t);
/* Whether the packs that `a` and `b` start with have as many elements each: `sig` says so. */
bool ty_even_packs(const GenSig *sig, const Ty *a, const Ty *b);
/* The first pack in `pattern` that need not have as many elements as the first one: `repeat pattern` is an error under `sig`. */
const Ty *ty_uneven_pack(const GenSig *sig, const Ty *pattern);
/* The types that `t` is made of, but not the pack of an element; one of them may be NULL. */
uint32_t ty_child_count(const Ty *t);
const Ty *ty_child(const Ty *t, uint32_t i);
uint32_t ty_expansion_depth(const Ty *t);
const Ty *ty_pack_round(OneCx *cx, const Ty *pattern, uint32_t id, const GenSig *sig);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_TY_H */
