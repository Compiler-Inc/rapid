#ifndef RAPIDC_TYPECHECK_INTERNAL_H
#define RAPIDC_TYPECHECK_INTERNAL_H

/* Shared by the typecheck*.c files only. Everything else includes typecheck.h. */

#include "typecheck.h"
#include "lexer.h"
#include "parser.h"
#include "text_literal.h"
#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define TC_NO_INDEX UINT32_MAX

#define TC_MAX_OVERLOAD_CANDS 64u

#define TC_MAX_ARGS 32u

#define TC_MAX_GEN_PARAMS 16u

typedef struct TcTypeVar {
    TcType *type;                  /* the variable itself */
    TcType *bound;
    uint64_t int_lit_abs;
    uint16_t tuple_arity;          /* nonzero if a closure destructured this type variable into N elements */
    const AstType *constraint;
    const AstExpr *awaited;        /* an argument that is read with this type once a closure has decided it: `.one` */
    TcLitKind lit_kind : 8;
    bool from_literal;
    bool has_int_lit;
    bool int_lit_neg;
    bool int_lit_overflow;
    bool open;                     /* requirements missing from the library table */
    bool bound_in_trial;           /* the binding ends with the current trial */
    bool undecided;                /* the type of a property whose initial value decides it */
    bool one_scalar;               /* a text literal of one Unicode scalar */
    bool one_cluster;              /* a text literal that can be one character */
    bool pointer_to_raw;           /* pointee of a typed pointer converted to a raw pointer */
} TcTypeVar;

typedef struct TcTrailEntry {
    uint32_t var_id;
    TcTypeVar previous;
} TcTrailEntry;

typedef struct TcGenParamInfo {
    StrView name;
    uint32_t id;
    const AstType *constraint;
    const AstType *written;        /* the `some P` of a parameter, which has no name */
    bool is_value;                 /* let N: Int */
    bool is_pack;
} TcGenParamInfo;

typedef struct TcSigBounds {
    TcGenParamInfo *params;
    uint32_t count;
} TcSigBounds;

typedef struct TcFuncParamInfo {
    StrView label;
    StrView internal_name;
    TcType *type;
    bool has_default;
    bool is_inout;
    bool is_variadic;
    bool is_sdk_optional_default; /* RSWK1 lacks explicit default flags */
    TcParamFacts facts;
    const AstAttrList *attrs;     /* of a source parameter, which may name a result builder */
    TcType *builder;             /* looked up where the parameter was declared */
} TcFuncParamInfo;

typedef enum TcMemberKind {
    TC_MEM_VAR = 0,
    TC_MEM_LET,
    TC_MEM_FUNC,
    TC_MEM_INIT,
    TC_MEM_CASE,
    TC_MEM_SUBSCRIPT,
} TcMemberKind;

/* One of several `subscript(dynamicMember:)` through which the member written at `loc` can be found. */
typedef struct TcDynamicChoice {
    const void *subscript;          /* its declaration, or that of the library */
    SrcLoc loc;
    unsigned depth;                 /* in how many other such lookups it was found */
    const struct TcDynamicChoice *next;
} TcDynamicChoice;

typedef struct TcMemberDef {
    const AstWhereClause *extension_where;
    const AstWhereClause *conformance_where;
    StrView name;
    TcMemberKind kind;
    TcType *type;                  /* for var/let/case(no payload) */
    TcFuncParamInfo *params;       /* for func/init/case(payload)/subscript */
    uint32_t param_count;
    TcType *ret_type;              /* for func/init/subscript/case */
    TcGenParamInfo *gen_params;
    uint32_t gen_param_count;
    bool is_static;
    bool is_mutating;
    bool is_mutable;               /* true for var with setter or stored var */
    bool setter_unknown;           /* the library table does not describe the setter */
    bool is_disfavored;
    bool from_pack;                /* the parameters are the elements of a parameter pack */
    bool is_failable_init;
    bool is_forced_init;           /* `init!`, which is failable too */
    bool is_throws;
    bool is_async;
    bool is_from_sdk;
    bool is_objc;
    bool is_from_rmod;
    bool may_be_property;          /* a module file does not tell which it is */
    bool is_protocol_default;
    bool is_computed;
    bool has_init_expr;
    bool init_checked;
    const AstDecl *ast_decl;       /* optional */
    uint32_t owner_type_idx;
    uint32_t file;                 /* source file index */
    TcDeclOrigin origin;           /* of `library`, for a member read from a table */
    const void *library;
    struct TcWrapping *wrapping;   /* of a property declared with wrappers */
    TcType *thrown;                /* E in throws(E) of a member without a declaration */
    bool is_rethrows;
    bool is_file_only;             /* for this file alone, which its own modifiers do not say */
    bool needs_testable;           /* internal to another module: see typecheck_visible.c */
    bool unproven;                 /* through a conformance whose condition the table leaves out */
    bool not_known;                /* a declaration of the image that cannot be read in full */
    uint32_t image_id;             /* SdkDeclId, or 0 */
    const struct TcImageRules *rules; /* what a use must satisfy, for one of the image */
    /* The same requirement in another protocol, which has a setter: a place that is changed means it. */
    const struct TcMemberDef *settable_twin;
} TcMemberDef;

typedef enum TcNomKind {
    TC_NOM_STRUCT = 0,
    TC_NOM_CLASS,
    TC_NOM_ENUM,
    TC_NOM_PROTOCOL,
    TC_NOM_ACTOR,
    TC_NOM_TYPEALIAS,
} TcNomKind;

/* Associated declarations are scoped to the owner. A protocol requirement
 * has a symbolic type for signatures and can also provide a default. */
typedef struct TcAssociated {
    const AstDecl *decl;
    TcType *type;
    TcType *default_type;
    struct TcAssociated *next;
    const AstWhereClause *where;   /* of the extension that declares it */
    uint32_t owner;                /* the type that declares it */
    uint32_t file;                 /* of `decl` */
    uint32_t generic;              /* `typealias Table = Dictionary` names a type without its arguments: that type, plus 1 */
    TcType *generic_owner;         /* the specialized outer type for a partial alias like `Outer<A>.Inner` */
    bool in_extension;
    bool needs_testable;           /* see typecheck_visible.c */
    bool resolving;                /* the target is being resolved right now */
} TcAssociated;

/* Intern dependent members by generic ID. Their actual bindings are local
 * to each call's substitution environment. */
typedef struct TcProjection {
    uint32_t base_id;
    TcType *base;
    StrView member;
    TcType *type;
    struct TcProjection *next;
} TcProjection;

/* Where a generic parameter id was introduced. */
typedef struct TcGenSlot {
    uint8_t kind;                  /* TcGenPlaceKind */
    bool is_pack;
    uint16_t depth;
    uint32_t index;
    const TcProjection *projection;
    const TcAssociated *associated;
    StrView primary;               /* the name, if a library protocol lists it as Name<Primary> */
} TcGenSlot;

/* A conditional witness belongs to a specialization of the nominal type.
 * Keep it separate from inherited protocols until arguments are known. */
typedef struct TcConditionalConformance {
    StrView protocol;
    const AstWhereClause *where;
    struct TcConditionalConformance *next;
} TcConditionalConformance;

typedef struct TcTypeDef {
    StrView module;
    StrView name;
    TcNomKind kind;
    TcGenParamInfo *gen_params;
    uint32_t gen_param_count;
    StrView *inherits;             /* base class / protocols */
    uint32_t *inherit_tids;        /* resolved typedefs parallel to inherits, or NULL */
    uint32_t inherit_count;
    TcConditionalConformance *conditional;
    TcType *alias_target;          /* for TC_NOM_TYPEALIAS */
    TcAssociated *associated;
    TcType *raw_type;              /* for raw-valued enum */
    TcMemberDef *members;
    uint32_t member_count;
    uint32_t member_cap;
    struct TcMemberNames *member_names; /* see tc_next_member_named */
    TcType **parts;                /* of a composition P & Q, which `inherits` them too */
    uint32_t part_count;
    bool has_explicit_init;
    bool has_designated_init;      /* of a class, written in its body */
    bool overrides_init;           /* one of them overrides that of the superclass */
    bool is_builtin;
    bool is_from_sdk;
    bool is_from_rmod;
    uint8_t demands_actor;         /* of a protocol, kept by tc_is_actor_type: 0 not asked, else a TcEffect + 1 */
    bool generics_unknown;         /* the module file does not say whether the type is generic */
    bool bodies_checked;
    bool sdk_v2_is_c_struct;
    bool open_inits;               /* headers may declare initializers the table lacks */
    bool has_source_members;       /* a library type, or one of another module, that a source file extends */
    bool only_extended;            /* the library table has extensions of it, not the type itself */
    uint32_t sdk_type_idx;         /* UINT32_MAX if not RSWK1 */
    uint32_t sdk_v2_type_idx;      /* UINT32_MAX if not RSWK2 */
    uint32_t sdk_v2_objc_idx;      /* UINT32_MAX if not linked RSWK2 ObjC class */
    struct TcClosureMemo *closure; /* see tc_table_closure */
    bool sendable_asked;           /* tc_implicitly_sendable is looking at this type */
    uint32_t sdk_twin;             /* table entry for a builtin type, plus 1; UINT32_MAX if none */
    uint32_t outer_name_len;       /* length of the generic owner's name within a nested one */
    const AstDecl *ast_decl;
    uint32_t file;                 /* source file index */
    uint32_t next_named;           /* next type in the bucket of the last name component, plus 1 */
    uint32_t parent;               /* source type written inside another one: the outer type, plus 1 */
    uint32_t outer_gens;           /* leading generic parameters that belong to the outer type */
    uint32_t lexical;              /* type whose body declares this local type, plus 1 */
    const AstWhereClause *where_around; /* what that extension asks for */
    bool in_extension;             /* and that is inside an extension of the outer type */
    bool is_local;                 /* declared in a function body */
    bool bare_name;                /* nested in another module, which gives its last name only */
    bool members_hoisted;          /* a local type whose signatures are known */
    bool resolving;                /* the alias target is being resolved right now */
    bool superclass_read;
    TcType *superclass;            /* of a class here, with its arguments; see tc_superclass */
    uint32_t image_id;             /* SdkDeclId, or 0; read it with tc_image_id */
    bool image_sought;
    bool is_extended;              /* a library type with an extension in the program */
    bool needs_testable;           /* as in TcMemberDef */
    uint32_t library_inherits;     /* then: how many of `inherits` are not from the program */
} TcTypeDef;

/* What a type name means where it is written. An alias nested in a type
 * has no entry in the type table, so it is given by its target. */
typedef struct TcNameRef {
    uint32_t tid;                  /* TC_NO_INDEX for a nested alias */
    TcType *alias;
    const AstDecl *decl;           /* of the nested alias */
} TcNameRef;

/* The lookup context that a type sets up for the names inside it. */
typedef struct TcTypeScope {
    TcType *self;
    uint32_t owner;
    uint32_t gens;
    bool in_extension;
} TcTypeScope;

/* What a body may assume about type parameters, undone when it ends. */
typedef struct TcBodyScope {
    TcType *self;
    const AstType *bounds[64];
    const AstWhereClause *self_where;
    TcType *fixed_self;
    uint32_t gens, eqs, homes, assumed, owner;
    bool self_sendable, self_sendable_metatype, self_object;
    const struct TcImageRules *rules;
} TcBodyScope;

/* A bound written in a protocol names what that protocol names, with `self` as Self. */
typedef struct TcBoundHome {
    const AstType *bound;
    TcType *self;
    uint32_t param, proto;
} TcBoundHome;

/* A protocol whose requirements the current body already assumes of a parameter. */
typedef struct TcAssumed {
    uint32_t subject, proto, depth;
} TcAssumed;

/* `class Shelf: Store<Book>` sees the types nested in Store as those of Store<Book>. Returns that
 * superclass of the type around the current position for a type nested in it, or NULL. */
TcType *tc_inherited_owner(TcContext *ctx, uint32_t tid);

/* Whether an alias in a generic type exists only for one choice of its parameters, so that `Row.Table`
 * needs no arguments after Row. */
bool tc_alias_fixes_owner(const TcContext *ctx, uint32_t owner, StrView name);

/* Self with the protocols that the extension around the current position asks for, or NULL. */
TcType *tc_wide_self(TcContext *ctx);

#define TC_MAX_PRIMARY 8u

/* A module given by its files. They are numbered from TC_IMPORTED_FILES on. */
#define TC_IMPORTED_FILES (1u << 30)

typedef struct TcModule {
    TcSourceModule source;
    uint32_t first_file;
    StrView *imports;
    bool *exports;                 /* which of them the module hands on (`@_exported import`) */
    uint32_t import_count;
    bool direct;                   /* a file of this module imports it */
    bool same_package;
    bool shared_package;           /* shares its package name with another loaded module */
    bool tested;                   /* a file of the build imports it with @testable */
    bool ordered;
    uint8_t read;                  /* are its contents known: 0 not asked, 1 yes, 2 no */
} TcModule;

static inline bool tc_is_imported(uint32_t file) { return file >= TC_IMPORTED_FILES; }

typedef enum TcSymKind {
    TC_SYM_VAR = 0,
    TC_SYM_FUNC,
    TC_SYM_TYPE,
} TcSymKind;

/* How a variable that cannot be changed came to be so. */
typedef enum TcFixed { TC_FIXED_LET = 0, TC_FIXED_GET_ONLY, TC_FIXED_IMPLICIT, TC_FIXED_CAPTURE } TcFixed;

typedef struct TcSymbol {
    StrView name;
    TcSymKind kind;
    TcType *type;                  /* for var/type */
    bool is_mutable;               /* for var */
    TcFixed fixed;                  /* why it is not mutable */
    TcInitState init_state;         /* UNKNOWN if no delayed initialization */
    const void *init_owner;
    struct TcSymbol *init_prev;
    /* for func */
    TcFuncParamInfo *params;
    uint32_t param_count;
    TcType *ret_type;
    TcGenParamInfo *gen_params;
    uint32_t gen_param_count;
    bool is_throws;
    bool is_async;
    bool is_disfavored;
    bool is_from_sdk;
    bool is_from_rmod;
    bool is_never_return;
    bool is_wrapped;               /* local variable with a property wrapper */
    bool is_local;
    bool is_guard;                 /* bound by a guard condition: never visible to earlier local functions */
    const AstParam *param;         /* for a parameter of a function */
    const void *home;              /* the function or closure whose body declares it */
    SrcLoc loc;                    /* of a local bound by a pattern */
    const AstDecl *ast_decl;
    uint32_t file;                 /* of a global */
    bool needs_testable;           /* as in TcMemberDef */
    TcDeclOrigin origin;
    const void *library;
    bool not_known;                /* as in TcMemberDef, like the next two */
    uint32_t image_id;
    const struct TcImageRules *rules;
    /* for type */
    uint32_t type_def_idx;
    struct TcSymbol *next;         /* linked list in scope */
    struct TcSymbol *next_same_name; /* older one, in the global scope only */
} TcSymbol;

/* Only delayed bindings need flow storage. Branches save the entry
 * state for each active symbol separately from the merged exit state. */
typedef struct TcInitSlot {
    TcSymbol *symbol;
    TcInitState entry, exit;
    struct TcInitSlot *next;
} TcInitSlot;

typedef struct TcInitPath {
    TcInitSlot *slots;
    bool entered, arrived;
} TcInitPath;

/* What the body of a do statement throws. One concrete type narrows the
 * error seen by its catch clauses; anything else widens it. */
typedef struct TcThrown {
    TcType *type;
    uint32_t count;
    bool existential, unknown;
} TcThrown;

typedef struct TcInitFlow {
    const void *owner;
    TcSymbol *active;
    const AstExpr *target;
    TcInitPath *breaks, *continues, *throws, *fallthrough;
    struct TcInitLabel *labels;
    struct TcThrown *thrown;       /* errors leaving the innermost do body */
    TcType *throws_as;             /* E of the enclosing throws(E), the context of a throw */
    bool dead;
} TcInitFlow;

typedef struct TcScope {
    TcSymbol *syms;
    struct TcScope *parent;
    uint32_t system;               /* the least that `#available` or the declaration promises here; 0: nothing */
    uint32_t otherwise;            /* what `#unavailable` promises where the conditions of this scope fail */
    bool is_later;                 /* spliced block scope for forward local vars: only non-guard TC_SYM_VAR */
} TcScope;

/* A declaration that not every system has which the program is for, and what it covers of its file. */
typedef struct TcNewer {
    const AstDecl *decl;
    uint32_t file, from, to;
    uint32_t system;
} TcNewer;

typedef struct TcSubstPair {
    uint32_t gen_id;
    TcType *replacement;
} TcSubstPair;

#define TC_MAX_SUBSTITUTIONS 64u

typedef struct TcSubst {
    TcSubstPair pairs[TC_MAX_SUBSTITUTIONS];
    uint32_t count;
    TcType *self_type;
    uint64_t *requested; /* dependent members read by this candidate */
    uint64_t opened;     /* pairs that stand for the type inside a box, not for `any P` itself */
    uint64_t equated;    /* pairs fixed by an explicit same-type requirement */
    bool keeps_members;  /* `self_type` is a member of Self: the members keep their names */
} TcSubst;

typedef struct TcExprMapSlot {
    TcCallResolution *call;
    const TcDeclRef *decl;
    const TcDeclRef *family;       /* of a call without `decl`: one of the overloads that it can mean,
                                      which all have this owner and name */
    const AstExpr *key;
    TcType *val;
    TcType *implicit_base;
    TcType *wanted;                /* see tc_expr_wanted_type */
    const AstExpr *match;          /* see tc_pattern_match */
    const AstExpr *replaced;       /* see tc_replaced */
    const char *replaced_why;
    TcInitState init_state;
    TcKeyPathComponent *components;   /* of a key path, one for each in the tree */
    const TcCallEffects *effects;  /* NULL if there are none */
    TcStorageUse use;
    bool use_unknown;              /* the walk could not tell how the storage is used */
    TcImplicitUse implicit;
} TcExprMapSlot;

#define TC_EXPR_BLOCK 1024u

/* Where the record of an expression is, plus 1, and a part of the hash to skip the others. */
typedef struct TcExprIndex {
    uint32_t record, tag;
} TcExprIndex;

typedef struct TcPatternSlot {
    const AstPattern *key;
    TcType *type;
    const TcDeclRef *decl;         /* the case that it names */
    const TcForIn *for_in;         /* the loop whose elements it takes */
    const AstExpr *value;          /* see tc_pattern_value */
} TcPatternSlot;

typedef struct TcDiagVec {
    TcDiag *items;
    uint32_t count;
    uint32_t cap;
} TcDiagVec;

/* How the only trailing closure of a call finds its parameter. */
typedef enum TcScan {
    TC_SCAN_UNDECIDED = 0,
    TC_SCAN_FORWARD,
    TC_SCAN_BACKWARD,
    TC_SCAN_OPEN                   /* both ways lead to a parameter, not the same one */
} TcScan;

/* In `same(count, { $0 == $1 }, 3)` the operator wants an Optional of $1, whose type U only a literal decides. Measured: U is
 * then that Optional, for every kind of literal, unless something else in the closure does not take one. */
typedef struct TcLift {
    uint32_t gen_id;               /* U; 0 for none */
    const AstExpr *closure;
    uint32_t param;                /* which parameter of the closure is a U, or a function that gives one */
    bool called;
    TcType *want;                  /* what an operator wanted of it */
} TcLift;

typedef struct TcSpecCand {
    const AstDecl *declaration;
    const AstWhereClause *extension_where;
    const AstWhereClause *conformance_where;
    const char *debug_name;
    TcFuncParamInfo *params;
    uint32_t param_count;
    TcType *ret_type;
    TcGenParamInfo *gen_params;
    uint32_t gen_param_count;
    TcType *self_type;             /* owner type for instance/static methods */
    TcType **owner_type_args;
    uint32_t owner_type_arg_count;
    TcGenParamInfo *owner_gen_params;
    uint32_t owner_gen_param_count;
    bool is_disfavored;
    bool may_be_missing;           /* newer than the system that the place is sure to have */
    bool is_generic;
    bool is_mutating;
    bool is_value_owner;
    bool is_throws;
    bool is_never_return;
    bool is_from_sdk;
    bool is_objc;
    bool is_enum_case;
    bool is_member;
    bool is_init;
    bool is_failable_init;
    bool is_forced_init;           /* `init!`, which is failable too */
    SrcLoc failed_at; /* the argument that did not convert */
    bool is_value;                 /* a call of a value of function type */
    bool keep_open;                /* parameters without a value may stay uninferred */
    uint32_t owner_type_idx;
    TcDeclRef ref;                 /* what a committed call refers to */
    uint32_t declared_in;          /* index + 1 of the type that declares a member */
    uint32_t ext_file;             /* index + 1 of the file that declares an extension where-clause */
    uint32_t image_id;             /* of a member or function of the image */
    uint32_t default_protocol;     /* declaring protocol index + 1, zero for a direct member */
    uint32_t requirement_of;       /* the same for a requirement */
    bool headers_add_more;         /* headers declare further functions of this name */
    /* filled during trial */
    bool constrained;
    struct TcRequirement *demands; /* what its where clauses and bounds ask of this use, declared types */
    uint32_t demand_count;
    uint64_t equated;              /* own parameters that a where clause says are the same as another type */
    bool saw_unknown;              /* an argument or result had no known type */
    bool unproven;                 /* its owner may not have it; see TcMemberDef */
    bool beyond_table;             /* the table may miss the overload for the refused argument */
    bool needs_default;            /* leaves out one that is not optional either */
    bool guessed;                  /* leaves out a parameter that may have no default */
    uint32_t accepted;             /* arguments accepted before a failure */
    uint32_t omitted;              /* parameters left to their defaults, and variadic ones */
    uint32_t inner_omitted;        /* defaults skipped inside inner calls (e.g. implicit members) */
    uint32_t missing;              /* types that should be Sendable */
    uint32_t proto_defaults;       /* protocol-extension choices made while checking arguments */
    uint32_t lost_sendable;        /* functions given for one that is @Sendable, and are not */
    const uint32_t *mapping;       /* the parameter of each argument */
    bool keep_going;               /* check every argument even after one does not fit */
    bool fits;                     /* accepted by the last trial */
    bool open_constructor;         /* a receiver argument still needs context from a later member */
    bool is_useless;               /* what follows the call cannot be done with its result */
    bool is_wanted;                /* the context has a type for the result */
    bool is_exact;                 /* a library signature with nothing left out */
    bool is_ranked;                /* one of several: the trial keeps what it bound */
    bool constructs;               /* T(x), not T.init(x) */
    bool result_clashes;           /* an argument has other associated types than the type wanted for the result says */
    bool late_result;              /* so the result is converted after the arguments have been read */
    bool result_waits;             /* the arguments are read before the class that the place wants */
    bool early_result;             /* they fit only after it */
    const TcType *place_of;        /* the type of the place for which one of the two was decided, see settle_place */
    bool by_price;                 /* the place was taken because it costs less */
    TcType **joined;               /* of each generic parameter: what its arguments have in common, or NULL; see typecheck_join.c */
    TcType *subscript_hint;        /* sibling type to retry an overloaded subscript argument with */
    uint32_t subscript_retry_arg;  /* index + 1 of that argument (0 = none) */
    uint32_t iuo_retry_arg;        /* index + 1 of an IUO argument to retry unwrapped (0 = none) */
    uint32_t iuo_arg;              /* index + 1 of an IUO that shares a parameter with a closure */
    bool use_iuo_payload;          /* the closure only fits when that argument is unwrapped */
    bool lists_clash;              /* the elements of list literals would need a common type that is not looked for */
    int32_t cost;
    TcType *inst_ret;
    TcType **bound_owner;          /* the arguments of the owner after the trial, NULL where open */
    TcType **bound_params;         /* the same for the parameters of T(x) */
    const char *fail_reason;
    const char *fail_detail;
    bool is_async;
    bool is_rethrows;
    TcType *thrown;                /* E in throws(E) of a callee without a declaration */
    const TcType *callee;          /* the function value being called */
    bool not_known;                /* as in TcMemberDef */
    TcScan scan;
    bool second_choice;            /* the trailing closure did not fit where a scan from behind puts it */
    bool rules_open;               /* it fits, but whether `rules` hold is not known */
    uint32_t lifted_id;            /* the generic parameter that is `lifted`, see TcLift */
    TcType *lifted;
    const struct TcOpenPacks *packs; /* params and gen_params have one for each element of a pack */
    bool from_pack;                /* as in TcMemberDef */
    const struct TcImageRules *rules;
} TcSpecCand;

typedef struct TcDeferredLit {
    uint32_t var_id;
    uint32_t file;
    SrcLoc loc;
    const AstExpr *tree;           /* operators on literals that wait for the type too */
    const AstExpr *string;         /* no literal: a string with a value whose type was open, */
    TcType *type;                  /* its own type */
    struct TcScope *scope;         /* and the names it can use; NULL: done */
    TcType *self_type;             /* implicit member lookups belong to the original body */
    uint32_t owner;
} TcDeferredLit;

typedef struct TcDeferredHashable {
    TcType *type;
    SrcLoc loc;
    const char *role; /* e.g. "dictionary key" or "set element" */
    uint32_t file;
} TcDeferredHashable;

/* Rules of a call that ask for what the rest of its chain says: Failure: Error in Empty().erased(). */
typedef struct TcLeftRules {
    const struct TcImageRules *rules;
    TcSubst *sub;
    const AstExpr *call;
    uint32_t file;
} TcLeftRules;

typedef struct TcPendingRModFunc {
    StrView mod_name;
    StrView owner_mod;
    StrView owner_name;
    StrView member_name;
    const RMod *rmod;
    const RModFunc *func;
} TcPendingRModFunc;

typedef struct TcPendingRModConst {
    StrView mod_name;
    StrView owner_mod;
    StrView owner_name;
    StrView member_name;
    const RMod *rmod;
    const RModConst *cnst;
} TcPendingRModConst;

/* A method whose `throws(E)` is being read to find an associated type. */
typedef struct TcThrownWitness {
    const struct TcThrownWitness *outer;
    const AstDecl *decl;
} TcThrownWitness;

/* What the parameter says about a closure beyond its function type. */
typedef struct TcClosureUse {
    TcType *builder;               /* result builder that transforms the body */
    bool unlisted;                 /* there is no declaration that could state one */
    bool is_argument;              /* or is assigned: throws(E) of the context says nothing */
} TcClosureUse;

/* The call whose argument is checked. What the callee demands of an open parameter tells the members
 * of a name like `.percent` apart, and says of what a list or a call in the argument is made. */
typedef struct TcOuterCall {
    const struct TcImageRules *rules;
    const struct TcRequirement *requirements;
    uint32_t requirement_count;
    struct TcSubst *sub;
    TcType *param;                 /* open, and the argument starts with a member of it; else NULL */
    TcType *member_of;             /* the type that the member is looked up in */
    bool chain;                    /* more follows on the member: `.circle.inset(by: 2)` */
    bool any_base;                 /* no member there is has a type that the parameter can take, the end of the chain may */
    bool path;                     /* the argument is a key path */
    const struct TcSpecCand *cand; /* the enclosing call candidate while checking `arg` */
    const AstExpr *arg;            /* the argument expression being checked */
    uint32_t param_idx;            /* parameter index of `arg` in `cand` */
    struct TcOuterCall *next;
} TcOuterCall;

typedef struct TcPendingExtension {
    const RMod *module;
    const RMod2Extension *ext;
    struct TcPendingExtension *next;
} TcPendingExtension;

typedef struct TcNameSlot {
    StrView name;
    bool used;
    TcSymbol *newest_symbol;
} TcNameSlot;

typedef struct TcNameIndex {
    TcNameSlot *slots;
    uint32_t cap, count;
} TcNameIndex;

typedef enum TcTableKind { TC_TABLE_SDK1, TC_TABLE_SDK, TC_TABLE_OBJC, TC_TABLE_COUNT } TcTableKind;

typedef struct TcEntryIndex {
    uint32_t *types;               /* type index + 1, by table entry */
    uint32_t cap;
} TcEntryIndex;

typedef struct TcIndexes {
    TcNameIndex symbols;
    uint64_t symbol_lengths[64];   /* possible lengths by first byte, both modulo 64 */
    const TcSymbol *newest;        /* newest global symbol indexed so far */
    TcEntryIndex entries[TC_TABLE_COUNT];
    uint64_t *misses;              /* names that the library tables do not have */
    uint32_t miss_cap, miss_count;
    TcType **types;                /* equal types share one object */
    uint32_t type_cap, type_count;
    struct TcReadMember **members; /* library members read so far */
    uint32_t member_cap, member_count;
    const TcOpaque **opaque_bases; /* interned `(base, member)` opaque projections */
    uint32_t opaque_base_cap, opaque_base_count;
    const TcOpaque **opaque_args;  /* interned `(place, args[])` opaque instantiations */
    uint32_t opaque_arg_cap, opaque_arg_count;
} TcIndexes;

/* The operands of an operator are checked before its overloads are tried.
 * Trying each overload on them again would double the work at every level
 * of `a + b + c + ...`. */
typedef struct TcSettled {
    const AstExpr *expr[2];
    TcType *type[2];
} TcSettled;

/* Arguments whose type no parameter can change, checked once for all the
 * overloads that are tried. A NULL type marks one with an error. */
typedef struct TcTriedArgs {
    const AstCallArg *args;
    uint32_t arg_count;
    uint8_t *passes;               /* known argument order for this call, zero if still contextual */
    const AstExpr **expr;
    TcType **type;
    uint32_t count;
} TcTriedArgs;

/* Statements that only some bodies have, see typecheck_accessor.c. */
typedef struct TcBodyWords {
    TcType *yields;                /* what a coroutine accessor yields, NULL elsewhere */
    bool yields_place;             /* `yield &x` */
    bool returns_place;            /* `return &x` in a mutate accessor */
    bool discards;                 /* a consuming method of a value: `discard self` */
    bool local_actor;              /* an isolated instance method can use the local entry on self */
    TcType *builder;               /* of the getter of a subscript, by its own attributes or a requirement */
} TcBodyWords;

/* A type is available for member lookup even where there is no implicit self parameter.
 * Closures and local functions inherit that restriction. A local type has its own members. */
typedef struct TcInitialValue {
    enum { TC_INITIAL_NONE, TC_INITIAL_PROPERTY, TC_INITIAL_DEFAULT, TC_INITIAL_LOCAL_DEFAULT } kind;
    uint32_t owner;
    const AstExpr *closure;       /* the outermost closure that would have to capture dynamic Self */
} TcInitialValue;

/* See typecheck_once.c. */
typedef struct TcOnceEntry { uint8_t state, answer; uint32_t level, round; } TcOnceEntry;
typedef struct TcOnce {
    TcOnceEntry *items;            /* by key */
    uint32_t cap, *maybe, maybe_count, maybe_cap, level, leans_on, round;
} TcOnce;

struct TcContext {
    Arena arena;
    struct TcImage *image;         /* what was read from opts.image */
    bool members_entered;            /* of the module being read; before that only headers */
    TcOnce sendable;               /* by type entry, see typecheck_sendable.c */
    struct TcImageFacts *image_facts; /* protocols and conformances there */
    struct TcImageLookup *image_lookup; /* members found by name */
    Arena scratch;                 /* work space of the expressions being checked */
    TcIndexes *indexes;
    TcOptions opts;
    uint32_t cur_file;             /* source file being checked */

    /* type variables & trail */
    TcTypeVar *tvars;
    uint32_t tvar_count;
    uint32_t tvar_cap;
    uint32_t tvar_made;            /* those from tvar_count on belonged to trials and are free */
    uint32_t tvar_kept;            /* those below it can be part of a result */

    TcTrailEntry *trail;
    uint32_t trail_count;
    uint32_t trail_cap;

    TcDeferredLit *deferred_lits;
    uint32_t deferred_count;
    uint32_t deferred_cap;

    /* unique generic param id generator */
    uint32_t next_gen_id;
    TcGenSlot *gen_slots;          /* by generic parameter id */
    uint32_t gen_slot_cap;
    TcProjection *projections[4096];
    uint32_t *extended_protocols;  /* protocols of libraries with extensions in this module */
    uint32_t extended_count, extended_cap;
    bool self_sendable;            /* the body is in an extension where Self: Sendable */
    bool self_sendable_metatype;   /* the body is in an extension where Self: SendableMetatype */
    bool self_object;              /* the extension or the member says that Self is a class */
    TcType *fixed_self;            /* what an extension of a protocol says that Self is */

    /* imports */
    StrView *imports;
    uint32_t import_count;
    uint32_t import_cap;
    uint32_t import_set;           /* whose imports these are: a module of `modules`, plus 1; 0: this one */

    /* other modules of the build */
    TcModule *modules;
    uint32_t module_count, module_cap;
    const SourceFile *const *own_files;
    struct TcFileView *views;      /* see typecheck_visible.c */
    size_t own_file_count;
    const TcModule *reading;       /* the one whose declarations are being entered */
    uint64_t reading_access;       /* modifiers of the extension whose members are being entered */
    struct TcSpi *spi;             /* typecheck_spi.c; NULL: no module has any */
    StrView *own_type_names;       /* a hash set */
    uint32_t own_type_name_cap;

    /* loaded RMOD1 modules */
    const RMod **rmods;
    bool *rmod_shells_done;
    bool *rmod_loaded;
    uint32_t rmod_count;
    uint32_t rmod_cap;
    TcPendingRModFunc *pending_rmod_funcs;
    uint32_t pending_rmod_func_count;
    uint32_t pending_rmod_func_cap;
    TcPendingRModConst *pending_rmod_consts;
    uint32_t pending_rmod_const_count;
    uint32_t pending_rmod_const_cap;
    TcPendingExtension *pending_extensions;
    StrView rmod_type_module;
    bool source_names;             /* the type text being read is from this module */
    TcType *sdk_self;              /* receiver of the library member being read */
    const SdkV2Member *table_member; /* that member, and the `some` types seen in it */
    uint32_t table_opaques;
    const AstDecl *typed_decl;     /* the declaration whose type is being read, or NULL */
    uint32_t conformance_depth;

    /* deferred Hashable checks (for Set<T> / Dictionary<K, V>) */
    TcDeferredHashable *deferred_hashable;
    uint32_t deferred_hashable_count;
    uint32_t deferred_hashable_cap;
    TcLeftRules *left_rules;       /* see tc_leave_rules */
    uint32_t left_rule_count, left_rule_cap;
    bool pass2_active;

    /* nominal type table */
    TcTypeDef *typedefs;
    uint32_t typedef_count;
    uint32_t typedef_cap;
    uint32_t *type_buckets;        /* first type by last name component, plus 1 */
    uint32_t type_bucket_count;    /* grows with the types */
    uint32_t type_epoch;           /* changes with the types, what they inherit and the imports */
    uint32_t resolving_names;      /* nested aliases whose target is being resolved right now */
    struct TcNameMemo *name_memo;
    struct TcFoundType *found_types;  /* see tc_find_typedef_idx */
    bool open_type_args;           /* omitted generic arguments are inferred, not missing */

    /* global & lexical scopes */
    TcScope global_scope;
    TcScope *cur_scope;
    const TcScope *type_scope;     /* where the local type stands whose members are checked, whose own names come first */
    const AstExpr *applied_path;   /* the literal in x[keyPath: \.a], which nothing asks to be a mere KeyPath */

    /* current function/type context */
    TcType *cur_ret_type;
    TcType *cur_self_type;
    uint32_t cur_owner_idx;
    TcInitialValue initial;
    struct TcLaterBlock *later_blocks;  /* enclosing statement blocks that may still declare ordinary local vars */
    TcBodyWords words;
    bool in_mutating;
    bool in_init;
    bool cur_is_throws;
    bool in_closure;
    const AstExpr *whole_value;    /* the initial value being checked, when nothing gives it a type */
    bool in_await;                 /* inside `await`, where an async overload is meant */
    bool in_void_single_expr;      /* single-expression body of a `() -> Void` closure */
    const AstExpr *optional_try;   /* the `try?` whose member is being called, and whether the */
    bool optional_twice;           /* call needs it to be T?? where the operand is a T? */
    TcInitFlow init_flow;
    const AstExpr *assigned;       /* the assignment whose left side is being checked */
    bool closure_has_return;
    bool closure_ret_check_err;
    const AstExpr *member_call;    /* if this use is a call */
    const AstExpr *member_of;      /* `(a + b).f` or `f()[i]` whose base is being checked, or NULL */
    bool member_of_needs_opt;      /* `f().m?.n`: `m` is uncalled and must yield an optional value */
    const AstExpr *receiver;       /* the list literal or T(x) before `.f(x)` that `receiver_type` is meant for */
    TcType *receiver_type;         /* NULL: the literal has the type that it has alone */
    const AstExpr *inner_call;     /* the call f?() that a chain goes on after: what it gives is not lifted yet */
    bool receiver_given;           /* the receiver is not looked at, it is a `receiver_type` */
    const AstExpr *asked_member;   /* `x.f` of the call x.f?() or x.f!() being checked, for an optional requirement f */
    const AstExpr *forced_member;  /* `.a` in `.a.b!`: looked up in the type that is wanted, not in the optional one */
    TcType *called_result;         /* what the context wants of the closure that is called where it is written */

    /* ambient generic params in scope */
    TcGenParamInfo active_gens[64];
    uint32_t active_gen_count;
    TcSigBounds signature_bounds;   /* parameters whose bounds the current signature can imply */

    /* body same-type / projection bounds from active function where-clauses */
    TcSubstPair body_eqs[32];
    TcBoundHome bound_homes[64];
    TcAssumed assumed[64];
    uint32_t bound_home_count, assumed_count;
    uint32_t body_eq_count;
    bool subtype_only;             /* conversions that only a call makes do not count: T to T? */
    TcNewer *newer;                /* typecheck_available.c */
    uint32_t newer_count, newer_cap;
    uint32_t inside_decl;          /* the declaration of the image whose body is checked, or 0 */
    bool rank_unknown;             /* the last comparison of overloads needs a rule that is not known */
    const AstWhereClause *cur_ext_where;
    const AstWhereClause *self_where; /* what the extension around the current position asks of Self */
    const struct TcOpenComposition *open_compositions;    /* being resolved: an alias in one can lead back to it */
    bool in_extension;             /* the current position is in an extension of its owner */
    const struct TcImageRules *body_rules; /* of the library declaration whose body is checked: they hold in it */
    TcType *applied;               /* the open type of a call whose result is called in turn */
    bool in_implicit_chain_base;
    bool in_made_for;
    TcOuterCall *outer_call;       /* the innermost one, or NULL */
    struct TcLift *lift;           /* of the call that is tried, or NULL */
    struct TcCheckMemo *checks;    /* outcomes of recent checks */
    const AstDecl **skip_ht;
    uint32_t skip_mask;
    bool *file_bodies_checked;
    struct TcIsolationMap *flow_iso_map;
    uint32_t flow_iso_tds;
    struct TcClosureMemo *closure_checks; /* outcomes of recent silent closure checks */
    uint32_t open_reads;           /* uses of variables whose type a trial can still change */
    uint32_t closure_open_reads;   /* open_reads not already keyed by closure_env_hash */
    const TcScope *memo_scope;     /* innermost scope when entering active closure memo, or NULL */
    uint32_t memo_tvar_floor;      /* tvar_count + 1 of innermost active closure memo, or 0 */
    uint32_t undecided_reads;      /* reads of undecided properties that returned unknown */
    uint32_t known_property_types; /* how often the type of a property without annotation has been found */

    /* expression -> resolved type hash table */
    TcExprMapSlot **expr_blocks;   /* records of TC_EXPR_BLOCK expressions each; they never move */
    struct TcExprIndex *expr_index;
    const AstExpr *current_expr;
    uint32_t expr_index_cap;
    uint32_t expr_map_count;
    TcPatternSlot *patterns;
    uint32_t pattern_cap;
    uint32_t pattern_count;
    unsigned sequence_depth;
    unsigned dynamic_depth;        /* nested lookups through subscript(dynamicMember:) */
    const TcDynamicChoice *dynamic_skipped; /* what a member written at that place must not be found through */
    const TcDynamicChoice **dynamic_chosen; /* where to list each that was taken though others fitted. NULL: nobody asks */

    /* diagnostics & speculation */
    TcDiagVec diags;
    uint32_t error_count;
    uint32_t warning_count;
    bool silent;
    struct TcStaticHome *static_homes; /* the protocol that each shorthand member belongs to */
    const AstCallArg *init_args;    /* the call that initializers are collected for */
    uint32_t init_arg_count;
    bool guessing;                  /* checks arguments for one of several overloads that may be meant */
    bool explain;                  /* somebody hears why no overload fits */
    bool muted;                    /* a committed check whose errors prove nothing */
    bool chose_float;              /* the last call has another one of CGFloat and Double as its T than the place wants */
    bool spec_had_error;
    int32_t spec_cost;
    uint32_t spec_omitted;
    bool spec_vague;               /* a generic call got its result from the context, not its unknown argument */
    const AstExpr *open_result;    /* the last call whose result has a generic parameter of the callee in it, */
    bool open_result_whole;        /* and is just that parameter */
    uint32_t missing_sendable;     /* how often a type had to be Sendable, was not, and passed */
    const TcType *setter_type;     /* contextual destination of a @preconcurrency write */
    bool legacy_setter;            /* converting a value to the argument of a @preconcurrency setter */
    uint32_t proto_defaults;       /* how often an overload chose a protocol-extension declaration */
    bool comparing;                /* which of two overloads is more special, so nothing passes */
    TcClosureUse closure_use;      /* read by the closure checked next */
    const struct TcThrownWitness *thrown_witness; /* those whose error type is being read */
    struct TcClosureTrial *closure_trials;
    struct TcBuild *building;      /* control statement of a result builder being lowered */
    struct TcBuiltBody **built;    /* typecheck_built.c */
    uint32_t built_count, built_cap;
    const struct TcBuiltBody *checked_body;
    const struct TcOpenPacks *open_packs;
    const struct TcBuiltBody *joining; /* checks a value of one branch: the others fill in what the builder leaves open */
    const AstExpr *branch_call;    /* call whose result the other branch can finish inferring */
    const AstExpr *tested_branches; /* ternary whose condition can infer a parameter used in its branches */
    uint64_t closure_env;          /* parameter types of the enclosing closures; 0 if open */
    uint32_t closure_epoch;
    bool wrapped_binding;          /* the declaration being bound has a wrapper */
    bool open_imports;             /* some imported module could not be read */
    uint32_t open_imports_count;   /* imports covered by that answer */
    uint32_t open_imports_mods;
    uint32_t gap_count;            /* uses the checker could not model */
    struct TcLibraryMemo *library_memo[256];
    struct TcFuncsMemo *funcs_memo[256];
    const TcDeclRef *recent_refs[1024]; /* equal references share one object */
    struct TcOperatorMemo *operator_memo;
    const struct TcSettled *settled;  /* operands of the operator being resolved */
    const struct TcTriedArgs *tried;  /* arguments of the call being resolved */
    uint32_t *import_closure;         /* every module that the imports make visible */
    uint32_t import_closure_count, import_closure_imports;
    StrView *sig_type_names;       /* exact set of all Module.<Name> in sdk_v2->strtab */
    uint32_t sig_type_cap;         /* 0 = not built yet */
    uint32_t sig_type_count;
    uint64_t *sdk_names;           /* hashes of every name in the SDK table */
    uint32_t sdk_name_cap;
    uint32_t sdk_names_asked, sdk_type_asked;
    uint8_t *sdk_type_filter;      /* a bit for each last name component of a library type */

    /* stats */
    uint32_t constraint_count;
    uint32_t overload_resolutions;
    uint32_t dot_resolutions;
};

typedef struct TcRequirement {
    TcType *lhs;
    TcType *equal;
    const AstType *bound;
    TcType *super;                 /* lhs inherits from this class with these arguments */
    bool implied;                  /* inherited from a generic nominal in the return type */
} TcRequirement;

/* An inline array has no fixed element until its context is known.
 * If a sibling parameter shares its Element, choose a common literal
 * type before visiting either argument. A named array already has a
 * fixed type, so its witness must never be widened by this step. */
enum {
    FAMILY_INT = 1, FAMILY_FLOAT = 2, FAMILY_STRING = 4,
    FAMILY_BOOL = 8, FAMILY_NIL = 16, FAMILY_ARRAY = 32
};

typedef enum { TC_INDEX_GET, TC_INDEX_SET, TC_INDEX_REF_SET } TcIndexAccess;

/* One wrapper of a declaration, instantiated for the value it holds. */
typedef struct TcWrapLevel {
    const AstAttr *attr;
    uint32_t tid;
    TcType *type;
    TcMemberDef property;          /* its wrappedValue, with the type of this instance */
} TcWrapLevel;

typedef struct TcWrapping {
    TcWrapLevel *levels;           /* outermost first; the first is the type of _x */
    uint32_t count;
    TcType *value;                 /* type of x */
    TcType *projected;             /* type of $x, or NULL */
    TcMemberDef projection;
    TcIndexAccess access;          /* what assigning x needs */
    bool matches;                  /* the type of x agrees with wrappedValue */
    bool from_source, from_library, is_generic;
} TcWrapping;

/* A key path component has no standalone call node. Preserve the
 * selected member and all substituted captures for the current trial
 * without publishing a call record on the surrounding expression. */
typedef struct {
    const TcSpecCand *candidate;
    TcType **types;
    uint32_t count;
    TcIndexAccess access;
    AstExpr *made;                  /* `[dynamicMember: \.name]` as it was checked, for whoever has the base to put in front */
} TcIndexSelection;

/* What a pattern matches, independent of its syntax: every value, the
 * values of one constructor whose arguments match, or a set of values that
 * only a comparison can tell. The last never helps to cover a type. */
typedef struct TcCover {
    enum { TC_COV_NONE = 0, TC_COV_ALL, TC_COV_CASE } kind;
    StrView tag; /* a case name, some or none, true or false, empty for a tuple */
    struct TcCover *args;
    uint32_t count;
} TcCover;

typedef struct TcInitLabel {
    struct TcInitLabel *outer;
    const AstStmt *statement;
    StrView name;
    TcInitPath exits;
    TcInitPath *continues;
} TcInitLabel;

/* typecheck_interp.c */
void tc_check_collects_values(TcContext *ctx, uint32_t tid);

/* typecheck_raw.c */
void tc_check_raw_values(TcContext *ctx, const TcTypeDef *td);

/* typecheck.c */
char *tc_arena_printf(Arena *a, const char *fmt, ...);
StrView tc_sv_trim(StrView s);
char *tc_sv_to_cstr(Arena *a, StrView s);
void tc_grow(void **ptr, uint32_t *cap, size_t elem_size, uint32_t min_cap);
bool tc_prim_is_int(TcPrimKind p);
bool tc_prim_is_float(TcPrimKind p);
bool tc_prim_is_numeric(TcPrimKind p);
bool tc_prim_is_comparable(TcPrimKind p);
const char *tc_prim_name(TcPrimKind p);
bool tc_lookup_prim_kind(StrView name, TcPrimKind *out);
void tc_diag_emit(TcContext *ctx, TcDiagSeverity sev, SrcLoc loc, const char *fmt, ...);
/* Work space that is not cleared and is given back when the expression being
 * checked is done. Nothing that outlives the check may point into it. */
#define TC_SCRATCH_N(ctx, T, n) ((T *)arena_alloc(&(ctx)->scratch, sizeof(T) * (size_t)(n), _Alignof(T)))
typedef struct TcScratchMark {
    ArenaBlock *block;
    size_t used;
} TcScratchMark;
TcScratchMark tc_scratch_mark(const TcContext *ctx);
void tc_scratch_release(TcContext *ctx, TcScratchMark mark);
TcType *tc_mk_error(TcContext *ctx);
TcType *tc_mk_unknown(TcContext *ctx);
TcType *tc_mk_any(TcContext *ctx);
bool tc_sdk_extension_only(TcContext *ctx, const TcTypeDef *td);
bool tc_unread_superclass(TcContext *ctx, uint32_t tid);
TcType *tc_mk_any_object(TcContext *ctx);
/* typecheck_regex.c */
TcType *tc_regex_literal(TcContext *ctx, const AstExpr *e);
TcType *tc_mk_prim(TcContext *ctx, TcPrimKind p);
TcType *tc_mk_void(TcContext *ctx);
TcType *tc_mk_bool(TcContext *ctx);
/* What an init of `made` gives: T, T? or T!. */
TcType *tc_init_result(TcContext *ctx, TcType *made, bool failable, bool forced);
TcType *tc_mk_int(TcContext *ctx);
TcType *tc_mk_double(TcContext *ctx);
TcType *tc_mk_string(TcContext *ctx);
TcType *tc_mk_never(TcContext *ctx);
TcType *tc_mk_opt(TcContext *ctx, TcType *inner);
TcType *tc_mk_iuo(TcContext *ctx, TcType *inner);
TcType *tc_mk_array(TcContext *ctx, TcType *elem);
TcType *tc_mk_set(TcContext *ctx, TcType *elem);
TcType *tc_mk_dict(TcContext *ctx, TcType *key, TcType *val);
TcType *tc_mk_meta(TcContext *ctx, TcType *inner);
TcType *tc_mk_meta_of(TcContext *ctx, TcType *inner); /* the type of the value `inner.self` */
TcType *tc_mk_gen(TcContext *ctx, StrView name, uint32_t id);
TcType *tc_mk_tuple(TcContext *ctx, const TcTupleElem *elems, uint32_t count);

/* Parameter packs (typecheck_pack.c). */
TcType *tc_mk_repeat(TcContext *ctx, TcType *pattern);
TcType *tc_mk_pack(TcContext *ctx, TcType *const *types, uint32_t count);
/* What a type is given for its own parameter where its body names it without arguments. */
TcType *tc_mk_own_arg(TcContext *ctx, const TcGenParamInfo *param);
bool tc_is_own_arg(TcContext *ctx, const TcType *arg, uint32_t id);
/* `each x` and `repeat x`. The current element of a pack T has the type T itself. */
TcType *tc_check_pack_expr(TcContext *ctx, const AstExpr *expr, TcType *expected);
static inline bool tc_is_repeat(const TcType *ty) {
    return ty && ty->kind == TC_TY_TUPLE && ty->exist == TC_PACK_REPEAT;
}
bool tc_is_pack(const TcType *ty);
/* P of `repeat P`, any other type itself. */
TcType *tc_repeated(TcType *ty);
bool tc_has_repeat(const TcType *ty);
TcType *tc_subst_tuple_packs(TcContext *ctx, TcType *ty, const TcSubst *s, uint32_t depth);
TcFuncParam *tc_subst_func_packs(TcContext *ctx, const TcType *ty, const TcSubst *s, uint32_t depth, uint32_t *count);
bool tc_names_pack(TcContext *ctx, TcType *a, TcType *b, const TcSubst *s);
bool tc_pack_round(TcContext *ctx, TcType *a, TcType *b, const TcSubst *s, uint32_t at, TcSubst *out);
bool tc_has_packs(const TcSpecCand *cand);
void tc_close_packs(TcSpecCand *cand);
bool tc_open_packs(TcContext *ctx, TcSpecCand *cand, uint32_t *map, const AstCallArg *args, uint32_t n,
                   const AstTrailingClosure *trailing, uint32_t total, TcType *expected);
bool tc_bind_packs(TcContext *ctx, TcSpecCand *cand, TcSubst *sub);
void tc_push_packs(TcContext *ctx, const TcSpecCand *cand);
bool tc_pack_elements(TcContext *ctx, const TcSpecCand *cand, TcType *a, TcType *b, TcSubst *out);
uint32_t tc_longest_pack(const TcSpecCand *cand);
void tc_record_packs(TcContext *ctx, const TcSpecCand *cand, const TcSubst *sub, const uint32_t *map, TcCallResolution *call);
const TcGenParamInfo *tc_declared_gens(const TcSpecCand *cand, uint32_t *count);
bool tc_names_param(TcContext *ctx, TcType *ty, uint32_t id, unsigned depth);
TcType *tc_mk_func(TcContext *ctx, const TcFuncParam *params, uint32_t count,
                   TcType *ret, bool is_throws, bool is_async);
TcType *tc_mk_nominal(TcContext *ctx, StrView mod, StrView name,
                      TcType *const *type_args, uint32_t type_arg_count,
                      uint32_t def_idx);
void tc_drop_tvars(TcContext *ctx, uint32_t first);
TcType *tc_mk_tvar(TcContext *ctx, TcLitKind lit_kind, bool from_literal);
void tc_fmt_append(char *buf, size_t cap, size_t *pos, const char *s);
uint32_t tc_trail_mark(const TcContext *ctx);
void tc_trail_rollback(TcContext *ctx, uint32_t mark);
void tc_trail_push(TcContext *ctx, uint32_t var_id);
bool tc_occurs(const TcContext *ctx, uint32_t var_id, TcType *ty, uint32_t depth);
TcType *tc_unwrap_alias(TcContext *ctx, TcType *ty);
static inline TcType *tc_resolve_fast(const TcContext *ctx, TcType *ty) {
    return ty && ty->kind == TC_TY_VAR ? tc_resolve(ctx, ty) : ty;
}
static inline TcType *tc_unwrap_alias_fast(TcContext *ctx, TcType *ty) {
    if (ty && ty->kind == TC_TY_NOMINAL && ty->as.nominal.type_def_idx != TC_NO_INDEX &&
        ctx->typedefs[ty->as.nominal.type_def_idx].kind == TC_NOM_TYPEALIAS)
        return tc_unwrap_alias(ctx, ty);
    return ty;
}
#define tc_resolve(ctx, ty) tc_resolve_fast((ctx), (ty))
#define tc_unwrap_alias(ctx, ty) tc_unwrap_alias_fast((ctx), (ty))
/* Leave variable chains and lazy aliases to the resolver. Ordinary types
 * need neither walk, and no binding is kept across a trial rollback. */
static inline TcType *tc_underlying_type(TcContext *ctx, TcType *ty) {
    if (ty && ty->kind == TC_TY_VAR) ty = (tc_resolve)(ctx, ty);
    if (ty && ty->kind == TC_TY_NOMINAL && ty->as.nominal.type_def_idx != TC_NO_INDEX &&
        ctx->typedefs[ty->as.nominal.type_def_idx].kind == TC_NOM_TYPEALIAS)
        return (tc_unwrap_alias)(ctx, ty);
    return ty;
}
TcType *tc_force_implicit(TcContext *ctx, TcType *ty);
TcType *tc_plain_optional(TcContext *ctx, TcType *ty);
TcType *tc_subst_lookup(const TcSubst *s, uint32_t gen_id);
void tc_subst_add(TcSubst *s, uint32_t gen_id, TcType *repl);
TcType *tc_subst(TcContext *ctx, TcType *ty, const TcSubst *s, uint32_t depth);
TcExprMapSlot *tc_ensure_expr_slot(TcContext *ctx, const AstExpr *expr);
void tc_set_expr_type(TcContext *ctx, const AstExpr *expr, TcType *ty);
void tc_record_init_state(TcContext *ctx, const AstExpr *expr, TcInitState state);
TcExprMapSlot *tc_expr_slot(const TcContext *ctx, const AstExpr *expr);
void tc_record_pattern_type(TcContext *ctx, const AstPattern *pat, TcType *type);
TcPatternSlot *tc_pattern_slot(const TcContext *ctx, const AstPattern *pat);
void tc_record_implicit_base(TcContext *ctx, const AstExpr *expr, TcType *base);
void tc_push_scope(TcContext *ctx);
void tc_pop_scope(TcContext *ctx);
TcSymbol *tc_scope_add_var(TcContext *ctx, StrView name, TcType *ty, bool is_mutable);
TcSymbol *tc_hoist_function(TcContext *ctx, TcScope *scope, const AstDecl *d);
TcGenParamInfo *tc_collect_gen_params(TcContext *ctx, const AstGenericClause *gc, uint32_t *out_n);
TcSymbol *tc_scope_add_func(TcContext *ctx, TcScope *scope, StrView name,
                            TcFuncParamInfo *params, uint32_t param_count,
                            TcType *ret_type, TcGenParamInfo *gen_params,
                            uint32_t gen_param_count, bool is_throws,
                            bool is_async, bool is_disfavored, bool is_from_sdk,
                            bool is_never_return);
TcSymbol *tc_lookup_var_with_scope(TcContext *ctx, StrView name, bool *out_is_global);
TcSymbol *tc_lookup_var_only(TcContext *ctx, StrView name);
/* The functions of a name in the innermost scope that has it, from `from` up to but without `to` and the file.
 * 0 with *variable set: a variable of that name is nearer. */
uint32_t tc_scope_functions(TcContext *ctx, const TcScope *from, const TcScope *to, StrView name, TcSymbol **out,
                            uint32_t max, bool *variable);
bool tc_member_is_seen(const TcContext *ctx, const TcMemberDef *m);
/* A partial member list ends with a marker. It records uncertainty for
 * qualified lookup, but has no declaration that can shadow a bare name. */
static inline bool tc_member_marker(const TcMemberDef *m) {
    return m->not_known && m->origin == TC_ORIGIN_IMAGE && !m->image_id && !m->ast_decl;
}
uint32_t tc_lookup_funcs(TcContext *ctx, StrView name, TcSymbol **out, uint32_t max_out);
uint32_t tc_lookup_funcs_qualified(TcContext *ctx, StrView name, TcSymbol **out, uint32_t max_out);
uint32_t tc_find_typedef_idx(const TcContext *ctx, StrView name);
uint32_t tc_closest_type(TcContext *ctx, StrView name, bool *unclear);
uint32_t tc_find_typedef_idx_in_mod(const TcContext *ctx, StrView mod, StrView name);
uint32_t tc_add_typedef(TcContext *ctx, StrView mod, StrView name, TcNomKind kind);
uint32_t tc_find_exact_type(const TcContext *ctx, StrView name, bool source);
/* Whether `name` is that of the module whose code is being checked or read. */
bool tc_is_own_module(const TcContext *ctx, StrView name);
/* A type, variable or function at the top of the module being checked, under a name behind that of the module. */
uint32_t tc_find_own_type(TcContext *ctx, StrView name);
TcSymbol *tc_find_own_symbol(const TcContext *ctx, StrView name, TcSymKind kind);
bool tc_is_own_symbol(const TcSymbol *symbol);
StrView tc_last_name(StrView path);
uint32_t tc_first_in_bucket(const TcContext *ctx, StrView path);
TcMemberDef *tc_typedef_add_member(TcContext *ctx, TcTypeDef *td, TcMemberDef def);
bool tc_lookup_active_gen(const TcContext *ctx, StrView name, uint32_t *out_id);
uint32_t tc_push_gen_params(TcContext *ctx, const TcGenParamInfo *gps, uint32_t count);
void tc_pop_gen_params(TcContext *ctx, uint32_t saved);
void tc_add_import(TcContext *ctx, StrView mod);

/* typecheck_convert.c */
bool tc_td_declares_protocol(const TcTypeDef *td, StrView proto_name);
bool tc_td_has_member_named(const TcTypeDef *td, const char *name, bool want_static, TcMemberKind kind);
bool tc_td_enum_has_payload_case(const TcTypeDef *td);
void tc_record_deferred_hashable(TcContext *ctx, TcType *ty, SrcLoc loc, const char *role);
/* typecheck_image_conform.c: keeps the rules of `call` until the types that they ask for are known, and checks those that are.
 * `last`: nothing more will be known. */
void tc_leave_rules(TcContext *ctx, const struct TcImageRules *rules, const TcSubst *sub, const AstExpr *call);
void tc_check_left_rules(TcContext *ctx, bool last);
bool tc_prim_conforms(TcPrimKind p, StrView proto);
bool tc_nominal_is_subtype_of(TcContext *ctx, uint32_t sub_idx, StrView super_name, uint32_t depth);
/* The protocols by which a type can be written as this text literal, ended by NULL. */
const char *const *tc_text_protocols(const TcTypeVar *text);
bool tc_extended_conforms(TcContext *ctx, uint32_t tid, StrView proto);
bool tc_check_type_conforms(TcContext *ctx, TcType *ty, StrView proto_name, uint32_t depth);
bool tc_unify(TcContext *ctx, TcType *a, TcType *b, int32_t *cost);
bool tc_assignable(TcContext *ctx, TcType *from, TcType *to, int32_t *cost);
/* A tuple converts by its labels: one of `want` takes the element of `have` with the same one, wherever it is, and what is left over goes to
 * the others in its order. Gives the element of `have` for each of `want`, `n` both. NULL: each stays in its place, or the
 * labels do not fit, which is refused later on. */
const uint32_t *tc_order_by_label(TcContext *ctx, const TcTupleElem *have, const TcTupleElem *want, uint32_t n);

/* typecheck_sdk.c */
bool tc_sdk_declares_name(TcContext *ctx, StrView name);
StrView tc_static_home(TcContext *ctx, StrView name);
bool tc_sdk_may_declare(TcContext *ctx, StrView name);
TcModule *tc_source_module(const TcContext *ctx, StrView name);
bool tc_unread_import(TcContext *ctx);
bool tc_name_may_be_imported(TcContext *ctx, StrView name);
void tc_parse_sdk_csv_inherits(TcContext *ctx, uint32_t td_idx, const char *csv);
uint32_t tc_sdk_find_and_register_type(TcContext *ctx, StrView mod_hint, StrView short_name);
int tc_find_top_level_char(StrView s, char target);
TcType *tc_parse_sdk_type_sv(TcContext *ctx, StrView raw,
                             const TcGenParamInfo *gens, uint32_t gen_count);
TcMemberDef tc_sdk_member_to_def(TcContext *ctx, const SdkMember *sm,
                                 const TcTypeDef *owner_td,
                                 TcType *owner_self_ty);
uint32_t tc_library_functions(TcContext *ctx, const char *name, TcSpecCand *out, uint32_t max_out);
TcMemberDef tc_sdk_v2_member_to_def(TcContext *ctx, const SdkV2Member *sm,
                                    uint32_t owner_td_idx,
                                    TcType *owner_self_ty);
const char *tc_objc_prop_name(const SdkSwiftV2 *v2, const SdkV2ObjcProp *prop);
bool tc_objc_prop_to_def(TcContext *ctx, const SdkV2ObjcProp *prop,
                         uint32_t owner_td_idx, TcType *owner_self_ty,
                         TcMemberDef *out);
bool tc_objc_sel_to_def(TcContext *ctx, const SdkV2ObjcSel *sel,
                        uint32_t owner_td_idx, TcType *owner_self_ty,
                        TcMemberDef *out);
void tc_table_entries(TcContext *ctx, uint32_t index, uint32_t *list, uint32_t *count,
                      uint32_t limit);
uint32_t tc_table_index_of(TcContext *ctx, uint32_t tid);
uint32_t tc_sdk_nested_type(TcContext *ctx, uint32_t owner, StrView name);
uint32_t tc_table_closure(TcContext *ctx, uint32_t tid, uint32_t *list, uint32_t limit);
bool tc_inherits_from_library(TcContext *ctx, TcType *ty, StrView protocol);
bool tc_table_conforms(TcContext *ctx, uint32_t tid, StrView protocol);

/* typecheck_builtin.c */
TcMemberDef tc_make_builtin_prop(TcContext *ctx, const char *name, TcType *ty, bool is_mut);
TcFuncParamInfo *tc_alloc_params(TcContext *ctx, uint32_t n);
TcFuncParamInfo tc_mk_p(TcContext *ctx, const char *lbl, TcType *ty, bool has_def);
TcMemberDef tc_make_builtin_fn(TcContext *ctx, const char *name,
                               TcFuncParamInfo *ps, uint32_t np,
                               TcType *ret, TcGenParamInfo *gs, uint32_t ng,
                               bool is_static, bool is_mutating, bool is_throws);
TcType *tc_iteration_type(TcContext *ctx, const char *name, TcType *element);
void tc_init_task_priority(TcContext *ctx);
void tc_init_builtin_stdlib(TcContext *ctx);

/* typecheck_visible.c. `file` is where the declaration stands; the question is always asked by ctx->cur_file. */
bool tc_hidden_symbol(const TcContext *ctx, const TcSymbol *s);
bool tc_is_not_imported(const TcContext *ctx, const TcSymbol *symbol);
bool tc_is_scoped_imported(const TcContext *ctx, const TcSymbol *symbol);
bool tc_hidden_type(const TcContext *ctx, const TcTypeDef *td);
bool tc_hidden_member(const TcContext *ctx, const TcMemberDef *m);
bool tc_hidden_nested(const TcContext *ctx, const TcTypeDef *td, uint32_t home);
bool tc_hidden_associated(const TcContext *ctx, const TcAssociated *a, uint32_t home);
bool tc_stands_in(const TcContext *ctx, uint32_t type);
bool tc_path_names(StrView path, StrView module);
bool tc_exports_again(const AstDecl *import);
/* Whether `import path` brings in what `m` declares, through what others export again too. */
bool tc_import_leads_to(const TcContext *ctx, StrView path, const TcModule *m);
bool tc_module_offers(const TcContext *ctx, StrView module, const TcSymbol *symbol);
void tc_mark_imports(const TcContext *ctx, const SourceFile *file, bool *marked);
typedef enum TcScopedTarget {
    TC_SCOPED_TYPE = 0,
    TC_SCOPED_FUNC,
    TC_SCOPED_VAR,
} TcScopedTarget;
bool tc_file_imports(const TcContext *ctx, uint32_t file, const TcModule *module);
bool tc_file_imports_name(const TcContext *ctx, uint32_t file, const TcModule *module, StrView name,
                          TcScopedTarget target);
uint32_t tc_find_scoped_type(TcContext *ctx, StrView name);
uint32_t tc_find_reexported_type(TcContext *ctx, StrView module, StrView name);
void tc_find_tested_modules(TcContext *ctx, const SourceFile *const *files, size_t count);
/* While a module is read: whether only files that import it with @testable see a declaration, and whether no file does. */
bool tc_needs_testable(const TcContext *ctx, const AstDecl *d, uint64_t around);
bool tc_member_needs_testable(const TcContext *ctx, const TcTypeDef *owner, const TcMemberDef *m);
bool tc_hidden_decl(const TcContext *ctx, const AstDecl *d, uint64_t around);

/* typecheck_module.c */
const TcModule *tc_module_of_file(const TcContext *ctx, uint32_t file);
/* typecheck_spi.c: @_spi of the other modules of the build. tc_spi_hidden: the current file did not import the group. */
void tc_note_spi(TcContext *ctx);
bool tc_is_spi(const TcContext *ctx, const AstDecl *d);
bool tc_spi_hidden(const TcContext *ctx, const AstDecl *d, uint32_t file);
StrView tc_module_type_name(TcContext *ctx, const AstDecl *d, StrView name);
uint32_t tc_find_module_type(const TcContext *ctx, StrView name);
uint32_t tc_find_imported_type(TcContext *ctx, StrView name, uint32_t first);
uint32_t tc_rival_types(TcContext *ctx, StrView name, uint32_t first, uint32_t **rivals);
void tc_note_newer(TcContext *ctx, const SourceFile *const *files, size_t count);
void tc_note_condition(TcContext *ctx, const AstCondition *c);
void tc_note_body(TcContext *ctx, const AstDecl *d);
uint32_t tc_system_of(TcContext *ctx, const TcSpecCand *c);
bool tc_is_missing(TcContext *ctx, uint32_t system, SrcLoc loc);
void tc_mark_newer(TcContext *ctx, TcSpecCand *cands, uint32_t count, SrcLoc loc);
int tc_compare_presence(const TcSpecCand *a, const TcSpecCand *b);
void tc_read_modules(TcContext *ctx, const SourceFile *const *files, size_t count);
/* Answers found for one set of imports are kept under this number. */
/* Whether `name` before a dot can be a module here. */
bool tc_names_module(TcContext *ctx, StrView name);
bool tc_builtin_expr_visible(TcContext *ctx, const AstExpr *base);
static inline uint32_t tc_import_key(const TcContext *ctx) { return ctx->import_set << 16 | ctx->import_count; }

/* typecheck_rmod.c */
void tc_rmod_synthesize_case_iterable(TcContext *ctx, uint32_t tid);
void tc_add_conditional_conformance(TcContext *ctx, TcTypeDef *td, StrView protocol,
                                         const AstWhereClause *where);
void tc_sync_rmods_into_ctx(TcContext *ctx);

/* typecheck_types.c */
TcType *tc_intern_projection(TcContext *ctx, TcType *base, StrView name);
TcAssociated *tc_lookup_associated(const TcTypeDef *td, StrView name);
TcAssociated *tc_visible_associated(const TcContext *ctx, uint32_t tid, StrView name);
TcType *tc_project_type(TcContext *ctx, TcType *base, StrView name);
bool tc_bind_projections(TcContext *ctx, TcSubst *sub, bool final);
bool tc_ask_outer_call(TcContext *ctx, TcType *open, TcType *made);
bool tc_outer_accepts_member(TcContext *ctx, const AstExpr *member, TcType *result, TcType *expected);
bool tc_satisfy_associated_types(TcContext *ctx, TcType *ty, StrView protocol_name);
TcType *tc_resolve_ast_type(TcContext *ctx, const AstType *at);
TcType *tc_resolve_open_type(TcContext *ctx, const AstType *at);

/* typecheck_names.c */
void tc_enter_type(TcContext *ctx, uint32_t tid, TcTypeScope *saved);
void tc_leave_type(TcContext *ctx, const TcTypeScope *saved);
uint32_t tc_typedef_of_decl(const TcContext *ctx, const AstDecl *d);
bool tc_source_declares_type(const TcContext *ctx, StrView name);
TcType *tc_alias_target(TcContext *ctx, uint32_t tid);
/* `P`, `P & Q` or `Any`, also behind `typealias A = P`, but not `any P`: `A.Type` is then the type of any conforming type. */
bool tc_is_bare_protocol(TcContext *ctx, const AstType *at);
TcType *tc_clause_type(TcContext *ctx, uint32_t tid, const AstType *at, uint32_t file, bool in_extension);
TcType *tc_associated_type(TcContext *ctx, uint32_t owner, TcAssociated *a);
bool tc_lookup_nested_type(TcContext *ctx, uint32_t owner, StrView name, TcNameRef *out);
bool tc_lookup_nested_type_owner(TcContext *ctx, uint32_t owner, StrView name, TcNameRef *out, TcType **out_owner);
uint32_t tc_child_type(const TcContext *ctx, uint32_t owner, StrView name);
uint32_t tc_outer_static_members(TcContext *ctx, StrView name, TcMemberDef *out, uint32_t max, uint32_t *tid);
bool tc_requires_associated(TcContext *ctx, uint32_t tid, StrView name);
bool tc_lookup_type(TcContext *ctx, StrView name, TcNameRef *out);
bool tc_lookup_type_owner(TcContext *ctx, StrView name, TcNameRef *out, TcType **out_owner);
bool tc_lookup_written_type(TcContext *ctx, const AstType *at, TcNameRef *out, TcType **owner);
TcType *tc_apply_type_args(TcContext *ctx, uint32_t tid, TcType **args, uint32_t count);
bool tc_gen_is_active(const TcContext *ctx, uint32_t id);
TcType *tc_named_type(TcContext *ctx, const TcNameRef *ref, TcType *owner, TcType **args,
                      uint32_t count, bool *missing);
TcDeclRef tc_name_ref(const TcContext *ctx, const TcNameRef *ref);
void tc_set_inherits(TcContext *ctx, uint32_t tid);
/* Names without repetition, as many as there are. `items` belongs to the arena of the checker. */
typedef struct TcNameList { StrView *items; uint32_t *tids; uint32_t count, capacity; } TcNameList;
void tc_add_name(TcContext *ctx, TcNameList *list, StrView name);
void tc_add_inherit(TcContext *ctx, TcNameList *list, StrView name, uint32_t tid);
void tc_collect_inherits(TcContext *ctx, const AstType *at, TcNameList *out);


/* typecheck_member.c */
TcType *tc_build_owner_self_type(TcContext *ctx, const TcTypeDef *td, uint32_t td_idx);
uint32_t tc_get_type_def_for_type(TcContext *ctx, TcType *ty);
/* Borrow nominal arguments. For collections and optionals, items points
 * into pair, so the view must stay in place until its last use. */
typedef struct TcTypeArgs {
    TcType *const *items;
    uint32_t count;
    TcType *pair[2];
} TcTypeArgs;

void tc_extract_type_args(TcContext *ctx, TcType *ty, TcTypeArgs *out);
void tc_bind_type_args(TcContext *ctx, TcSubst *sub, TcType *ty, uint32_t tid);
bool tc_is_value_type_def(const TcTypeDef *td);
bool tc_member_list_has_init_sig(TcContext *ctx, const TcMemberDef *list, uint32_t count,
                                 const TcMemberDef *cand);
bool tc_declares_builder(TcContext *ctx, uint32_t tid);
bool tc_attribute_is_wrapper(TcContext *ctx, const AstAttr *attr, uint32_t *tid);
uint32_t tc_collect_members_rec(TcContext *ctx, uint32_t td_idx, StrView name,
                                bool want_static, bool want_instance,
                                TcMemberDef *out, uint32_t max_out, uint32_t depth);
TcMemberDef *tc_all_members(TcContext *ctx, uint32_t tid, StrView name, bool want_static, bool want_instance,
                            uint32_t *count);

/* typecheck_call.c */
bool tc_entails_bound(TcContext *ctx, const AstType *bound, StrView proto);
bool tc_match_and_check_candidate(TcContext *ctx, TcSpecCand *cand,
                                  const AstCallArg *args, uint32_t n,
                                  const AstTrailingClosure *trailing, uint32_t nt,
                                  TcType *expected);
bool tc_is_c_typedef(TcContext *ctx, const TcType *ty);
bool tc_written_autoclosure(const AstType *t);
bool tc_type_has_variable(TcContext *ctx, TcType *ty, unsigned depth);
bool tc_type_has_unknown(TcContext *ctx, TcType *ty, unsigned depth);
/* Whether some part of the type is still to be chosen and has no default. */
bool tc_type_is_open(TcContext *ctx, TcType *ty);
bool tc_type_same(TcContext *ctx, TcType *a, TcType *b);
TcType *tc_resolve_overload(TcContext *ctx, const char *callee_name,
                            TcSpecCand *cands, uint32_t cand_count,
                            const AstCallArg *args, uint32_t arg_count,
                            const AstTrailingClosure *trailers, uint32_t trailer_count,
                            TcType *expected_ret, SrcLoc loc, TcIndexSelection *index);
TcType *tc_resolve_overload_call(TcContext *ctx, const char *callee_name,
                                 TcSpecCand *cands, uint32_t cand_count,
                                 const AstCallArg *args, uint32_t arg_count,
                                 const AstTrailingClosure *trailers, uint32_t trailer_count,
                                 TcType *expected_ret, SrcLoc loc);
TcSpecCand tc_member_to_cand(TcContext *ctx, const TcMemberDef *m, TcType *receiver_ty,
                             uint32_t owner_td_idx, const char *name_cstr);
void tc_name_receiver(TcContext *ctx, const AstExpr *base, TcType *receiver);
bool tc_conditional_conformance(TcContext *ctx, uint32_t tid, TcType *ty, StrView protocol);
uint32_t tc_filter_conditional_refs(TcContext *ctx, TcType *base, uint32_t tid,
                                    TcMemberDef *members, uint32_t count, bool called);
TcSpecCand tc_sym_to_cand(const TcSymbol *sym, const char *name_cstr);
TcType *tc_function_value(TcContext *ctx, const AstExpr *expr, TcSpecCand *cands, uint32_t count,
                          bool curried, TcType *expected);

uint32_t tc_pick_function(TcContext *ctx, TcSpecCand *cands, uint32_t count, bool curried, bool applied,
                          TcType *want);

/* typecheck_library.c */
uint32_t tc_library_operators(TcContext *ctx, const char *op, TcType *operand, TcType *other,
                              TcSpecCand *out, uint32_t max_out);
void tc_record_library_subscript(TcContext *ctx, const AstExpr *expr, TcType *base, TcType *value);
void tc_link_library_member(TcContext *ctx, const TcMemberDef *m, TcDeclRef *ref);

/* typecheck_callee.c */
void tc_check_unvisited(TcContext *ctx, const AstExpr *expr);
TcType *tc_call_made_value(TcContext *ctx, const AstExpr *call, TcType *type, TcSpecCand *cands, uint32_t count,
                           TcType *expected);
TcType *tc_call_value(TcContext *ctx, const char *name, const AstExpr *call, TcType *callee,
                      TcDeclRef ref, TcType *expected);

/* typecheck_closure.c */
AstStmt *tc_implicit_result_stmt(TcContext *ctx, const AstStmt *stmt);
TcType *tc_check_closure(TcContext *ctx, const AstExpr *expr, TcType *expected);

const char *tc_closure_misfit(TcContext *ctx, const AstExpr *expr, TcType *want);
void tc_accept_unknown(TcContext *ctx, TcType *ty);
bool tc_uninhabited(TcContext *ctx, TcType *ty);
void tc_note_param(TcContext *ctx, TcFuncParamInfo *p, const AstParam *ap);
void tc_check_loose(TcContext *ctx, const AstExpr *e);
void tc_check_skipped_args(TcContext *ctx, const AstExpr *e, uint32_t errors);

/* typecheck_builder.c */
TcType *tc_bind_builder(TcContext *ctx, const AstAttrList *attrs);
TcType *tc_builder_from_attrs(TcContext *ctx, const AstAttrList *attrs);
TcType *tc_member_builder(TcContext *ctx, const AstDecl *decl, const AstAccessor *acc, StrView name);
TcType *tc_image_param_builder(TcContext *ctx, uint32_t id, uint32_t param, uint32_t count, const AstAttrList *attrs);
bool tc_body_returns(AstStmt *const *body, uint32_t count);
bool tc_build_arm(TcContext *ctx, AstStmt *const *body, uint32_t count);
TcType *tc_check_builder_body(TcContext *ctx, TcType *builder, AstStmt *const *body,
                              uint32_t count, TcType *expected, SrcLoc loc);

/* typecheck_built.c, only with TcOptions.build */
void tc_check_built_body(TcContext *ctx, const void *key, TcType *builder, AstStmt *const *body, uint32_t count,
                         SrcLoc loc);
/* The body is checked as it is written, because of a `return` or without a builder. */
void tc_note_plain_body(TcContext *ctx, const void *key, bool returns);
void tc_refuse_body(TcContext *ctx, const void *key, const char *why);
bool tc_assign_made(TcContext *ctx, const AstExpr *assign);
/* The call that is being checked is one of the builder, at the end of a branch. */
bool tc_joins_branches(const TcContext *ctx);
bool tc_is_made_variable(const TcContext *ctx, const AstPattern *p);
bool tc_takes_pack(TcContext *ctx, const TcMemberDef *m);

/* typecheck_lvalue.c */
TcInitFlow tc_init_enter(TcContext *ctx, const void *owner);
TcInitPath tc_init_fork(TcContext *ctx);
void tc_init_join(TcContext *ctx, TcInitPath *path);
void tc_init_restore(TcContext *ctx, const TcInitPath *path);
void tc_init_commit(TcContext *ctx, const TcInitPath *path);
void tc_init_read(TcContext *ctx, TcSymbol *v, SrcLoc loc);
void tc_init_reference(TcContext *ctx, TcSymbol *v, const AstExpr *expr);
void tc_init_write(TcContext *ctx, const AstExpr *expr);
bool tc_indexed_collection(TcContext *ctx, TcType *base, const char *protocol);
/* Whether a setter of this type leaves the variable alone: in a class, an actor, or a protocol that only they have.
 * `owner` as in TcDeclRef.owner_type. */
bool tc_sets_object(TcContext *ctx, uint32_t owner);
bool tc_source_class_protocol(TcContext *ctx, uint32_t tid);
TcIndexAccess tc_subscript_access(TcContext *ctx, TcType *base, const AstDecl *decl, uint32_t owner);

/* typecheck_place.c */
typedef enum TcPlaceUse { TC_PLACE_SET, TC_PLACE_COMPOUND, TC_PLACE_INOUT, TC_PLACE_METHOD, TC_PLACE_GETTER } TcPlaceUse;
/* Says why `place` cannot be changed. `at`: the operator, the `&` or the name of the member; an assignment stands at its place. */
bool tc_check_place(TcContext *ctx, const AstExpr *place, TcPlaceUse use, SrcLoc at);
void tc_check_compound_place(TcContext *ctx, const AstExpr *assign);
void tc_check_getter(TcContext *ctx, const AstExpr *e);
void tc_check_receiver(TcContext *ctx, const AstExpr *call);

/* typecheck_expr.c */
bool tc_expr_has_optional_chain(TcContext *ctx, const AstExpr *e);
bool tc_names_type(TcContext *ctx, const AstExpr *e);
TcType *tc_type_expression(TcContext *ctx, const AstExpr *e);
TcType *tc_metatype_instance(TcContext *ctx, const AstExpr *e);
TcType *tc_dynamic_type_call(TcContext *ctx, const AstExpr *call);
bool tc_metatype_operand(TcContext *ctx, TcType *ty);
TcType *tc_join_branches(TcContext *ctx, TcType *a, TcType *b);
TcType *tc_join_marks(TcContext *ctx, TcType *joined, TcType *a, TcType *b);
bool tc_join_element(TcContext *ctx, TcType **element, TcType *value);
TcType *tc_flatten_opt(TcContext *ctx, TcType *ty);
const AstExpr *tc_leading_implicit_member(const AstExpr *e);
bool tc_expr_starts_with_implicit_member(const AstExpr *e);
TcType *tc_context_of_value(TcContext *ctx, const AstExpr *e, TcType *expected);
bool tc_expr_is_optional_implicit_case(const AstExpr *e);
bool tc_awaits_context(const AstExpr *e, unsigned depth);
bool tc_result_awaits_context(const AstExpr *e);
bool tc_closure_lacks_types(const AstExpr *closure);
TcType *tc_leftover_context(TcContext *ctx, const AstExpr *e, TcType *context);
TcType *tc_missing_member(TcContext *ctx, SrcLoc loc, const char *kind, TcType *ty,
                          uint32_t tid, StrView name);
TcType *tc_check_expr(TcContext *ctx, const AstExpr *expr, TcType *expected, bool is_mut_ctx);

/* typecheck_operator.c */
bool tc_parse_swift_int_lit(StrView sv, uint64_t *out_abs, bool *out_overflow);
bool tc_int_lit_fits_prim(uint64_t abs_val, bool neg, bool ovf, TcPrimKind pk);
void tc_record_deferred_lit(TcContext *ctx, uint32_t var_id, SrcLoc loc);
void tc_seed_sequence_literals(TcContext *ctx, const TcSpecCand *cand, const TcSubst *sub,
                               const AstCallArg *args, const uint32_t *map, uint32_t count);
bool tc_type_needs_strict_proto_check(TcContext *ctx, TcType *ty, uint32_t depth);
TcType *tc_check_expr_with_hint(TcContext *ctx, const AstExpr *e, TcType *hint);
void tc_note_operand(TcContext *ctx, const AstExpr *operand, const TcType *type, TcType *want);
TcType *tc_try_context(TcContext *ctx, const AstExpr *e, TcType *context);
bool tc_gen_param_satisfies_proto(TcContext *ctx, TcType *ty, const char *proto);
TcType *tc_apply_body_eqs(TcContext *ctx, TcType *ty);
void tc_body_equal(TcContext *ctx, TcType *lhs, TcType *rhs);
void tc_body_match(TcContext *ctx, TcType *a, TcType *b, unsigned depth);
/* typecheck_rank.c */
TcType *tc_boxed_element(TcContext *ctx, TcType *type, const char *protocol);
uint32_t tc_usable_members(TcContext *ctx, TcType *base, TcMemberDef *ms, uint32_t count, SrcLoc loc);
bool tc_can_box_again(TcContext *ctx, TcType *type, TcType *box);
bool tc_type_is_boxed(TcContext *ctx, TcType *base, const TcMemberDef *m);
TcType *tc_boxed_member(TcContext *ctx, TcType *type, StrView name);
bool tc_opens_box(TcContext *ctx, const TcSpecCand *cand, uint32_t parameter, const AstExpr *arg, TcType *value, uint32_t *id);
/* Whether the value inside of a box is always an object. */
bool tc_image_holds_object(TcContext *ctx, TcType *box);
bool tc_box_type_misfits(TcContext *ctx, const TcSpecCand *cand, uint32_t parameter, const AstExpr *arg, TcType *value);
/* Whether the labels and the number of the arguments fit; sets the mapping of the candidate. */
bool tc_takes_arguments(TcContext *ctx, TcSpecCand *cand, const AstCallArg *args, uint32_t count,
                        const AstTrailingClosure *trailing, uint32_t trailing_count);
/* The conversions of a value from the cheapest on, none of which any number of cheaper ones equals. */
typedef enum TcConversion {
    TC_CONV_EXISTENTIAL,     /* to a protocol or a superclass: only the declarations decide */
    TC_CONV_ANY,
    TC_CONV_ASYNC,           /* a synchronous function used asynchronously */
    TC_CONV_DOUBLE,          /* CGFloat to Double */
    TC_CONV_CGFLOAT,         /* Double to CGFloat */
    TC_CONV_OPTIONAL,
    TC_CONV_LITERAL,         /* a literal of another type than its default one */
    TC_CONV_DISCARD,         /* the result of a closure that returns nothing */
    TC_CONV_ELEMENTS,        /* [Int] to [Any] */
    TC_CONV_LIST_LITERAL,    /* a list or dictionary of another type than its default one */
    TC_CONV_HASHABLE,
    TC_CONV_UNKNOWN,
    TC_CONV_FORCE,           /* the value of a T! where a T is needed */
} TcConversion;
int32_t tc_conversion_cost(const TcContext *ctx, TcConversion conversion, int32_t plain);
int32_t tc_literal_cost(const TcContext *ctx, bool collection, int32_t plain);
void tc_keep_bindings(TcContext *ctx, TcSpecCand *cand, const TcSubst *sub);
/* typecheck_float_pair.c. True: a generic parameter was one of CGFloat and Double and is the other one now. `fixed`: the pairs
 * that a type around them says. `chosen`: the argument is a call that chose its result for itself. */
bool tc_settle_float(TcContext *ctx, TcSubst *sub, TcType *param, TcType *given, bool chosen, uint64_t *fixed);
bool tc_settle_float_result(TcContext *ctx, const TcSpecCand *cand, TcSubst *sub, TcType *wanted, uint64_t fixed);
int tc_compare_declarations(TcContext *ctx, const TcSpecCand *a, const TcSpecCand *b);
/* typecheck_favor.c: leaves `fits` only to the overloads that the stock compiler tries first, if one of them fits.
 * The result is how many fit then, 0 if it changed nothing. After the trials of all of them. */
uint32_t tc_keep_favored(TcContext *ctx, TcSpecCand *cands, uint32_t count, const AstCallArg *args, uint32_t arg_count,
                         uint32_t trailer_count, bool subscript);
/* typecheck_favor.c: whether the value of `arg` is a function without @Sendable where one with it is wanted. */
bool tc_loses_sendable(TcContext *ctx, const AstExpr *arg, TcType *given, TcType *want);
/* typecheck_favor.c: the type that an argument has before a call reads it, for a literal the usual one. NULL if it is open or not
 * sure; whether it has one. */
TcType *tc_type_alone(TcContext *ctx, const AstExpr *arg, bool *literal);
bool tc_has_closed_type(TcContext *ctx, const AstExpr *arg);
/* It is a call that gives just a generic parameter of what it calls, which the arguments leave to the place. */
bool tc_has_open_type(TcContext *ctx, const AstExpr *arg);
/* typecheck_join.c: sets `joined` to what several arguments for one generic parameter have in common; false: nothing. */
bool tc_join_arguments(TcContext *ctx, TcSpecCand *cand, const uint32_t *map, const AstCallArg *args, uint32_t n,
                       const AstTrailingClosure *trailing, uint32_t nt);
bool tc_mentions_param(TcContext *ctx, TcType *type, uint32_t id, unsigned depth);
/* How much an overload is worse for its author's wish or for a lost @Sendable, before conversions are counted. */
uint32_t tc_disfavor(const TcContext *ctx, const TcSpecCand *cand);
/* After a call was solved: whether the callee leaves its result open, see open_result. `open_owner`: T(x) without the
 * arguments of T. */
void tc_note_open_result(TcContext *ctx, const TcSpecCand *cand, bool open_owner);
TcType *tc_check_unary_op(TcContext *ctx, const AstExpr *expr, TcType *expected);
TcType *tc_assign_with_operator(TcContext *ctx, const AstExpr *expr, TcType *target, const AstDecl **selected);
void tc_record_operator(TcContext *ctx, const AstExpr *expr, TcType *result);
bool tc_is_literal_arithmetic(const AstExpr *e);
/* 0...1 and 2 + 3 alike: an operator between two number literals. */
bool tc_is_literal_range(const AstExpr *e);
TcType *tc_joined_sequences(TcContext *ctx, TcType *a, TcType *b);
bool tc_has_operator_cands(TcContext *ctx, StrView op, TcType *lt, TcType *rt);
TcType *tc_binary_range_bound(TcContext *ctx, TcType *range);
TcType *tc_check_binary_op(TcContext *ctx, const AstExpr *expr, TcType *expected);
bool tc_is_builtin_binary_op_name(StrView op);
TcType *tc_check_bare_operator_ref(TcContext *ctx, const AstExpr *expr, StrView op, TcType *expected);
TcType *tc_literal_element(TcContext *ctx, TcType *ty, bool dict, TcType **value);
TcType *tc_literal_default(TcContext *ctx, TcType *type);
void tc_default_literal(TcContext *ctx, uint32_t id, SrcLoc loc);
void tc_finish_literals(TcContext *ctx, uint32_t first);

/* typecheck_wrapper.c */
bool tc_has_unread_attribute(TcContext *ctx, const AstAttrList *attrs);
TcIndexAccess tc_property_access(TcContext *ctx, const TcMemberDef *m, uint32_t tid);
TcWrapping *tc_open_wrapping(TcContext *ctx, const AstAttrList *attrs, TcType *value);
void tc_open_type_wrappers(TcContext *ctx, uint32_t tid);
bool tc_wrapping_has_default(TcContext *ctx, const TcWrapping *w, bool has_init);
void tc_default_type_literals(TcContext *ctx, TcType *type, SrcLoc loc, unsigned depth);
void tc_check_wrapped_value(TcContext *ctx, TcWrapping *w, const AstPatternBinding *b);
void tc_scope_add_wrapping(TcContext *ctx, const TcWrapping *w, StrView name, bool storage_mutable);
TcWrapping *tc_param_wrapping(TcContext *ctx, const AstDecl *decl, uint32_t index, TcType *type);
bool tc_projected_label(StrView written, StrView label);

/* typecheck_keypath.c */
/* AnyKeyPath 0, PartialKeyPath 1, up to ReferenceWritableKeyPath 4; -1: none of the library's, whatever its name. */
int tc_keypath_rank(const TcContext *ctx, const TcType *type);
TcType *tc_mk_keypath_type(TcContext *ctx, const char *name, TcType *root, TcType *val);
/* The class of a key path of this type: itself, or the bound of a K: KeyPath<Root, Value>. */
TcType *tc_keypath_class(TcContext *ctx, TcType *path);
TcType *tc_declared_subscript(TcContext *ctx, TcType *base, const AstCallArg *args,
                                   uint32_t count, SrcLoc loc, TcType *expected,
                                   TcIndexSelection *capture, bool allow_fallback);
bool tc_unbounded_range_arg(const AstCallArg *args, uint32_t count);
TcType *tc_collection_position(TcContext *ctx, const AstExpr *arg, TcType *index);
TcType *tc_open_collection(TcContext *ctx, TcType *base);
TcType *tc_indexed_value(TcContext *ctx, TcType *base, const AstCallArg *args, uint32_t count,
                         SrcLoc loc, TcType *expected, TcType *index, TcIndexSelection *capture);
TcType *tc_check_keypath_expr(TcContext *ctx, const AstExpr *expr, TcType *expected);
/* Notes that `made` was checked in place of `expr`, whose base is `base`. NULL: `expr` itself was. */
void tc_keep_dynamic(TcContext *ctx, const AstExpr *expr, const AstExpr *base, AstExpr *made);
TcType *tc_dynamic_member(TcContext *ctx, TcType *base, uint32_t tid, const AstKeyPathComp *member, bool is_static,
                          bool is_called, TcType *expected, TcIndexSelection *selection);
TcType *tc_dynamic_subscript(TcContext *ctx, TcType *base, const AstCallArg *args, uint32_t count, SrcLoc loc,
                             TcType *expected, TcIndexSelection *selection);
TcType *tc_append_keypath(TcContext *ctx, TcType *base, const AstExpr *arg);

/* typecheck_pattern.c */
TcType *tc_iteration_element(TcContext *ctx, TcType *seq);
TcType *tc_async_iteration_element(TcContext *ctx, TcType *seq);
void tc_check_iteration_pattern(TcContext *ctx, const AstPattern *pat, TcType *type);
void tc_bind_pattern(TcContext *ctx, const AstPattern *pat, TcType *ty, bool is_mut,
                     bool is_case_pat);
void tc_fix_names(TcContext *ctx);
void tc_check_conditions(TcContext *ctx, const AstCondition *conds, uint32_t count);
bool tc_init_switch_unmatched(TcContext *ctx, const AstStmt *s, TcType *subject);

/* typecheck_stmt.c */
bool tc_stmts_definitely_return(TcContext *ctx, AstStmt *const *stmts, uint32_t count);
void tc_check_computed_getter_body(TcContext *ctx, const AstDecl *decl, const AstAccessor *acc,
                                   StrView name, TcType *prop_ty);
TcType *tc_check_binding_value(TcContext *ctx, const AstPatternBinding *b, TcType *hint);
/* The type of a lazy property without annotation (AstPatternBinding.typed_by_getter), open until its value is looked at. */
TcType *tc_open_lazy_type(TcContext *ctx, const AstDecl *lazy);
void tc_check_var_decl(TcContext *ctx, const AstDecl *decl, bool is_global);
/* A default that serves for every T, such as `[]` for [T], says nothing about T. */
bool tc_fits_as_written(TcContext *ctx, const AstExpr *value, TcType *want);
/* The defaults of the values of a case. */
void tc_check_case_defaults(TcContext *ctx, const TcMemberDef *member, uint32_t owner_idx);
void tc_check_func_body(TcContext *ctx, const AstDecl *decl, TcType *ret_ty,
                        TcFuncParamInfo *params, uint32_t param_count,
                        TcGenParamInfo *gen_params, uint32_t gen_param_count,
                        TcType *self_ty, uint32_t owner_idx, bool is_mutating, bool is_init);
void tc_check_stmt(TcContext *ctx, const AstStmt *s);
/* typecheck_interp.c: the type of an interpolated string, for a checker with the option `interpolate`. */
TcType *tc_check_interpolation(TcContext *ctx, const AstExpr *e, TcType *expected);
bool tc_takes_interpolation(TcContext *ctx, TcType *type);      /* `type` resolved: can "a\\(x)" be one? */
/* False: something that a statement further out settles is still open. */
bool tc_finish_interpolation(TcContext *ctx, const AstExpr *e, TcType *type);
/* Has the string or the use of a macro finished when the statement around it has settled everything else. */
/* A macro as the function that a use of it calls, `#name`. */
const AstDecl *tc_macro_function(TcContext *ctx, const AstDecl *macro);
/* `#name(...)` with pound.choices: checks the arguments and enters which macro is meant. */
void tc_check_macro_decl(TcContext *ctx, AstExpr *use);
void tc_check_after_statement(TcContext *ctx, const AstExpr *e, TcType *type);
/* What belongs to the expression around a string or a macro does not count for what is made of it. */
typedef struct TcAround {
    const TcSettled *settled;
    const struct TcTriedArgs *tried;
    const AstExpr *current;
    struct TcBuild *building;
    TcClosureUse closure_use;
    bool chain_base;
} TcAround;
TcAround tc_set_aside(TcContext *ctx);
void tc_take_back(TcContext *ctx, const TcAround *a);
/* The callee of a call that makes a `type`, where `e` stands. */
AstExpr *tc_type_callee(TcContext *ctx, const AstExpr *e, TcType *type);
/* typecheck_macro.c */
/* For what ast_is_object_literal names: a call of the init of its protocol, on the type that the place wants or its default. */
TcType *tc_check_object_literal(TcContext *ctx, const AstExpr *e, TcType *expected);
void tc_hoist_macro(TcContext *ctx, const AstDecl *d);
TcType *tc_check_macro(TcContext *ctx, const AstExpr *e, TcType *expected);
bool tc_finish_macro(TcContext *ctx, const AstExpr *e, TcType *type);      /* false: as tc_finish_interpolation */
void tc_check_stmts(TcContext *ctx, AstStmt *const *stmts, uint32_t count);

/* typecheck_decl.c */
void tc_hoist_type_members(TcContext *ctx, uint32_t td_idx,
                           AstDecl *const *members, uint32_t member_count,
                           bool is_extension);
uint32_t tc_hoist_type_header(TcContext *ctx, const AstDecl *d, uint32_t outer);
void tc_hoist_local_type(TcContext *ctx, const AstDecl *d);
void tc_hoist_local_members(TcContext *ctx, AstStmt *const *stmts, uint32_t count);
void tc_check_local_type(TcContext *ctx, const AstDecl *d);
bool tc_in_local_type(const TcContext *ctx, uint32_t tid);
uint32_t tc_hoist_files(TcContext *ctx, const SourceFile *const *files, size_t count, uint32_t first_file);
uint32_t tc_infer_stored_types(TcContext *ctx, uint32_t tid);
TcType *tc_check_property_value(TcContext *ctx, const TcMemberDef *m, const AstPatternBinding *b, TcType *hint);
static inline bool tc_without_self(const TcContext *ctx) {
    return ctx->initial.kind && ctx->initial.owner == ctx->cur_owner_idx;
}
void tc_check_dynamic_self(TcContext *ctx, SrcLoc loc);
uint32_t tc_infer_properties(TcContext *ctx);
void tc_check_member_bodies(TcContext *ctx, uint32_t td_idx);
void tc_check_member_bodies_for_file(TcContext *ctx, uint32_t td_idx, uint32_t file_idx);
void tc_check_member_init(TcContext *ctx, uint32_t td_idx, uint32_t mem_idx, TcType *self_ty, bool lazy_prop);
/* One member, whose ast_decl can be another tree of it than the entry of its type has. */
void tc_check_member_body(TcContext *ctx, const TcMemberDef *member);
void tc_check_recursive_value_types(TcContext *ctx);
void tc_check_synthesized_conformances(TcContext *ctx);
bool tc_implicitly_sendable(TcContext *ctx, uint32_t tid, uint32_t depth);

/* typecheck_rules.c */
void tc_check_reference_ownership(TcContext *ctx, uint64_t mods, const AstType *written, TcType *type, SrcLoc loc);
void tc_check_declaration_rules(TcContext *ctx);

/* typecheck_effects.c */
bool tc_is_existential(TcContext *ctx, TcType *ty);
bool tc_is_any_hashable(const TcContext *ctx, const TcType *ty);
TcType *tc_error_existential(TcContext *ctx);
/* The name of an attribute, without the `@`: MainActor, or with its module as interfaces write it. */
bool tc_names_main_actor(StrView name);
TcType *tc_global_actor(TcContext *ctx, StrView name);
/* DispatchQueue.main.async { } runs its function on the main actor. */
void tc_give_main_queue(TcContext *ctx, const AstExpr *base, TcSpecCand *cands, uint32_t count);
/* The name after the @, without the module in front: @_Concurrency.MainActor is MainActor. */
StrView tc_attribute_name(TcContext *ctx, const AstAttr *attr);
void tc_set_thrown(TcContext *ctx, TcType *fn, TcType *thrown);
void tc_describe_function(TcContext *ctx, TcType *fn, const AstDecl *d);
void tc_describe_candidate(TcContext *ctx, TcType *fn, const TcSpecCand *cand, const TcSubst *sub);
void tc_call_function_value(TcSpecCand *cand, const TcType *fn);
const AstAccessor *tc_getter(const AstDecl *d, StrView name);
bool tc_sets_elsewhere(const AstDecl *d, StrView name);

/* typecheck_accessor.c */
bool tc_accessor_reads(const AstAccessor *a);
bool tc_accessor_writes(const AstAccessor *a);
bool tc_accessor_mutates(const AstAccessor *a);
bool tc_binding_writable(const AstPatternBinding *b);
bool tc_subscript_writes(const AstDecl *d);
/* Empty for an accessor without a parameter. */
StrView tc_accessor_parameter(const AstAccessor *a);
TcType *tc_inline_array_element(TcContext *ctx, TcType *want, uint32_t n, SrcLoc loc);
/* The library type of that name, or an unknown type without an image. */
TcType *tc_image_swift_type(TcContext *ctx, const char *name, TcType **args, uint32_t count);
/* typecheck_pointer.c */
bool tc_is_pointer_parameter(TcContext *ctx, TcType *want);
bool tc_pointer_argument(TcContext *ctx, TcType *have, TcType *want, bool place, bool autoclosure, bool to_c, int32_t *cost);
/* typecheck_call.c: a function of C, which takes more pointers. */
bool tc_is_of_header(const TcContext *ctx, const TcSpecCand *cand);
TcType *tc_accessor_result(TcContext *ctx, const AstAccessor *a, TcType *value, TcBodyWords *words);
void tc_check_accessor_body(TcContext *ctx, const AstDecl *decl, const AstAccessor *a, StrView name, TcType *type);
/* `yield x` and `discard self`, which the tree keeps as calls. False if it is another expression. */
bool tc_check_word_stmt(TcContext *ctx, const AstExpr *e);
/* typecheck_unused.c */
void tc_check_ignored(TcContext *ctx, const AstExpr *e);
void tc_check_self_assignment(TcContext *ctx, const AstExpr *assignment);
bool tc_is_asynchronous(const TcContext *ctx, uint32_t tid);
TcEffect tc_failure(TcContext *ctx, TcType *type, TcType **error);
void tc_note_thrown(TcContext *ctx, TcType *type);
void tc_bind_failure(TcContext *ctx, const TcSpecCand *cand, const TcSubst *sub);
void tc_note_getter(TcContext *ctx, const TcDeclRef *ref);
void tc_seed_thrown(TcContext *ctx, const TcSpecCand *cand, const TcSubst *sub, const AstCallArg *args,
                    uint32_t n, const AstTrailingClosure *trailing, const uint32_t *map, uint32_t count);
void tc_settle_thrown(TcContext *ctx, const TcSpecCand *cand, const TcSubst *sub, TcType *const *actual,
                      const uint32_t *map, uint32_t count);
void tc_record_effects(TcContext *ctx, const TcSpecCand *cand, const TcSubst *sub,
                       const AstExpr *const *args, const uint32_t *map, uint32_t count);
bool tc_throws_nothing(const TcContext *ctx, const AstExpr *e);
bool tc_catches_everything(const AstStmt *s);
bool tc_error_cannot_be(const TcContext *ctx, const TcType *from, const TcType *to);
void tc_closure_effects(const AstExpr *closure, bool *throws, bool *async);
TcType *tc_caught_error_type(TcContext *ctx, const AstStmt *s, const TcThrown *t);

/* typecheck_model.c */
TcType *tc_with_exist(TcContext *ctx, TcType *ty, uint8_t marks);
TcType *tc_mark_written_existentials(TcContext *ctx, const AstType *written, TcType *ty);
TcType *tc_compose_types(TcContext *ctx, TcType *const *items, uint32_t count, uint8_t marks);
TcType *tc_resolve_composition(TcContext *ctx, const AstType *at);
TcType *tc_parse_composition(TcContext *ctx, StrView text, const TcGenParamInfo *gens, uint32_t gen_count);
bool tc_is_protocol_self(const TcContext *ctx, const TcType *ty); /* Self inside a protocol */
/* Whether the type of a parameter starts with `inout`. */
bool tc_written_inout(const AstType *type);

/* Compound syntax alone does not require a writable operand. A resolved
 * operator can take a value on the left, even for a name such as +=. */
static inline bool tc_value_left_operand(const AstDecl *d) {
    return d && d->kind == DECL_FUNC && d->as.func_decl.param_count == 2 &&
           d->as.func_decl.params[0].type && !tc_written_inout(d->as.func_decl.params[0].type);
}

void tc_function_facts(const AstType *at, TcType *fn);
uint32_t tc_bound_typedef(TcContext *ctx, const AstType *bound);
/* The definition of the composition of these protocols and at most one class. */
uint32_t tc_composed_typedef(TcContext *ctx, const uint32_t *parts, uint32_t count);
uint32_t tc_bound_parts(TcContext *ctx, const AstType *bound, const AstType **out, uint32_t count, uint32_t limit);
/* What stands in `actual` where `pattern` has the generic parameter `id`. */
bool tc_optional_requirement(TcContext *ctx, const TcMemberDef *ms, uint32_t count, uint32_t tid);
TcType *tc_open_owner(TcContext *ctx, TcType *owner, uint32_t tid);
TcType *tc_collection_member(TcContext *ctx, uint32_t owner, StrView name);
TcType *tc_witness_argument(TcContext *ctx, TcType *pattern, TcType *actual, uint32_t id, unsigned depth);
/* A type or alias written inside `owner` itself. */
bool tc_own_nested_type(TcContext *ctx, uint32_t owner, StrView name, TcNameRef *out);
uint32_t tc_primary_names(TcContext *ctx, const AstType *bound, StrView out[TC_MAX_PRIMARY]);
TcType *tc_requirement_subject(TcContext *ctx, TcType *ty, uint32_t proto, const AstType *at);
void tc_apply_body_bounds(TcContext *ctx, const AstWhereClause *where);
/* While a signature is read: `where C: P` says of C what `<C: P>` does, so that the members of C mean the same type. */
void tc_note_bounds(TcContext *ctx, const AstWhereClause *where);
TcType *tc_signature_type(TcContext *ctx, const AstType *at, TcGenParamInfo *gps, uint32_t count);
void tc_imply_bounds(TcContext *ctx, TcGenParamInfo *gps, uint32_t count, TcType *ty, unsigned depth);
void tc_imply_class_bounds(TcContext *ctx, TcGenParamInfo *gps, uint32_t count, const AstWhereClause *where);
TcType *tc_body_type(TcContext *ctx, TcType *ty);
TcType *tc_resolve_bound_type(TcContext *ctx, const AstType *part, const AstType *at);
TcType *tc_enter_bounds(TcContext *ctx, TcBodyScope *saved, TcType *self, uint32_t *owner,
                        const AstWhereClause *extension, const TcGenParamInfo *gens, uint32_t gen_count,
                        const AstWhereClause *where);
void tc_leave_bounds(TcContext *ctx, const TcBodyScope *saved);
void tc_assume_signature(TcContext *ctx, const TcFuncParamInfo *params, uint32_t count, TcType *ret, bool infers);
uint32_t tc_protocol_primary(TcContext *ctx, uint32_t idx, uint32_t args, StrView out[TC_MAX_PRIMARY]);
TcType *tc_superclass(TcContext *ctx, uint32_t idx);
/* All the arguments of a specialization, or false if a single substitution cannot hold them. */
TcType *tc_declaring_class(TcContext *ctx, TcType *receiver, const TcMemberDef *m);
void tc_receiver_args(TcContext *ctx, TcType *receiver, uint32_t tid, TcTypeArgs *args);
void tc_receiver_subst(TcContext *ctx, TcSubst *sub, TcType *receiver, uint32_t tid, const TcMemberDef *m);
void tc_find_bound(TcContext *ctx, const AstType *bound);
TcType *tc_inherited_type(TcContext *ctx, const TcMemberDef *m);
void tc_inherit_signature(TcContext *ctx, TcMemberDef *m, uint32_t subclass);
void tc_seen_from_subclass(TcContext *ctx, TcMemberDef *m, uint32_t subclass);
TcType *tc_as_superclass(TcContext *ctx, TcType *ty, uint32_t target);
uint32_t tc_library_superclass(TcContext *ctx, uint32_t tid);
bool tc_header_may_overload(TcContext *ctx, const TcSpecCand *cands, uint32_t count, const char *name);
typedef struct TcOpaqueHole {
    TcType *var;
    TcType *bound;
} TcOpaqueHole;
bool tc_same_hidden(const TcContext *ctx, const TcOpaque *a, const TcOpaque *b);
TcType *tc_mk_opaque(TcContext *ctx, TcType *bound, const AstType *syntax);
TcType *tc_open_return_opaque(TcContext *ctx, TcType *ret, TcOpaqueHole *holes, uint32_t *count, uint32_t max);
bool tc_check_return_opaque_holes(TcContext *ctx, const TcOpaqueHole *holes, uint32_t count);
const TcOpaque *tc_subst_opaque(TcContext *ctx, const TcOpaque *opaque, const TcSubst *s, uint32_t depth);
void tc_open_opaque_params(TcContext *ctx, const AstDecl *d, TcGenParamInfo **gens, uint32_t *count);
TcParamFacts tc_param_facts(TcContext *ctx, const AstType *at, TcType *ty, bool variadic);
TcParamFacts tc_param_facts_text(TcContext *ctx, StrView text, TcType *ty, bool variadic);
void tc_place_gens(TcContext *ctx, const TcGenParamInfo *outer, uint32_t outer_count, const TcGenParamInfo *gps, uint32_t count);
void tc_mark_pack(TcContext *ctx, uint32_t id);
void tc_place_member(TcContext *ctx, uint32_t id, const TcProjection *projection, const TcAssociated *associated);
void tc_note_associated(TcContext *ctx, uint32_t id, const TcAssociated *associated);
void tc_note_primary(TcContext *ctx, uint32_t id, StrView name);


/* typecheck_isolation.c */
typedef struct TcIsolationMap TcIsolationMap;
TcIsolationMap *tc_isolation_map(TcContext *ctx, const SourceFile *const *files, size_t count);
void tc_isolation_map_add_typedefs(TcContext *ctx, TcIsolationMap *map, uint32_t from);
bool tc_is_script(const TcIsolationMap *map);
bool tc_script_is_on_main(const TcIsolationMap *map);
bool tc_may_be_script(const TcIsolationMap *map);
TcType *tc_main_actor(TcContext *ctx);
bool tc_written_isolation(TcContext *ctx, const AstAttrList *attrs, uint64_t mods, TcIsolation *out);
const AstParam *tc_isolated_parameter(const AstDecl *d);
TcIsolation tc_declared_isolation(TcContext *ctx, TcIsolationMap *map, const AstDecl *d);
TcIsolation tc_library_isolation(TcContext *ctx, const TcDeclRef *ref);
void tc_note_local_type(TcIsolationMap *map, const AstDecl *d, const TcIsolation *around);
bool tc_declared_in(const TcIsolationMap *map, const AstDecl *d, uint32_t *owner, uint32_t *file);
void tc_add_isolation(TcContext *ctx, TcIsolationMap *map, const AstDecl *d, TcIsolation isolation);
bool tc_same_actor(const TcIsolation *a, const TcIsolation *b);
bool tc_is_stored(const AstDecl *d);
bool tc_is_actor_type(TcContext *ctx, uint32_t tid);
bool tc_demands_sendable(TcContext *ctx, uint32_t protocol);

/* ---- typecheck_once.c: answers that need each other ---- */

/* What was found out, or how: TC_ONCE_ASK: nothing yet, or drop it. AROUND: it is being worked out around this place. */
typedef enum TcOnceState { TC_ONCE_ASK, TC_ONCE_KNOWN, TC_ONCE_AROUND, TC_ONCE_YES, TC_ONCE_NO, TC_ONCE_UNKNOWN } TcOnceState;
typedef struct TcOnceStep { uint32_t key, first, leans_on; } TcOnceStep;

/* ASK: call tc_once_begin, work it out, call tc_once_end. KNOWN: *answer is what tc_once_end was given. */
TcOnceState tc_once_known(TcContext *ctx, TcOnce *s, uint32_t key, uint8_t *answer);
TcOnceStep tc_once_begin(TcContext *ctx, TcOnce *s, uint32_t key);
/* `kind`: YES, it may stand on what is around it being true; NO, it needs nothing; UNKNOWN; ASK: forget it. */
void tc_once_end(TcContext *ctx, TcOnce *s, const TcOnceStep *step, uint8_t answer, TcOnceState kind);

/* typecheck_sendable.c */
TcEffect tc_sendable(TcContext *ctx, TcIsolationMap *map, TcType *type, bool written);
void tc_check_sendable_type(TcContext *ctx, TcIsolationMap *map, const AstDecl *d, uint32_t tid);

/* typecheck_flow.c */
void tc_check_flow(TcContext *ctx, const SourceFile *const *files, size_t count);
void tc_check_flow_file(TcContext *ctx, uint32_t file_idx);
/* How many parameters are named, or how many of $0, $1, ... are used. */
uint32_t tc_closure_takes(const AstExpr *closure);

/* typecheck_ref.c */
void tc_record_decl(TcContext *ctx, const AstExpr *expr, TcDeclRef ref);
void tc_record_type_of(TcContext *ctx, const AstExpr *expr, const TcSymbol *fn, TcType *value, TcType *result);
void tc_record_call_decl(TcContext *ctx, const AstExpr *expr, const TcSpecCand *cand,
                         TcType *const *params);
TcDeclRef tc_member_ref(TcContext *ctx, const TcMemberDef *m);
TcDeclRef tc_symbol_ref(const TcSymbol *sym);
TcDeclRef tc_type_ref(const TcContext *ctx, uint32_t tid);
TcDeclRef tc_named_ref(TcDeclRefKind kind, StrView name);

/* typecheck_index.c */
typedef struct TcCheckMark {
    uint64_t want;
    TcType *type;
    int32_t cost;
    uint32_t open_reads, overloads, dots, proto_defaults, omitted, diags, thrown;
    bool had_error;
} TcCheckMark;

void tc_note_read(TcContext *ctx, const TcSymbol *sym, bool in_env);
/* True if the outcome is known already; it is then in mark->type. */
const AstExpr *tc_used_base(const AstExpr *use, bool *optional);
const AstExpr *tc_unwrap_parens(const AstExpr *e);
bool tc_begin_check(TcContext *ctx, const AstExpr *expr, TcType *expected, TcCheckMark *mark);
void tc_end_check(TcContext *ctx, const AstExpr *expr, TcType *type, const TcCheckMark *mark);

uint64_t tc_miss_key(const TcContext *ctx, StrView module, StrView outer, StrView name);
bool tc_is_miss(const TcContext *ctx, uint64_t key);
void tc_add_miss(TcContext *ctx, uint64_t key);
/* What a library member was read as, or NULL. */
const TcMemberDef *tc_read_member(const TcContext *ctx, const void *entry, uint32_t owner, const TcType *self);
void tc_keep_member(TcContext *ctx, const void *entry, uint32_t owner, const TcType *self, const TcMemberDef *def);
/* The shared object for a type, which nobody may change. */
TcType *tc_intern(TcContext *ctx, const TcType *type);
uint64_t tc_type_shape(const TcContext *ctx, TcType *ty, bool trial_ok, unsigned depth);
void tc_note_shape(const TcContext *ctx, TcType *ty);
void tc_bind_nominal(TcContext *ctx, TcType *type, uint32_t tid);
/* A copy that its maker may still change. */
TcType *tc_own(TcContext *ctx, const TcType *type);

uint32_t tc_first_type_named(const TcContext *ctx, StrView name);
uint32_t tc_next_member_named(TcTypeDef *td, StrView name, uint32_t from);
void tc_free_member_names(TcTypeDef *td);
uint32_t tc_next_type_named(const TcContext *ctx, StrView name, uint32_t after);
TcSymbol *tc_first_symbol_named(const TcContext *ctx, const TcScope *scope, StrView name);
TcSymbol *tc_next_symbol_named(const TcContext *ctx, const TcScope *scope, const TcSymbol *sym);
uint32_t tc_type_of_entry(const TcContext *ctx, TcTableKind table, uint32_t entry);
void tc_set_type_of_entry(TcContext *ctx, TcTableKind table, uint32_t entry, uint32_t type);
void tc_free_indexes(TcContext *ctx);
const TcOpaque *tc_opaque_base_find(const TcContext *ctx, const TcType *base, StrView member);
void tc_opaque_base_insert(TcContext *ctx, const TcOpaque *entry);
const TcOpaque *tc_opaque_args_find(const TcContext *ctx, const TcOpaque *place,
                                    TcType *const *args, uint32_t count, uint64_t hash);
void tc_opaque_args_insert(TcContext *ctx, const TcOpaque *entry);

/* typecheck_walk.c: calls the hooks in source order. An `enter` hook that
 * returns false skips the node, its children and its `leave` hook. */
typedef struct TcWalker {
    void *data;
    bool (*enter_expr)(void *data, const AstExpr *e);
    void (*leave_expr)(void *data, const AstExpr *e);
    bool (*enter_stmt)(void *data, const AstStmt *s);
    void (*leave_stmt)(void *data, const AstStmt *s);
    bool (*enter_decl)(void *data, const AstDecl *d);
    void (*leave_decl)(void *data, const AstDecl *d);
    /* `var` is the property or subscript that the accessor belongs to. */
    void (*enter_accessor)(void *data, const AstDecl *var, const AstAccessor *a);
    void (*leave_accessor)(void *data, const AstDecl *var, const AstAccessor *a);
    const TcContext *made;         /* set: what the checker put in place of an expression is walked instead of it */
    bool no_accessors;             /* a variable is only its initial values: what its accessors do belongs to them */
} TcWalker;

void tc_walk_expr(const TcWalker *w, const AstExpr *e);
void tc_walk_stmt(const TcWalker *w, const AstStmt *s);
void tc_walk_decl(const TcWalker *w, const AstDecl *d);
void tc_walk_pattern(const TcWalker *w, const AstPattern *p);

/* typecheck_facts.c: what later stages ask beyond types and declarations. These record what only
 * the check itself knows. */
void tc_record_wanted(TcContext *ctx, const AstExpr *expr, TcType *type);
void tc_record_for_in(TcContext *ctx, const AstPattern *pattern, TcType *sequence, TcType *element);

#endif
