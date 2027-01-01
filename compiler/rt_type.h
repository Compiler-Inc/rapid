/*
 * rt_type.h — runtime types from a description.
 *
 * The description (RtDecl, RtType) says what the source declares; it never says which "shape" a type has. From it the
 * rt_*.c files derive symbol names, layouts, value witnesses, metadata, descriptors and access code, for any type.
 *
 *   rt_source.c    descriptions from parsed source
 *   rt_std.c       descriptions of standard library types; operations on types
 *   rt_mangle.c    symbol names and type references
 *   rt_layout.c    size, alignment, extra inhabitants, spare bits, enum layout
 *   rt_witness.c   value witness tables and functions
 *   rt_nominal.c   descriptors, field records, metadata, patterns and accessors of structs and enums
 *   rt_class.c     class metadata, vtables, method descriptors, field offsets, generic classes
 *   rt_access.c    code that yields metadata and witness tables for any type; opaque type descriptors
 *   rt_keypath.c   key path patterns and the code that instantiates them
 *
 * Rules for every file:
 *   - Refuse instead of guessing: return false after rt_refuse(). A refusal makes the whole object fail.
 *   - No fixed tables that can overflow. Lists are pointer + count; memory comes from RtEmit.arena.
 *   - Names, counts and nesting depth are unlimited.
 *   - Emitting the same thing twice for one object is a no-op.
 *   - A description belongs to its creator and does not change after it was first used, except the caches marked so.
 */
#ifndef RT_TYPE_H
#define RT_TYPE_H

#include "arena.h"
#include "codegen_abi.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct RtType RtType;
typedef struct RtDecl RtDecl;

/* ---- Types ---- */

typedef enum {
    RT_TY_NOMINAL = 0,      /* struct, enum or class, with all generic arguments (outermost context first) */
    RT_TY_TUPLE,            /* () has no elements; a tuple of one unlabeled element is that element */
    RT_TY_FUNC,
    RT_TY_EXISTENTIAL,      /* any P & Q & C, Any, AnyObject, any P<Int> */
    RT_TY_METATYPE,         /* T.Type */
    RT_TY_EXIST_METATYPE,   /* any P.Type */
    RT_TY_PARAM,            /* generic parameter */
    RT_TY_ASSOC,            /* base.Name, a member of protocol `proto` */
    RT_TY_OPAQUE,           /* the opaque result `ordinal` of `decl`, with the arguments of its context */
    RT_TY_BUILTIN,          /* Builtin type by mangled name: "Bi64_", "Bo", "BB", "Bp" */
    RT_TY_PACK,             /* the types given for one parameter pack, only as a generic argument: `args` */
    RT_TY_PACK_EXPANSION,   /* repeat pattern: a tuple element, function parameter or member of a PACK */
    RT_TY_INTEGER,          /* the value given for `let n: Int`, only as a generic argument */
} RtTypeKind;

typedef enum { RT_FN_THICK = 0, RT_FN_BLOCK, RT_FN_THIN, RT_FN_C } RtFuncConvention;
typedef enum { RT_ISO_NONE = 0, RT_ISO_GLOBAL_ACTOR, RT_ISO_ANY, RT_ISO_NONISOLATED_NONSENDING } RtIsolation;
typedef enum { RT_OWN_DEFAULT = 0, RT_OWN_INOUT, RT_OWN_SHARED, RT_OWN_OWNED } RtOwnership;

typedef struct {
    const char *label;      /* tuple label, or NULL */
    const RtType *type;
    RtOwnership ownership;  /* the rest is for function parameters only */
    bool variadic;          /* `type` is the element type */
    bool autoclosure;
    bool isolated;
    bool sending;
} RtElem;

struct RtType {
    RtTypeKind kind;
    const RtDecl *decl;             /* NOMINAL, OPAQUE */
    const RtType *const *args;      /* NOMINAL, OPAQUE: generic arguments, one per parameter. PACK: its members */
    size_t nargs;
    const RtElem *elems;            /* TUPLE elements, FUNC parameters */
    size_t nelems;
    const RtType *result;           /* FUNC result. METATYPE, EXIST_METATYPE: the instance type. ASSOC: the base.
                                     * PACK_EXPANSION: the pattern */
    const RtType *error;            /* FUNC: typed throws, or NULL */
    const RtType *global_actor;     /* FUNC with RT_ISO_GLOBAL_ACTOR */
    RtFuncConvention convention;
    RtIsolation isolation;
    bool escaping, throws, async, sendable;
    bool sending_result;
    const RtDecl *const *protos;    /* EXISTENTIAL: the protocols, in any order */
    size_t nprotos;
    const RtType *superclass;       /* EXISTENTIAL: any C & P. OPAQUE and its ASSOC: the class promised */
    bool any_object;                /* EXISTENTIAL: explicit AnyObject. OPAQUE and its ASSOC: it is an object */
    const struct RtRequirement *constraints; /* EXISTENTIAL: same-type constraints of any P<Int>, on Self (param 0,0) */
    size_t nconstraints;
    const unsigned *places;         /* EXISTENTIAL: the place of each constraint in the text, any P<first, second> & Q<third>;
                                     * NULL: not known */
    const RtDecl *proto;            /* ASSOC */
    const char *name;               /* ASSOC, BUILTIN */
    unsigned depth, index;          /* PARAM */
    int64_t integer;                /* INTEGER */
    unsigned ordinal;               /* OPAQUE */
};

/* ---- Generic signatures ---- */

typedef enum {
    RT_REQ_CONFORMS = 0, RT_REQ_SAME_TYPE, RT_REQ_SUPERCLASS, RT_REQ_ANY_OBJECT,
    RT_REQ_SAME_SHAPE,              /* the packs `subject` and `type` have equal lengths; `subject` comes first */
    RT_REQ_INVERSE,                 /* the member type `subject` need not conform to `proto`: T.Element: ~Copyable */
} RtReqKind;

typedef struct RtRequirement {
    RtReqKind kind;
    const RtType *subject;          /* PARAM or ASSOC */
    const RtDecl *proto;            /* CONFORMS, INVERSE */
    const RtType *type;             /* SAME_TYPE, SUPERCLASS, SAME_SHAPE */
} RtRequirement;

typedef struct {
    bool is_pack, is_value;         /* `each T`, `let n: Int` */
    bool not_copyable, not_escapable;   /* `~Copyable`, `~Escapable`; without them a parameter is both */
} RtGenericParam;

/* Minimal and sorted the way Swift sorts requirements; rt_sig_canonicalize makes it so. */
typedef struct RtGenericSig {
    const unsigned *params_per_depth;   /* number of parameters declared at each depth, outermost first */
    size_t ndepths;
    const RtRequirement *reqs;          /* of all depths */
    size_t nreqs;
    const RtGenericParam *params;       /* of all depths, one after the other; NULL if none is special */
} RtGenericSig;

/* ---- Declarations ---- */

typedef enum {
    RT_DECL_MODULE = 0,
    RT_DECL_STRUCT,
    RT_DECL_ENUM,
    RT_DECL_CLASS,
    RT_DECL_PROTOCOL,
    RT_DECL_EXTENSION,      /* as a context: `extended` in `parent` (the module), with its own signature */
    RT_DECL_FUNC,           /* as a context of local types, or the owner of an opaque result */
    RT_DECL_VAR,            /* owner of an opaque result; key path component */
    RT_DECL_SUBSCRIPT,
    RT_DECL_BODY,           /* the code that declares a type: a function, closure or value, or that of the top level. Only
                             * RtEmit.spell knows its name */
} RtDeclKind;

typedef enum { RT_ACCESS_PRIVATE = 0, RT_ACCESS_FILEPRIVATE, RT_ACCESS_INTERNAL, RT_ACCESS_PACKAGE, RT_ACCESS_PUBLIC,
               RT_ACCESS_OPEN } RtAccess;

/* Where a declaration comes from decides how to refer to it. */
typedef enum {
    RT_ORIGIN_FILE = 0,     /* this object defines it */
    RT_ORIGIN_MODULE,       /* another file of the same module */
    RT_ORIGIN_EXTERNAL,     /* another Swift module */
    RT_ORIGIN_OBJC,         /* imported Objective-C class or protocol; its module is named "__C" */
    RT_ORIGIN_C,            /* imported C struct, enum or typedef: its metadata is emitted where it is used */
} RtOrigin;

typedef struct {
    const char *name;
    const RtType *type;     /* in terms of the generic parameters of the type; for weak: the Optional */
    bool is_var;
    enum { RT_REF_STRONG = 0, RT_REF_WEAK, RT_REF_UNOWNED, RT_REF_UNMANAGED } ref;
    const char *discriminator;  /* private properties: "_<32 hex digits>", else NULL */
    RtAccess access;            /* of a property of a class: who may see where it is */
    bool hides_concurrency;        /* its symbol says less than `type`: whoever spells for the records knows it */
} RtField;

typedef struct {
    const char *name;
    const RtType *payload;  /* NULL without associated values; one value: that type; more: a TUPLE */
    bool indirect;
    bool tuple_value;       /* one value that is itself a tuple, not a list of values: `case a((Int, Int))` */
} RtCase;

typedef enum { RT_M_METHOD = 0, RT_M_INIT, RT_M_GETTER, RT_M_SETTER, RT_M_MODIFY, RT_M_READ } RtMethodKind;

/* A vtable entry that a class adds or overrides. `symbol` is the implementation. */
typedef struct {
    RtMethodKind kind;
    RtAccess access;            /* who may see the descriptor of the entry */
    const char *symbol;         /* async: the async function pointer */
    const char *descriptor;     /* the `Tq` symbol of the entry; for overrides: that of the overridden entry */
    const RtDecl *introduced_by;/* override: the class that added the entry, else NULL */
    const char *thunk;              /* an override called in another way than `symbol`: what the entry holds in its place, or NULL */
    bool instance;              /* not static/class */
    bool async;
    bool dynamic;               /* reached through Objective-C only: no entry */
    bool deleted;               /* entry exists but the implementation was removed */
} RtMethod;

/* What is known about the size of a type that another module defines. */
typedef struct {
    bool known;                 /* false: use its metadata if it is resilient, else fields or cases tell the layout */
    uint32_t size, align, xi;
    bool pod, bitwise_takable;
    const uint8_t *spare;       /* spare bits that a multi-payload enum may use, `size` bytes, or NULL for none */
    /* how the extra inhabitants are stored */
    enum { RT_XI_NONE = 0, RT_XI_POINTER, RT_XI_STRING, RT_XI_BOOL, RT_XI_NULL_ONLY, RT_XI_CALL } xi_kind;
    uint32_t xi_offset;
    const RtType *xi_type;      /* the part at xi_offset that has them; NULL: xi_kind says how they are stored */
    bool c_record;              /* a struct or union of C: `offsets` are those of the fields, which are all that has to
                                 * be copied by more than its bytes */
    const uint32_t *offsets;
} RtKnownLayout;

struct RtDecl {
    RtDeclKind kind;
    RtOrigin origin;
    RtAccess access;
    const char *name;               /* module name, type name, function base name */
    const char *discriminator;      /* private and fileprivate declarations: "_<32 hex digits>", else NULL */
    const RtDecl *parent;           /* the context; NULL for a module only */
    unsigned local_index;           /* declarations inside a function: number among equal names */
    RtGenericSig sig;               /* parameters and requirements of this declaration and all its contexts.
                                     * PROTOCOL: no parameters; what it demands of its associated types, on Self =
                                     * PARAM(0,0). Inherited protocols are in `inherited`. */
    bool resilient;                 /* defined in another module that evolves; for a PROTOCOL: a conformance has no
                                     * fixed witness table */

    const RtField *fields;          /* STRUCT, CLASS: stored properties in source order */
    size_t nfields;
    const RtCase *cases;            /* ENUM */
    size_t ncases;
    RtKnownLayout layout;           /* EXTERNAL and C types */
    const char *letters;            /* imported types: what stands behind the name if it is not the letter of the kind: "a", "LeV" */
    const char *mangled;            /* standard library types with a short name: "Si", "SS", "Sa"; or a C name */
    const char *swift_name;         /* C types: the name in Swift, NULL if that is `name` */
    bool raw_layout;                /* STRUCT with @_rawLayout: memory without fields, as `raw_count` values of `raw_like` lie, or */
    const RtType *raw_like;         /* if that is NULL, raw_size bytes at raw_align. `raw_moves`: movesAsLike */
    uint32_t raw_count, raw_size, raw_align;
    bool raw_moves;
    uint32_t min_align;             /* STRUCT with @_alignment(N): minimum alignment (power of two), or 0 */
    size_t nvalues;                 /* C enums: how many of the values have a name; SIZE_MAX: not known */

    const RtType *superclass;       /* CLASS */
    const RtMethod *methods;
    size_t nmethods;
    const char *deinit_symbol;      /* the deallocating deinit `fD`, or NULL for the standard one */
    bool is_final, is_actor, is_default_actor, is_objc;
    bool not_copyable, not_escapable;   /* STRUCT, ENUM declared `: ~Copyable`, `: ~Escapable` */
    bool maybe_copyable, maybe_escapable;   /* and an extension gives it back under conditions */
    bool has_deinit;                    /* STRUCT, ENUM: destroying a value runs code, whatever it stores */
    bool usable_from_inline;            /* internal, but other modules may refer to it: linked like a public one */
    const char *objc_name;          /* Objective-C runtime name of an imported or @objc(name) class or protocol */

    bool class_bound;               /* PROTOCOL */
    bool is_error;                  /* PROTOCOL: Swift.Error, whose existential is one word */
    bool is_marker;                 /* PROTOCOL: Sendable and the like, absent at run time */
    const char *order_module;       /* module name for canonical protocol ordering (TypeDecl::compare); NULL: module_of */
    const RtDecl *const *inherited; /* PROTOCOL */
    size_t ninherited;
    const char *const *assoc_names; /* PROTOCOL: declared associated types */
    size_t nassoc;

    const RtDecl *extended;         /* EXTENSION */
    const RtType *type;             /* FUNC, VAR, SUBSCRIPT: interface type without Self */
    const char *const *labels;      /* FUNC, SUBSCRIPT: argument labels, NULL for `_` */
    size_t nlabels;
    bool is_static, is_mutating;
    bool addressable;               /* STRUCT, ENUM: @_addressableForDependencies, and C structs: a table flag says so */
    const RtType *const *opaque_underlying;     /* the concrete types of the opaque results */
    const RtRequirement *opaque_reqs;           /* what is promised about them; subject PARAM(depth = sig depths, i) */
    size_t nopaque, nopaque_reqs;
};

/* ---- The object being written ---- */

/* What stands between the start and the suffix of a name: the first of these that is set. */
typedef struct RtSpell {
    const RtDecl *const *refs;      /* `nrefs` descriptors as the name of a type reference lists them, each after a space */
    const char *const *ref_names;   /* where it is not NULL, it stands in place of the name of refs[i] */
    size_t nrefs;
    const char *field;              /* a stored property of `decl` */
    const RtDecl *proto;            /* the conformance of `decl` to it, followed by one of: */
    bool is_entry;                 /* or an entry in the witness tables of the protocol `decl`, one of the same: */
    const char *assoc;              /*   an associated type */
    const RtDecl *needed;           /*   a protocol that `subject` has to conform to, a type below Self, or Self if NULL */
    const RtType *subject;
    bool short_needed;              /*   without its kind */
    const RtType *lazy;             /* with `proto`: comes before the conformance */
    const RtType *type;
    const RtDecl *decl;
} RtSpell;

typedef struct RtEmit {
    CgModule *mod;                  /* symbols and sections: mod->me, mod->secs */
    Arena *arena;                   /* lives as long as the object */
    const RtDecl *module;           /* the module being compiled */
    uint32_t minos;                 /* encoded like LC_BUILD_VERSION */
    bool exported;                  /* internal declarations get external symbols (testing, other files) */
    const char *error;              /* first refusal, NULL if none */
    /* May be NULL. The type that the conformance of `base`, which is no parameter, gives to the member `name` of `proto`,
     * written with the parameters that are in `base`. NULL: not known. */
    const RtType *(*member)(void *cx, const RtType *base, const RtDecl *proto, const char *name);
    void *member_cx;
    /* May be NULL. A name with something in it that code declares: such a name spells out the whole function or closure around
     * it, which records do not describe. `prefix` comes first, `suffix` last. NULL: not known. */
    const char *(*spell)(void *cx, const char *prefix, const RtSpell *what, const char *suffix);
    void *spell_cx;
    /* May be NULL: then types from C are written by name. Else a record refers to their descriptors, and this is called
     * for each such mention: the object has to get what rt_emit_foreign writes. False: it cannot. */
    bool (*foreign)(void *cx, const RtDecl *d);
    void *foreign_cx;
    /* May be NULL: then nothing can require a protocol of Objective-C. The symbol of a place in this object that has the
     * address of the protocol. NULL: there can be none. */
    const char *(*objc_protocol)(void *cx, const RtDecl *d);
    void *objc_protocol_cx;
    bool shapes;                    /* the oldest system that the object is for has a runtime that knows shapes of types */
    /* May be NULL. Told of each function as soon as it is written: it goes from `start` to the end of the code so far. */
    void (*wrote)(void *cx, const char *symbol, size_t start);
    void *wrote_cx;
    void *std, *mangle, *layout, *access, *extra; /* private caches of the rt_*.c files, zero at the start */
} RtEmit;

static inline size_t rt_code_size(const RtEmit *e) { return e->mod->me.secs[e->mod->secs.text].len; }
static inline void rt_wrote(RtEmit *e, const char *symbol, size_t start) {
    if (e->wrote && rt_code_size(e) > start) e->wrote(e->wrote_cx, symbol, start);
}

/* Remember the first reason; always returns false. The text is copied. */
bool rt_refuse(RtEmit *e, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

/* ---- rt_mangle.c ---- */

typedef enum {
    RT_SYM_DESCRIPTOR = 0,      /* Mn; Mp for protocols */
    RT_SYM_METADATA,            /* N */
    RT_SYM_FULL_METADATA,       /* Mf */
    RT_SYM_ACCESSOR,            /* Ma */
    RT_SYM_PATTERN,             /* MP */
    RT_SYM_INSTANTIATION,       /* Mi */
    RT_SYM_COMPLETION,          /* Mr */
    RT_SYM_CACHE,               /* MI: instantiation cache of a generic type; Ml: singleton cache */
    RT_SYM_SINGLETON_CACHE,
    RT_SYM_FIELDS,              /* MF */
    RT_SYM_VALUE_WITNESSES,     /* WV */
    RT_SYM_WITNESS_COPY_BUFFER, /* wCP, wxx, wcp, wca, wtk, wta, wet, wst, wug, wup, wui: same order as the table */
    RT_SYM_WITNESS_DESTROY,
    RT_SYM_WITNESS_COPY,
    RT_SYM_WITNESS_ASSIGN_COPY,
    RT_SYM_WITNESS_TAKE,
    RT_SYM_WITNESS_ASSIGN_TAKE,
    RT_SYM_WITNESS_GET_SINGLE,
    RT_SYM_WITNESS_STORE_SINGLE,
    RT_SYM_WITNESS_GET_TAG,
    RT_SYM_WITNESS_PROJECT,
    RT_SYM_WITNESS_INJECT,
    RT_SYM_METACLASS,           /* Mm */
    RT_SYM_CLASS_BASE_OFFSET,   /* Mo */
    RT_SYM_METHOD_LOOKUP,       /* Mu */
    RT_SYM_DEALLOC,             /* fD */
    RT_SYM_FIELD_DESTROYER,     /* fE */
    RT_SYM_UPDATE,              /* MU: called by Objective-C before it uses a class that the runtime has to complete */
    RT_SYM_STUB,                /* Mt: stands for a class that the runtime makes until it has done so */
    RT_SYM_STUB_CLASS,          /* Ms: the address in it that Objective-C takes for a class */
    RT_SYM_DEINIT,              /* fd */
    RT_SYM_PROTOCOL_REQS_BASE,  /* TL */
    RT_SYM_OPAQUE_DESCRIPTOR,   /* the owner's name + QOMQ */
    RT_SYM_MODULE,              /* MXM */
    RT_SYM_EXTENSION,           /* MXE */
    RT_SYM_ANONYMOUS,           /* MXX */
} RtSymKind;

/* Full symbols, with the leading "_$s". They live in the arena. NULL after a refusal. */
const char *rt_symbol(RtEmit *e, const RtDecl *d, RtSymKind kind);
const char *rt_type_symbol(RtEmit *e, const RtType *t, const char *suffix);        /* "_$sSaySiGMD" for ([Int], "MD") */
const char *rt_field_offset_symbol(RtEmit *e, const RtDecl *d, const RtField *f);  /* vpWvd */
const char *rt_case_symbol(RtEmit *e, const RtDecl *d, const RtCase *c);           /* WC */
/* A function, variable or subscript with an entity suffix: "F", "vg", "vpMV", "cfC", "Tq" is added by the caller. */
const char *rt_member_symbol(RtEmit *e, const RtDecl *member, const char *suffix);
/* RtEmit.spell, with a refusal if it gives NULL. */
const char *rt_spell(RtEmit *e, const char *prefix, const RtSpell *what, const char *suffix);
/* The bare mangling of a type, without prefix: "SaySiG". */
const char *rt_mangled_type(RtEmit *e, const RtType *t);
/* A text that no other type has. It is no name: types that no symbol can name have one too. */
const char *rt_type_key(RtEmit *e, const RtType *t);

/* What the runtime calls the shape of `any P<Int>`, also with & Q, a superclass or .Type: the type with parameters in place of
 * the arguments. The metadata is that of the shape with a list of arguments. */
typedef struct {
    const char *symbol;             /* its record, which is in this object */
    bool shared;                    /* other modules may write it too: swift_getExtendedExistentialTypeMetadata makes the
                                     * metadata of a shared one, ..Metadata_unique that of another one */
    const RtType *const *args;      /* their metadata is what the runtime wants, in this order */
    size_t nargs;
} RtShape;

/* rt_shape.c. `t`: an EXISTENTIAL with constraints, or its EXIST_METATYPE. NULL after a refusal. */
const RtShape *rt_shape(RtEmit *e, const RtType *t);
/* `t` has a shape: it is not made of protocols alone. */
bool rt_has_shape(const RtType *t);

/* A type reference with symbolic references to descriptors, NUL terminated, in __swift5_typeref. Returns its symbol.
 * In a generic signature, parameters are written as they appear in `sig`. */
const char *rt_typeref(RtEmit *e, const RtType *t, const RtGenericSig *sig);
/* Says that the object needs the descriptor of an imported C type. */
bool rt_need_foreign(RtEmit *e, const RtDecl *d);
/* The type of a stored property, with its weak or unowned storage. */
const char *rt_field_typeref(RtEmit *e, const RtField *f, const RtGenericSig *sig);
/* A reference to the declaration alone, without arguments: what a field record begins with. */
const char *rt_descriptor_typeref(RtEmit *e, const RtDecl *d);
/* A pointer to `target` that the linker fills in, for relative references to other modules. */
const char *rt_indirect_symbol(RtEmit *e, const char *target);
bool rt_sig_canonicalize(RtEmit *e, RtGenericSig *sig);

/* ---- rt_layout.c ---- */

typedef struct {
    bool fixed;                 /* false: only the runtime knows; nothing below is valid except `pod` == false */
    uint32_t size, stride, align, xi;
    bool pod, bitwise_takable;
    bool has_buffer;            /* has an `any P` that may store its value inside: an enum leaves the bits of such a
                                 * payload alone and puts its tag after it */
    bool addressable;           /* something in it is `addressable`, see RtDecl */
    const uint8_t *spare;       /* `size` bytes, bit set = usable by a multi-payload enum; never NULL when size > 0 */
    const uint32_t *offsets;    /* STRUCT fields, TUPLE elements */
    const RtType *xi_type;      /* the part whose extra inhabitants these are, NULL if xi is 0 */
    uint32_t xi_offset;         /* where that part begins */
    uint32_t xi_tables;         /* not 0: the part is a weak or unowned reference with so many witness tables behind it. Extra
                                 * value i has i in place of the reference, 1 as the first table and 0 as the others */
    uint32_t xi_first;          /* so many numbers of that part are values of this type: extra value i is written as xi_first + i.
                                 * 1 for `unowned(unsafe) var x: C?`, where null is nil */
} RtLayout;

/* How the cases of a fixed-size enum are stored. */
typedef struct {
    enum { RT_ENUM_EMPTY = 0, RT_ENUM_TAG_ONLY, RT_ENUM_SINGLE_PAYLOAD, RT_ENUM_MULTI_PAYLOAD } strategy;
    size_t npayload, nempty;
    uint32_t payload_size;
    const uint8_t *tag_mask;    /* MULTI_PAYLOAD: payload bits that hold the tag, payload_size bytes, or NULL */
    uint32_t tag_mask_bits;
    const uint8_t *common_spare;/* MULTI_PAYLOAD: spare in every payload; empty cases are numbered in the other bits */
    uint64_t ntags;             /* MULTI_PAYLOAD: tag values in use, payload cases first */
    const uint8_t *xi_first, *xi_rest;  /* MULTI_PAYLOAD: extra value i is ~i, its bits put into those of xi_first, then
                                 * of xi_rest, then of the bytes after the payload; the rest of the payload is 0 */
    uint32_t extra_tag_bytes;   /* bytes after the payload */
    uint32_t xi_used;           /* SINGLE_PAYLOAD: empty cases stored as extra inhabitants of the payload */
    const uint32_t *order;      /* order[i]: number that the runtime gives case i (payload cases first) */
} RtEnumLayout;

/* Layout of a type as this module sees it. `sig` may be NULL for a concrete type. NULL after a refusal. */
const RtLayout *rt_layout(RtEmit *e, const RtType *t, const RtGenericSig *sig);
/* Layout of a declaration's own instances: the value for structs and enums, the object for classes. */
const RtLayout *rt_decl_layout(RtEmit *e, const RtDecl *d);
/* One stored property, with its weak or unowned storage. Not cached. */
const RtLayout *rt_field_layout(RtEmit *e, const RtDecl *d, size_t i);
/* The offsets of the fields of a struct whose layout is fixed. */
const uint32_t *rt_field_offsets(RtEmit *e, const RtDecl *d);
/* What a field or payload `part` of `d` is in a type with these arguments, as far as its layout goes; NULL `args`: `part`.
 * NULL after a refusal. */
const RtType *rt_part_type(RtEmit *e, const RtDecl *d, const RtType *const *args, const RtType *part);
/* The same for a value of type T, where T is `t`: what the runtime and generic code hold. */
const RtType *rt_held_type(RtEmit *e, const RtType *t);
/* The same in a type that has `args` for the parameters of `d`; NULL: its own. `sig`: what `args` are written in. */
const RtLayout *rt_field_layout_in(RtEmit *e, const RtDecl *d, size_t i, const RtType *const *args, const RtGenericSig *sig);
const RtEnumLayout *rt_enum_layout(RtEmit *e, const RtDecl *d);
/* The same for one instance of a generic enum. */
const RtEnumLayout *rt_enum_type_layout(RtEmit *e, const RtType *t, const RtGenericSig *sig);

/* Objects of the class are counted by Swift, not through Objective-C. */
bool rt_counted_by_swift(const RtDecl *d);
/* Only classes can conform to the protocol. */
bool rt_class_bound(const RtDecl *p);

/* ---- Code helpers shared by the emitters ----
 * Code is written for the text section. x0-x17 are scratch. A location is a base register and an offset. */

/* Where code finds the arguments of a generic signature. */
typedef struct {
    const RtGenericSig *sig;
    enum { RT_ENV_NONE = 0,
           RT_ENV_FRAME,        /* key arguments stored one after the other at [frame register + offset] */
           RT_ENV_METADATA,     /* [frame register + offset] holds metadata of the declaration `decl` */
    } kind;
    int reg;                    /* 29 or a callee-saved register */
    int32_t offset;
    const RtDecl *decl;
} RtEnv;

/* ---- rt_witness.c ---- */

/* Copy, take or destroy one value of any type. dst and src are callee-saved registers (19-28) that hold addresses;
 * `env` gives generic arguments. Calls may clobber x0-x17. */
typedef enum { RT_OP_COPY_INIT = 0, RT_OP_COPY_ASSIGN, RT_OP_TAKE_INIT, RT_OP_TAKE_ASSIGN, RT_OP_DESTROY } RtValueOp;
bool rt_emit_value_op(RtEmit *e, RtValueOp op, const RtType *t, int dst, int src, const RtEnv *env);

/* Read the number of the active case into w0 / make case w1 active (payload already stored), at the address in x0. */
bool rt_emit_enum_get_tag(RtEmit *e, const RtDecl *d);
bool rt_emit_enum_store_tag(RtEmit *e, const RtDecl *d);

/* Table and functions of a struct or enum. For a generic or resilient type this is the pattern's table. */
/* The functions that destroy a value which cannot be copied, take it over another one or move it, if that is more than bytes,
 * are not written here but by one/rec_value.c: they run deinits. */
bool rt_emit_value_witnesses(RtEmit *e, const RtDecl *d);
const char *rt_no_copy(RtEmit *e);              /* stands for the functions that copy, if that cannot be done */
/* Symbol of the table to point at from metadata: an own table or one that the runtime exports. */
const char *rt_value_witness_symbol(RtEmit *e, const RtDecl *d);

/* ---- rt_nominal.c, rt_class.c ---- */

/* The parts of a struct or enum: descriptor with field records and type record; metadata with its accessor, if the layout
 * is known here; or the pattern of a generic type with its cache. */
bool rt_emit_type_records(RtEmit *e, const RtDecl *d);
bool rt_emit_static_metadata(RtEmit *e, const RtDecl *d);
bool rt_emit_generic_pattern(RtEmit *e, const RtDecl *d);
/* rt_foreign.c: descriptor, field records, value witnesses, metadata and accessor of a C type or a CF class. Every object
 * that uses the type has them; the runtime picks one metadata for the whole process, so only the accessor (Ma) may be
 * asked for it. */
bool rt_emit_foreign(RtEmit *e, const RtDecl *d);
/* Everything other code may refer to: descriptor, field records, metadata or pattern, accessor, type record. */
bool rt_emit_struct(RtEmit *e, const RtDecl *d);
bool rt_emit_enum(RtEmit *e, const RtDecl *d);
/* The same for a generic struct or enum whose size depends on its arguments. The functions that copy, move and destroy a value,
 * and the one that completes the metadata (Mr), are written elsewhere; so are `get_extra` and `store_extra`, which are NULL
 * for an enum with several payloads. */
bool rt_emit_dependent(RtEmit *e, const RtDecl *d, const char *get_extra, const char *store_extra);
/* Where a class has a stored property of its own. */
typedef struct {
    const RtLayout *layout;
    uint32_t offset;            /* in an object; 0 for one without a size and where only the runtime knows it */
    bool has_variable;          /* there is a variable with the offset (Wvd). Else it is in the metadata only */
    bool changes;               /* the runtime writes to that variable */
} RtPlace;
/* The objects of a class, as far as they are known: what only the runtime can lay out takes no room here. */
typedef struct {
    uint32_t start, size, align;    /* start: where the runtime is told that the class's own part begins */
    bool fixed;
    const RtPlace *places;          /* one for each stored property of the class itself */
} RtInstance;
const RtInstance *rt_class_instance(RtEmit *e, const RtDecl *d);
/* The metadata of a class is also an object of the Objective-C runtime, whose parts somebody else has written. For a
 * generic class these are all in the record at `data`, which the runtime copies for each instance. */
typedef struct {
    const char *data;           /* the class data */
    const char *metaclass;
    const char *superclass;     /* the root of all Swift classes for one without a superclass; NULL: the runtime finds it */
    bool has_destroyer;         /* the function that destroys the fields (fE) is written elsewhere */
} RtObjcParts;
/* How the metadata of a class comes to be. */
typedef enum {
    RT_CLASS_WHOLE,             /* everything is written here */
    RT_CLASS_UPDATED,           /* the runtime finds the places of the stored properties */
    RT_CLASS_LINKED,            /* there is a generic superclass, which the runtime has to make first */
    RT_CLASS_RESILIENT,         /* one of the superclasses belongs to a module that may change: the runtime makes it from a pattern */
    RT_CLASS_GENERIC            /* made for each instance */
} RtClassForm;
/* False: refused. */
bool rt_class_form(RtEmit *e, const RtDecl *d, RtClassForm *out);
/* The bytes of its descriptor between the generic parameters and the methods that it adds, with the two words in front of
 * those. */
bool rt_class_before_methods(RtEmit *e, const RtDecl *d, uint32_t *out);
/* Its stored properties lie where RtInstance says, whatever is above it. */
bool rt_has_fixed_places(RtEmit *e, const RtDecl *d);
/* Written elsewhere are the completion function (Mr), for each form but the first; and without rt_has_fixed_places the
 * function that destroys the fields (fE). The class data of RT_CLASS_UPDATED names RT_SYM_UPDATE. */
bool rt_emit_class(RtEmit *e, const RtDecl *d, const RtObjcParts *objc);
/* A class whose superclass is one of Swift has a function that destroys its fields, if any of them needs it. NULL: none.
 * False: refused. */
bool rt_field_destroyer(RtEmit *e, const RtDecl *d, const char **out);
/* A function `sym` that destroys the fields of a class, which stand at `places` in the object. */
bool rt_emit_field_destroyer(RtEmit *e, const RtDecl *d, const uint32_t *places, const char *sym, bool in_module);
/* Module, extension and anonymous contexts that descriptors point to. Returns the symbol. */
const char *rt_emit_context(RtEmit *e, const RtDecl *d);
/* False: what is declared in the extension belongs to the extended type itself, for names and for the records. */
bool rt_extension_is_context(const RtDecl *ext);
/* Generic header and requirement records of a descriptor, relative to symbol `base` at section offset `base_off`. */
bool rt_emit_generic_params(RtEmit *e, int section, const char *base, size_t base_off, const RtGenericSig *sig);
bool rt_emit_requirements(RtEmit *e, int section, const char *base, size_t base_off, const RtRequirement *reqs,
                          size_t nreqs, const RtGenericSig *sig);
/* Number and order of key arguments: parameters that need metadata, then witness tables. */
size_t rt_key_arguments(const RtGenericSig *sig);

/* Where a class keeps its own part of its metadata, in bytes from the metadata address (the address that `N`, `Ma` and
 * the first word of an object give). First the key generic arguments, then one word for each stored property, then the
 * vtable entries that the class introduces. The parts of its superclasses come before.
 * fixed == false: a superclass belongs to a module that may change, so the part begins at a distance that only the
 * runtime knows. It is the first word at the symbol `base` (Mo); the offsets below count from there. */
typedef struct {
    bool fixed;
    const char *base;
    uint32_t generic_args;      /* the arguments in the order of rt_key_arguments, one word each */
    uint32_t field_offsets;     /* word i: offset of stored property i in an object */
    uint32_t vtable;
    uint32_t end;               /* behind the last entry; fixed: the size of the metadata from its address on */
} RtClassMembers;
/* For a class that this build declares. NULL after a refusal: a class of another module that may change has no offsets,
 * its methods are called through their dispatch thunks (Tj) or looked up with the method lookup function (Mu). */
const RtClassMembers *rt_class_members(RtEmit *e, const RtDecl *d);
/* Only the place of the generic arguments counts here (field_offsets: their end). Also for a class of another module that
 * may change. */
const RtClassMembers *rt_class_arguments(RtEmit *e, const RtDecl *d);
/* The entry of d->methods[i]. An override shares the entry of the method that it overrides, so *owner is the class whose
 * members `*offset` belongs to: rt_class_members(e, *owner) says whether it is fixed. False after a refusal, also for a
 * method that has no entry. */
bool rt_vtable_entry(RtEmit *e, const RtDecl *d, size_t i, const RtDecl **owner, uint32_t *offset);

/* ---- rt_access.c ---- */

/* Leave metadata for `t` in x0 (x1 = state when `request` is not 0). Uses the direct symbol, the accessor, or a cached
 * demangling, as swiftc does; never assumes that a type is complete when it is not. */
bool rt_emit_metadata(RtEmit *e, const RtType *t, const RtEnv *env, uint32_t request);
/* Leave the witness table for `t: proto` in x0. */
bool rt_emit_witness_table(RtEmit *e, const RtType *t, const RtDecl *proto, const RtEnv *env);
/* Leave metadata of base.Name in x0. */
bool rt_emit_associated_type(RtEmit *e, const RtType *assoc, const RtEnv *env, uint32_t request);
/* Metadata pointer as static data if `t` has a constant address: symbol and addend, else false without a refusal. */
bool rt_static_metadata(RtEmit *e, const RtType *t, const char **symbol, int64_t *addend);
/* Descriptor of the opaque results of `owner`. */
bool rt_emit_opaque_descriptor(RtEmit *e, const RtDecl *owner);

/* ---- rt_keypath.c ---- */

typedef enum { RT_KP_STORED = 0, RT_KP_COMPUTED, RT_KP_OPTIONAL_CHAIN, RT_KP_OPTIONAL_FORCE, RT_KP_OPTIONAL_WRAP,
               RT_KP_TUPLE_ELEMENT } RtKeyPathComponentKind;

typedef struct {
    RtKeyPathComponentKind kind;
    const RtDecl *owner;            /* STORED: the struct or class */
    size_t index;                   /* STORED: field; TUPLE_ELEMENT: element */
    const RtType *type;             /* type of the value after this component */
    const char *getter, *setter;    /* COMPUTED: thunks with the key path calling convention; setter may be NULL */
    bool mutating_setter;
    enum { RT_KP_ID_FUNCTION = 0, RT_KP_ID_VTABLE, RT_KP_ID_STORED } id_kind;
    const char *id_symbol;          /* what makes two components equal */
    const char *external;           /* property descriptor of another module, or NULL */
    const RtElem *captures;         /* subscript arguments stored in the component */
    size_t ncaptures;
    const char *equals, *hash;      /* functions for the captures */
} RtKeyPathComponent;

typedef struct {
    const RtType *root, *value;
    const RtKeyPathComponent *components;
    size_t ncomponents;
    const RtGenericSig *sig;        /* NULL if no generic arguments are captured */
    const char *objc_string;        /* KVC string for #keyPath-compatible paths, or NULL */
} RtKeyPath;

const char *rt_emit_keypath_pattern(RtEmit *e, const RtKeyPath *kp);
/* Leave the key path object in x0 (+1). */
bool rt_emit_keypath(RtEmit *e, const RtKeyPath *kp, const RtEnv *env);

#ifdef __cplusplus
}
#endif

#endif /* RT_TYPE_H */
