#ifndef RAPIDC_TYPECHECK_H
#define RAPIDC_TYPECHECK_H

#include "arena.h"
#include "ast.h"
/* The module format reserves bit 31 of an unsigned flags enum. Keep the
 * pre-C23 extension local to that dependency when checking C11 clients. */
#if defined(__clang__) && defined(__STDC_VERSION__) && __STDC_VERSION__ < 202311L
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc23-extensions"
#endif
#include "../sdk/rapidmod.h"
#if defined(__clang__) && defined(__STDC_VERSION__) && __STDC_VERSION__ < 202311L
#pragma clang diagnostic pop
#endif
#include "../sdk/sdk_swift.h"
#include "../sdk/sdk_swift_v2.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum TcTypeKind {
    TC_TY_ERROR = 0,
    TC_TY_VAR,
    TC_TY_PRIM,
    TC_TY_NOMINAL,
    TC_TY_OPTIONAL,
    TC_TY_ARRAY,
    TC_TY_DICT,
    TC_TY_SET,
    TC_TY_TUPLE,
    TC_TY_FUNC,
    TC_TY_METATYPE,
    TC_TY_GEN_PARAM,
    TC_TY_ANY,
} TcTypeKind;

typedef enum TcPrimKind {
    TC_PRIM_VOID = 0,
    TC_PRIM_NEVER,
    TC_PRIM_BOOL,
    TC_PRIM_INT,
    TC_PRIM_INT8,
    TC_PRIM_INT16,
    TC_PRIM_INT32,
    TC_PRIM_INT64,
    TC_PRIM_UINT,
    TC_PRIM_UINT8,
    TC_PRIM_UINT16,
    TC_PRIM_UINT32,
    TC_PRIM_UINT64,
    TC_PRIM_DOUBLE,
    TC_PRIM_FLOAT,
    TC_PRIM_CGFLOAT,
    TC_PRIM_STRING,
    TC_PRIM_CHARACTER,
    TC_PRIM_SUBSTRING,
    TC_PRIM_STATIC_STRING,
} TcPrimKind;

typedef enum TcLitKind {
    TC_LIT_NONE = 0,
    TC_LIT_INT,
    TC_LIT_FLOAT,
    TC_LIT_STRING,
    TC_LIT_NIL,
    TC_LIT_EMPTY_ARRAY,
    TC_LIT_EMPTY_DICT,
} TcLitKind;

typedef struct TcType TcType;

typedef struct TcTupleElem {
    StrView label;
    TcType *type;
} TcTupleElem;

typedef enum TcOwnership {
    TC_OWN_DEFAULT = 0,
    TC_OWN_BORROWING,
    TC_OWN_CONSUMING,
    TC_OWN_INOUT,
} TcOwnership;

/* `@convention(...)`: how a function is called. */
typedef enum TcConvention { TC_CONVENTION_SWIFT = 0, TC_CONVENTION_THIN, TC_CONVENTION_C, TC_CONVENTION_BLOCK } TcConvention;

/* How an argument is passed, as far as it is written with the parameter. */
typedef struct TcParamFacts {
    uint8_t own;      /* TcOwnership */
    bool fixed;       /* `__owned`: the function owns it, but may not change it; `__shared` */
    bool autoclosure;
    bool isolated;
    bool sending;
    bool escaping;    /* @escaping is written */
    bool noescape;    /* a function that may not escape */
} TcParamFacts;

typedef struct TcFuncParam {
    StrView label;
    TcType *type;
    bool has_default;
    bool is_inout;
    bool is_variadic;
    TcParamFacts facts;
} TcFuncParam;

/* Which `some` a type comes from. Two values have the same hidden type only if
 * the place and the generic arguments of the owner are equal. */
typedef struct TcOpaque {
    const AstType *syntax;          /* the `some P` in the source, or NULL */
    const struct SdkV2Member *library; /* the library member with it, or NULL if not known */
    uint32_t index;                 /* in the signature of `library` */
    const AstDecl *decl;            /* the declaration with `syntax`, or NULL if that is not known */
    const struct TcOpaque *place;   /* the same `some` as it is written, with the parameters of its owner as `args` */
    TcType **args;                  /* only with an image */
    uint32_t arg_count;
    const struct TcOpaque *others;  /* the same place with other arguments */
    uint64_t args_hash;
    uint32_t others_count;
    uint32_t others_cap;
    const struct TcOpaque **others_ht;
    /* (some P).A: an associated type of the hidden type `base`. The others are then not set. */
    const struct TcType *base;
    StrView member;
} TcOpaque;

/* What an existential demands besides protocols with members. */
enum {
    TC_EXIST_SENDABLE     = 1u << 0,
    TC_EXIST_ANY_OBJECT   = 1u << 1,
    TC_EXIST_OTHER_MARKER = 1u << 2, /* Copyable and the like */
    TC_EXIST_SUPPRESSED   = 1u << 3, /* ~Copyable or ~Escapable */
    TC_EXIST_ITSELF       = 1u << 4, /* of a metatype: the type of the value `(any P).self`, not `any P.Type` */
    TC_EXIST_EXPLICIT     = 1u << 5, /* explicitly written `any P`, distinct from `Self` */
    TC_EXIST_NOT_COPYABLE  = 1u << 6, /* beside SUPPRESSED: what it is */
    TC_EXIST_NOT_ESCAPABLE = 1u << 7,
};

/* `exist` of a tuple that is none: see typecheck_pack.c. */
enum {
    TC_PACK_REPEAT = 1u << 5,        /* `repeat P`, with P as its only element */
    TC_PACK_VALUE  = 1u << 6,        /* what a parameter pack stands for */
};

struct TcType {
    TcTypeKind kind;
    bool implicit_unwrap; /* OPTIONAL declared with T!, for the declaration's own uses */
    uint8_t exist;        /* TC_EXIST_* of an existential; ANY with ANY_OBJECT is AnyObject */
    bool closed;          /* mentions nothing that a substitution replaces; see tc_note_shape */
    uint64_t shape;       /* equal for equal types, 0 if it can still change */
    /* Set if this is `some P`: the hidden type, of which only P is known.
     * A protocol type without it is an existential, with or without `any`. */
    const TcOpaque *opaque;
    union {
        TcPrimKind prim;
        struct {
            uint32_t id;
        } var;
        struct {
            StrView module;
            StrView name;
            TcType **type_args;
            uint32_t type_arg_count;
            uint32_t type_def_idx; /* UINT32_MAX if external/unresolved */
            bool sendable_keypath; /* inferred or explicit Sendable composition */
        } nominal;
        TcType *inner; /* OPTIONAL, ARRAY, SET, METATYPE */
        struct {
            TcType *key;
            TcType *val;
        } dict;
        struct {
            TcTupleElem *elems;
            uint32_t count;
        } tuple;
        struct {
            TcFuncParam *params;
            uint32_t param_count;
            TcType *ret;
            bool is_throws;
            bool is_async;
            bool is_escaping;
            bool is_sendable;
            bool is_main_actor;
            bool is_caller_isolated; /* nonisolated(nonsending) */
            bool sending_result;
            bool is_isolated_any;
            bool is_written;      /* read from a type in the source or an interface, and every word of it is kept here */
            uint8_t convention;   /* TcConvention */
            TcType *thrown;       /* E in throws(E), NULL for any Error */
            TcType *global_actor; /* one other than the main actor */
        } func;
        struct {
            StrView name;
            uint32_t id;
        } gen_param;
    } as;
};

typedef enum TcGenPlaceKind {
    TC_GEN_NO_PLACE = 0,  /* not known */
    TC_GEN_PARAM_PLACE,   /* a generic parameter: depth and index */
    TC_GEN_MEMBER_PLACE,  /* an associated type of `base`, or of Self if that is NULL */
} TcGenPlaceKind;

/* What a TC_TY_GEN_PARAM stands for. Depth 0 is the outermost generic
 * declaration; a declaration without parameters does not count. */
typedef struct TcGenPlace {
    TcGenPlaceKind kind;
    bool is_pack;
    uint32_t depth, index;
    const TcType *base;
    StrView member;
    const AstDecl *decl;  /* of the associated type, if it is in the source */
} TcGenPlace;

typedef enum TcDiagSeverity {
    TC_DIAG_ERROR = 0,
    TC_DIAG_WARNING = 1,
} TcDiagSeverity;

typedef struct TcDiag {
    TcDiagSeverity severity;
    uint32_t line;
    uint32_t col;
    const char *msg;
    uint32_t file; /* index into the files passed to tc_check_files */
} TcDiag;

/* A body with a result builder, for TcOptions.build. */
typedef struct TcBuildJob {
    AstStmt *const *body;
    uint32_t count;
    SrcLoc loc;
    uint32_t block_arity;          /* most arguments that a buildBlock takes; UINT32_MAX: any number */
    bool block_arity_zero;         /* buildBlock() exists */
    bool (*has)(void *data, const char *method, const char *first_label);  /* label NULL: any */
    AstExpr *(*spell)(void *data, SrcLoc loc);                             /* the builder as an expression */
    void *data;
} TcBuildJob;

#define TC_LANGUAGE_MODES 1
#define TC_OWN_NAME 1

/* Whether one trailing closure is matched with the parameters from the front only, as the feature
 * ForwardTrailingClosures and language mode 6 want, or from behind too. */
typedef enum TcTrailing {
    TC_TRAILING_FORWARD = 0,
    TC_TRAILING_BOTH_WAYS,
    TC_TRAILING_NOT_KNOWN          /* a library: calls where it matters have no answer */
} TcTrailing;

typedef enum TcIsolationKind {
    TC_ISOLATION_UNKNOWN = 0,
    TC_ISOLATION_NONE,         /* runs on no actor */
    TC_ISOLATION_CALLER,       /* runs wherever the caller does */
    TC_ISOLATION_GLOBAL_ACTOR, /* `actor` is the global actor */
    TC_ISOLATION_ACTOR,        /* `actor` is the type of the instance it runs on */
    TC_ISOLATION_DYNAMIC,      /* a function value that carries its own isolation */
} TcIsolationKind;

/* Where a declaration of the program runs; never DYNAMIC. */
typedef struct TcGivenIsolation {
    TcIsolationKind kind;
    bool on_main;                  /* GLOBAL_ACTOR: it is the main actor. Else: */
    const struct AstDecl *actor;   /* the type of the program that is the actor */
    bool older;                    /* GLOBAL_ACTOR: that comes from before concurrency, so breaking it is only warned about */
} TcGivenIsolation;

typedef struct TcOptions {
    const SdkSwift *sdk;          /* optional RSWK1 SDK interface table */
    const RMod *const *mods;      /* borrowed RMOD1 and RMOD2 modules */
    uint32_t mod_count;
    bool print_diags;             /* emit `line:col: error: ...` during check */
    FILE *diag_stream;            /* defaults to stderr */
    bool check_missing_return;    /* default true when opts == NULL */
    bool flow_elsewhere;          /* a later pass over the lowered program finds what is used before it is set, set twice,
                                     changed while it is lent, a missing return, and values that a switch leaves out. It knows the ways through a body
                                     exactly; what the checker can say about them from the syntax is not reported */
    uint32_t max_errors;          /* 0 = default (64) */
    const SdkSwiftV2 *sdk_v2;     /* optional RSWK2 full SDK interface table */
    bool default_main_actor;      /* declarations without an isolation belong to the main actor */
    uint32_t language_mode;       /* 4, 5, or 6 if 0: before 6, most data races are only warned about */
    uint32_t language_mode_minor; /* 2 for 4.2, 0 otherwise */
    bool races_elsewhere;         /* what is unsafe to share is judged from the typed tree (one/race.h), not here */
    TcTrailing trailing_closures;
    const char *package;          /* of the module being checked; NULL if none */
    const char *module_name;      /* of the module being checked: M in M.Thing. NULL: no such names are known */
    struct SdkImage *image;       /* optional: every declaration of the SDK; see typecheck_image.h */
    const char *inside;           /* a module of the image: the context checks bodies of its functions
                                     (tc_check_image_body) and sees what they see. NULL: a program */
    /* The calls that build an interpolated string, as an EXPR_DO, by ds_interpolate_with. NULL: only the parts of
     * strings are checked, and tc_replaced has no answers. */
    AstExpr *(*interpolate)(const void *data, Arena *arena, const AstExpr *e, AstExpr *start, AstExpr *result);
    const void *interpolate_data;
    /* The statements that a result builder makes of a body, by ds_apply_builder: an STMT_DO. NULL: 'why' has the reason.
     * Without this function, bodies with a builder get a type but tc_built_body has no answers. */
    const AstStmt *(*build)(const void *data, Arena *arena, const struct TcBuildJob *job, const char **why);
    const void *build_data;
    /* Whether a conformance derived this member. Such an init takes no other init from its type. NULL: none is derived. */
    bool (*derived)(const void *data, const struct AstDecl *member);
    const void *derived_data;
    /* Whether that member of a type is what satisfies the requirement: 1 yes, 0 no, -1 not known. `name` is the one that
     * both declare. NULL: labels decide. */
    int (*satisfies)(const void *data, const struct AstDecl *member, const struct AstDecl *requirement, StrView name);
    const void *satisfies_data;
    /* The actor of a type or member of the program. False: not one of its declarations. NULL: the rules of
     * typecheck_isolation.c decide. */
    bool (*isolation)(const void *data, const struct AstDecl *decl, TcGivenIsolation *out);
    const void *isolation_data;
    /* The files are those of a module image: of a body that is empty nobody knows what was in it, so nothing is said. */
    bool bodies_left_out;
    bool lazy_bodies;              /* defer Pass 2b/2c/3 per file to tc_check_file_bodies (parallel workers) */
    bool members_need_import;      /* MemberImportVisibility: see tc_image_sees_member */
    uint32_t platform, min_os;     /* Mach-O number of the platform, and the oldest system that the program is for as
                                      major << 16 | minor << 8 | patch. 0: every declaration counts as present */
} TcOptions;

typedef struct TcResult {
    bool ok;
    uint32_t error_count;
    uint32_t warning_count;
    uint32_t tvar_count;
    uint32_t constraint_count;
    uint32_t resolved_expr_count;
    uint32_t overload_resolutions;
    uint32_t dot_resolutions;
    double elapsed_ms;
} TcResult;

typedef struct TcContext TcContext;

typedef enum TcInitState {
    TC_INIT_UNKNOWN = 0,
    TC_INIT_UNINITIALIZED,
    TC_INIT_MAYBE,
    TC_INIT_INITIALIZED
} TcInitState;

TcContext *tc_create(const TcOptions *opts);
void tc_destroy(TcContext *ctx);

/* Keep imported module storage alive until tc_destroy. Additional modules
 * may supply extensions of types from earlier or later imports. */
bool tc_add_rmod(TcContext *ctx, const RMod *mod);

/* Another module of the same build, by the trees of its files. Bodies are not
 * needed and not read. The trees stay in use until tc_destroy, the array of
 * files too. Order does not matter; a module that no import leads to costs
 * nothing. Add them before the files are checked. */
#define TC_SOURCE_MODULES 1
typedef struct TcSourceModule {
    StrView name;
    StrView package;               /* empty if none */
    const SourceFile *const *files;
    size_t file_count;
    bool default_main_actor;       /* as in TcOptions, for this module */
    bool everywhere;               /* every file sees it without an import: the bridging header */
    bool from_c;                   /* built from C/Objective-C headers */
} TcSourceModule;
bool tc_add_source_module(TcContext *ctx, const TcSourceModule *module);

/* Whether the closures that this call gets belong to the main actor for how the call is written, whatever it means:
 * `DispatchQueue.main.async { }`. Measured in the language modes 5 and 6: another name for the type, a queue that a variable
 * holds and parentheses around a part of it do not count, a module in front does. */
bool tc_is_for_main_queue(const AstExpr *call);
/* Whether the body of a closure itself waits, or the closure is written `async`. */
bool tc_closure_waits(const AstExpr *closure);

bool tc_check_file(TcContext *ctx, const SourceFile *sf, TcResult *out_result);
bool tc_check_files(TcContext *ctx, const SourceFile *const *files, size_t count, TcResult *out_result);
/* Checks deferred Pass 2b/2c/3 bodies for one source file when TcOptions.lazy_bodies is set. */
void tc_check_file_bodies(TcContext *ctx, uint32_t file_idx);

/* Checks the body of a library function, initializer, property or subscript, by its id in
 * TcOptions.image, in a context with TcOptions.inside. Its expressions are those of
 * sdk_ast_with_body. False when it has none, when the declaration is not known in full, or when
 * something in it was reported: the library is valid, so a report means that a rule is missing. */
bool tc_check_image_body(TcContext *ctx, uint32_t id);
/* The same for the default values of its parameters, or the initial value of a stored property, whose expressions are
 * those of sdk_ast. */
bool tc_check_image_defaults(TcContext *ctx, uint32_t id);

/* A call returning the empty tuple has type TC_PRIM_VOID. An optional
 * invocation of it has type Void?. Function arity is independent of this
 * representation, so () -> T and (()) -> T take zero and one arguments. */
TcType *tc_expr_type(const TcContext *ctx, const AstExpr *expr);
TcType *tc_lookup_global_type(const TcContext *ctx, const char *name);
/* A type as messages show it. */
char *tc_ty_str(TcContext *ctx, const TcType *ty);

/* Snapshots are borrowed from the context. These queries never run
 * inference, create types or mutate the AST. A missing entry returns NULL
 * or TC_INIT_UNKNOWN. A binding index selects one pattern in a let or var.
 * Initialization state is measured immediately before the identifier use. */
TcType *tc_pattern_type(const TcContext *ctx, const AstPattern *pattern);
TcType *tc_binding_type(const TcContext *ctx, const AstDecl *decl, uint32_t index);
/* What the getter of a binding returns, if its body ends with that; NULL else. */
const AstExpr *tc_getter_value(const AstPatternBinding *b);
TcType *tc_for_in_element_type(const TcContext *ctx, const AstStmt *stmt);
TcInitState tc_init_state(const TcContext *ctx, const AstExpr *use);
TcType *tc_implicit_member_base(const TcContext *ctx, const AstExpr *expr);

/* Committed solutions are indexed by the call or closure expression itself.
 * The context owns the results until tc_destroy. Source declarations borrow
 * the AST. Synthesized and imported candidates can have a null declaration. */
typedef struct TcGenericBinding {
    StrView name;
    TcType *type;
    /* The argument is a box, `any P` or Any, and `type` is its type; the parameter stands for the
     * type of the value inside, known when the program runs. The result has the box again. */
    bool opened;
} TcGenericBinding;

typedef struct TcCallResolution {
    const AstDecl *declaration;
    TcType *result_type;
    const TcGenericBinding *substitutions; /* receiver, then method/function */
    uint32_t substitution_count;
    uint32_t receiver_substitution_count;  /* how many of them belong to the receiver */
    uint32_t parameter_count;
    const uint32_t *argument_to_parameter; /* ordinary, then trailing arguments */
    const uint32_t *argument_in_pack;      /* which element of a parameter `repeat P`; NULL without packs */
    uint32_t argument_count;
    TcType *const *parameter_types; /* substituted, including omitted defaults */
    const bool *parameter_autoclosure; /* non-NULL only when at least one parameter is @autoclosure */
    TcType *operator_self;      /* the type in which an operator that is a member was found */
    bool by_place;              /* the type of the place around the call is the parameter that is the result, not what the arguments are */
    bool by_price;              /* by_place, because that converts less than what the arguments are: see settle_place */
    bool joined;                /* a type argument is what several arguments have in common: see typecheck_join.c */
} TcCallResolution;

const TcCallResolution *tc_resolved_call(const TcContext *ctx, const AstExpr *expr);
const AstDecl *tc_resolved_overload(const TcContext *ctx, const AstExpr *expr);
/* The argument query returns the coercion target in source order, after
 * defaulted, variadic and trailing arguments have been matched. The
 * parameter query uses declaration order, including omitted defaults. */
TcType *tc_call_argument_type(const TcContext *ctx, const AstExpr *expr,
                              uint32_t argument);
TcType *tc_call_parameter_type(const TcContext *ctx, const AstExpr *expr,
                               uint32_t parameter);
TcType *tc_inferred_closure(const TcContext *ctx, const AstExpr *expr);
const TcGenericBinding *tc_generic_substitutions(const TcContext *ctx, const AstExpr *expr,
                                                uint32_t *count);

/* The declaration an expression refers to: a name, a member, a call, a
 * subscript or an operator. A call and its callee both name the called
 * function; the callee of an initializer call names the type. */
typedef enum TcDeclRefKind {
    TC_REF_NONE = 0,
    TC_REF_VAR,                /* global, local or parameter */
    TC_REF_FUNC,
    TC_REF_TYPE,
    TC_REF_MODULE,
    TC_REF_PROPERTY,
    TC_REF_METHOD,
    TC_REF_INIT,
    TC_REF_CASE,
    TC_REF_SUBSCRIPT,
    TC_REF_TUPLE_ELEMENT,
    TC_REF_OPERATOR,
    TC_REF_SELF,               /* self, super, or .self */
} TcDeclRefKind;

typedef enum TcDeclOrigin {
    TC_ORIGIN_NONE = 0,
    TC_ORIGIN_SOURCE,          /* `declaration`, or `binding` for a parameter or pattern */
    TC_ORIGIN_SDK1,            /* `library` is an SdkMember or SdkFunc */
    TC_ORIGIN_SDK,             /* `library` is an SdkV2Member or SdkV2Func */
    TC_ORIGIN_OBJC_PROPERTY,   /* `library` is an SdkV2ObjcProp */
    TC_ORIGIN_OBJC_METHOD,     /* `library` is an SdkV2ObjcSel */
    TC_ORIGIN_MODULE,          /* from a .rapidmod file */
    TC_ORIGIN_BUILTIN,         /* known to the checker by name only */
    TC_ORIGIN_IMAGE,           /* `declaration` is a tree of the SDK image: sdk_decl_of_ast has its id */
} TcDeclOrigin;

typedef enum TcMemberBase {
    TC_BASE_NONE = 0,          /* a global, a local or not known */
    TC_BASE_EXPR,              /* the written base */
    TC_BASE_SELF,
    TC_BASE_TYPE,              /* a type, written or implied: static member, init, case, `.member` */
    TC_BASE_SUPER,
    TC_BASE_MODULE,
} TcMemberBase;

/* How one expression uses the declaration it refers to. */
typedef struct TcMemberUse {
    TcMemberBase base;
    TcType *type;              /* in which the member was found, after `?.` and use of a T! */
    bool unbound;              /* `Type.method`: a function that takes self first */
    bool substitutions_known;
    /* For the generic parameters of the owner, then of the declaration. The only parameter of a
     * protocol is Self. */
    const TcGenericBinding *substitutions;
    uint32_t substitution_count;
    uint32_t owner_substitution_count;
} TcMemberUse;

typedef struct TcDeclRef {
    TcDeclRefKind kind;
    TcDeclOrigin origin;
    const AstDecl *declaration;
    const void *library;       /* borrowed from the table given by `origin` */
    const void *binding;       /* equal for all uses of one variable */
    StrView name;
    StrView owner_module;      /* the type that declares a member */
    StrView owner_name;
    uint32_t index;            /* tuple element */
    uint32_t owner_type;       /* number of that type in the checker, plus 1; 0 if there is none */
    uint32_t generic_count;    /* generic parameters of the declaration itself */
    bool is_static;
    bool is_mutating;
    bool is_throws;
    bool is_async;
    /* The storage has a setter or is a variable. The library table does not name every read-only
     * property, so for those this means only that nothing speaks against it. */
    bool is_settable;
    /* A bare name of a member stands for self.name. In a static context self is a metatype. */
    bool implicit_self;
    TcType *self_type;         /* with implicit_self */

    /* The rest is filled in by tc_find_facts. */
    TcMemberUse use;
} TcDeclRef;

const TcDeclRef *tc_expr_decl(const TcContext *ctx, const AstExpr *expr);
TcGenPlace tc_gen_place(const TcContext *ctx, const TcType *ty);
/* The declaration of type number `index` (`type_def_idx`, or `owner_type` less 1), if a function or closure declares it or
 * a type around it; else NULL. Such types may have the same name. */
const AstDecl *tc_type_in_body(const TcContext *ctx, uint32_t index);
/* Whether the arguments of a type are the parameters that its own declaration has. */
bool tc_has_own_params(const TcContext *ctx, const TcType *ty);
/* The parts of P & Q, a class first. Sets *count to 0 for any other type. */
const TcType *const *tc_composition_parts(const TcContext *ctx, const TcType *ty, uint32_t *count);

/* What component `component` of a key path refers to, and the type of the
 * value there. After `?` that is the unwrapped type; only the key path as a
 * whole is optional again. A component that names a type has a TC_REF_TYPE.
 * `?` and `!` have no declaration. NULL when the path was not understood. */
typedef struct TcKeyPathComponent {
    TcDeclRef decl;
    TcType *type;
    const AstExpr *made;            /* the subscript without a base, for a member found by subscript(dynamicMember:) */
} TcKeyPathComponent;

const TcKeyPathComponent *tc_keypath_component_decl(const TcContext *ctx, const AstExpr *expr, uint32_t component);

/* What happens at a call, an operator, a subscript or the read of a property
 * or variable besides its value. An answer is unknown when the declaration
 * is, or when its library description does not say. */
typedef enum TcEffect {
    TC_EFFECT_NO = 0,
    TC_EFFECT_YES,
    TC_EFFECT_UNKNOWN,
} TcEffect;

typedef struct TcIsolation {
    TcIsolationKind kind;
    TcType *actor;
    bool is_preconcurrency;    /* declared before concurrency, so breaking it is a warning */
    bool is_nonisolated;       /* NONE because that is written, not for lack of an isolation */
    bool is_default;           /* nothing is written: the main actor is the default of the module */
} TcIsolation;

typedef struct TcCallEffects {
    TcEffect is_async;         /* declared async */
    TcEffect is_throws;
    TcType *error_type;        /* NULL if nothing is thrown or its type is not known */
    bool only_passes_on;       /* it throws only what a function given to it throws: */
    const AstExpr *const *given; /* these arguments */
    uint32_t given_count;
    bool by_default;           /* or one that it has for an argument that is left out */
    TcIsolation isolation;     /* of what is called */
    TcEffect leaves_actor;     /* the caller is isolated differently, so even a synchronous
                                * callee has to be awaited */
} TcCallEffects;

TcCallEffects tc_call_effects(const TcContext *ctx, const AstExpr *expr);

/* Computes the answers below and TcDeclRef.use for files that were checked. They cost a second
 * walk, so a caller that does not lower the program does not pay for them. */
void tc_find_facts(TcContext *ctx, const SourceFile *const *files, size_t count);

/* What a place does with the storage that an expression names. Changing a part of a value changes
 * the whole, so the bases of a MODIFY are MODIFY too, up to the first reference. */
typedef enum TcAccess {
    TC_ACCESS_NONE = 0,        /* no storage, or not known */
    TC_ACCESS_READ,
    TC_ACCESS_WRITE,           /* replaced; the old value is not looked at */
    TC_ACCESS_MODIFY,          /* changed in place: `+=`, `&x`, a mutating member */
    TC_ACCESS_PART,            /* only a stored part of it is read */
} TcAccess;

/* What runs for that access. Whether a class member is reached through its class table is a
 * question about the declaration and not answered here. */
typedef enum TcAccessor {
    TC_ACCESSOR_UNKNOWN = 0,
    TC_ACCESSOR_STORED,        /* nothing: the memory itself */
    TC_ACCESSOR_OBSERVED,      /* the memory, with willSet and didSet around it */
    TC_ACCESSOR_GET,
    TC_ACCESSOR_SET,
    TC_ACCESSOR_GET_SET,       /* a change made to a temporary */
    TC_ACCESSOR_READ,          /* the _read coroutine */
    TC_ACCESSOR_MODIFY,        /* the _modify coroutine */
    TC_ACCESSOR_LAZY,          /* the value is computed if this is the first use */
    TC_ACCESSOR_WRAPPER,       /* wrappedValue of the property wrapper */
} TcAccessor;

typedef struct TcStorageUse {
    TcAccess access;
    TcAccessor accessor;
    TcAccess base;             /* what this does to the base, also to an implicit self */
    /* Initializers, deinitializers and a property's own accessors mean the memory by self.name:
     * no overriding, no observers. */
    bool direct;
    bool lvalue_known;
    bool is_lvalue;            /* the storage could be changed here */
} TcStorageUse;

TcStorageUse tc_expr_storage(const TcContext *ctx, const AstExpr *expr);

/* The type that the place of an expression wants. Parentheses, `try` and `await` pass it on, and
 * the value is converted once, outside of them. A place that takes anything wants the type that
 * the expression has. NULL if not known. */
TcType *tc_expr_wanted_type(const TcContext *ctx, const AstExpr *expr);

typedef struct TcImplicitUse {
    bool forces_optional;      /* a T! is used as a T */
    bool converts_number;      /* between CGFloat and Double, perhaps inside an optional */
} TcImplicitUse;

TcImplicitUse tc_expr_implicit_use(const TcContext *ctx, const AstExpr *expr);

/* How a literal becomes a value of `type`. A type that the checker knows as a primitive takes the
 * literal itself: `raw_type` is then `type`, and `initializer` is NULL. */
typedef struct TcLiteral {
    TcType *type;
    TcType *raw_type;          /* of the parameter of `initializer`; NULL if not known */
    const char *protocol;      /* ExpressibleBy... */
    const TcDeclRef *initializer;
} TcLiteral;

bool tc_literal(TcContext *ctx, const AstExpr *expr, TcLiteral *out);

typedef struct TcForIn {
    TcType *sequence_type;
    TcType *iterator_type;     /* NULL if not known, like the declarations */
    TcType *element_type;      /* before conversion to a type written on the pattern */
    const TcDeclRef *make_iterator;
    const TcDeclRef *next;
} TcForIn;

const TcForIn *tc_for_in(const TcContext *ctx, const AstStmt *stmt);
/* The enum case that a pattern names. */
const TcDeclRef *tc_pattern_case(const TcContext *ctx, const AstPattern *pattern);
/* The call `pattern ~= value` that compares an expression used as a pattern, if ~= was found by
 * overload resolution. The value is an identifier named $match. */
const AstExpr *tc_pattern_match(const TcContext *ctx, const AstExpr *pattern);
/* The expression for a pattern that looks like a case, `.name` or `T.name(1)`, but names a member of another kind; its comparison
 * is that of the expression. NULL: it is a case, or not known. */
const AstExpr *tc_pattern_value(const TcContext *ctx, const AstPattern *pattern);
/* What was checked in place of an interpolated string; the parts of the string stand in it. NULL: `why`, if it is not
 * NULL, gets the reason. For `x.name` and `x[i]` that are found by a subscript(dynamicMember:) it is that subscript,
 * `x[dynamicMember: \.name]`, around the same x. */
const AstExpr *tc_replaced(const TcContext *ctx, const AstExpr *expr, const char **why);

/* What was checked in place of a written body that has a result builder. */
typedef enum TcBodyState {
    TC_BODY_PLAIN = 0,             /* no builder */
    TC_BODY_RETURNS,               /* an explicit `return` turns the builder off */
    TC_BODY_BUILT,                 /* `body` and `count` are set */
    TC_BODY_REFUSED,               /* `why` is set */
} TcBodyState;

/* The original source node, shared even when a getter is synthesized or checked as a function. */
const void *tc_body_owner(const AstDecl *decl, const AstAccessor *accessor);
/* `owner` is the closure or the node returned by tc_body_owner for a body without statements. */
const void *tc_body_key(AstStmt *const *body, uint32_t count, const void *owner);
TcBodyState tc_built_body(const TcContext *ctx, const void *key, AstStmt *const **body, uint32_t *count, const char **why);

/* Expressions of a declaration without a type, or without the declaration that they should name. */
uint32_t tc_decl_gaps(TcContext *ctx, const AstDecl *decl, SrcLoc *first);

/* Uses whose type could not be determined. They are not errors. */
uint32_t tc_gap_count(const TcContext *ctx);
uint32_t tc_diag_count(const TcContext *ctx);
const TcDiag *tc_diag_at(const TcContext *ctx, uint32_t idx);
void tc_print_diags(const TcContext *ctx, FILE *out);

int tc_format_type(const TcContext *ctx, const TcType *ty, char *buf, size_t cap);
TcType *tc_resolve(const TcContext *ctx, TcType *ty);

/* Wave-12C append-only query API */
bool tc_type_conforms_to(TcContext *ctx, TcType *ty, const char *protocol_name);

/* Wave-21D append-only layout & stdlib mangling API */
typedef struct TcTypeLayout {
    uint32_t size;
    uint32_t align;
    uint32_t stride;
    uint32_t xi_count;
    bool     is_nontrivial;
    bool     is_signed_int;
    bool     is_unsigned_int;
    bool     is_closure;
    bool     is_optional_closure;
    bool     is_main_actor;
    bool     is_sendable;
    bool     is_escaping;
    bool     is_async;
    bool     is_throws;
    bool     resolved;
} TcTypeLayout;

bool tc_type_layout(TcContext *ctx, TcType *ty, TcTypeLayout *out);
bool tc_type_layout_from_name(TcContext *ctx, const char *type_name, TcTypeLayout *out);
bool tc_type_mangle_stdlib(const TcType *ty, char *buf, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_TYPECHECK_H */
