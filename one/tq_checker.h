/*
 * tq_checker.h: shared by the files that answer the questions of tq.h from the type checker. Nobody else includes it.
 *
 *   tq_checker.c          opening the checker, the table of answers, gaps
 *   tq_types.c            the checker's types and declarations as Ty and Dcl, substitutions
 *   tq_checker_walk.c     one pass over a file: where every expression stands and which local variable a name means
 *   tq_checker_expr.c     types, references, calls, literals, wanted types
 *   tq_sendable.c         whether the values of a type can be shared
 *   tq_checker_body.c     closures, bodies, patterns, loops, errors, isolation, key paths
 *
 * How an answer comes about. The checker names the declaration of a use; its type is then worked out again from the
 * Dcl, because the checker's own types lack thrown types, isolation and conventions. The type that the checker found is
 * compared with that. When both know something and it differs, the answer is "not known".
 */
#ifndef RAPIDC_ONE_TQ_CHECKER_H
#define RAPIDC_ONE_TQ_CHECKER_H

#include "tq.h"
#include "typecheck.h"

/* ---- Pointers to records ---- */

typedef struct TqMap {
    const void **keys;
    void **values;
    uint32_t count, cap;            /* cap: a power of two or 0 */
} TqMap;
void *tq_map_get(const TqMap *m, const void *key);
void tq_map_put(Arena *arena, TqMap *m, const void *key, void *value);

typedef struct TqNames {            /* text to the newest record of that name */
    struct TqName { StrView name; void *value; } *items;
    uint32_t count, cap;
} TqNames;
struct TqName *tq_name(Arena *arena, TqNames *n, StrView name);     /* makes the entry */
void *tq_name_get(const TqNames *n, StrView name);

/* ---- The checker of the module ---- */

typedef struct TqOperator {
    const AstDecl *decl;
    const struct TqOperator *next;  /* of the same name */
} TqOperator;

typedef struct TqOpaque {           /* where a `some P` of the source is written */
    const AstDecl *decl;
    uint32_t sub;
    uint32_t index;                 /* which `some` of the result, or of the parameters */
    bool in_params;
} TqOpaque;

typedef struct TqGlobal { const AstDecl *decl; uint32_t count; } TqGlobal;

typedef struct TqModule {
    Arena *arena;
    bool failed;
    const OneOptions *options;      /* of the module whose files were checked, see dcl_options_of */
    const char *name;               /* of the module whose files were checked, which the checker does not say */
    TcContext *tc;
    SdkSwiftV2 *sdk;                /* the older table the checker reads; NULL: none */
    bool ok;                        /* false: no body of the module has answers */
    const char *why;
    TqNames operators;              /* TqOperator: the operator functions that the module declares, the newest first */
    TqNames globals;                /* TqGlobal: variables at top level */
    TqMap opaques;                  /* AstType of `some P` -> TqOpaque */
    ONE_VEC(const TcDiag *) errors;
} TqModule;
/* NULL after a refusal. */
TqModule *tq_module(OneCx *cx);
/* For macros of which only one is meant: takes the errors at a place out of the list, and gives the first one between two places. */
bool tq_opens(OneCx *cx);
void tq_forget_errors(OneCx *cx, uint32_t file, uint32_t line, uint32_t col);
const char *tq_error_between(OneCx *cx, uint32_t file, SrcLoc from, SrcLoc to, SrcLoc *at);
/* Enters the `some P` in the result type of a declaration, as all those of the source are. */
void tq_note_result(TqModule *mod, const AstDecl *decl, uint32_t sub, const AstType *result);

/* ---- One file ---- */

/* The question an expression without an answer failed on, for the report. */
typedef enum TqAsk {
    TQ_ASK_TYPE = 0, TQ_ASK_WANT, TQ_ASK_REF, TQ_ASK_CALL, TQ_ASK_CLOSURE, TQ_ASK_BODY, TQ_ASK_LITERAL, TQ_ASK_KEY_PATH,
    TQ_ASK_PATTERN, TQ_ASK_FOR_IN, TQ_ASK_COUNT
} TqAsk;

typedef enum TqRole {               /* what the parent does with an expression */
    TQ_ROLE_PLAIN = 0,              /* wants what it is: base, callee, operand of `try`, a statement */
    TQ_ROLE_ARG,                    /* `index`: number in the written order, trailing closures last */
    TQ_ROLE_BINDING,                /* initial value: `var` or `binding` says of what */
    TQ_ROLE_BOOL,
    TQ_ROLE_RESULT,                 /* of the body around it */
    TQ_ROLE_ASSIGNED,               /* the right side of `=` */
    TQ_ROLE_ELEMENT, TQ_ROLE_KEY, TQ_ROLE_VALUE,
    TQ_ROLE_TUPLE,                  /* `index`: element */
    TQ_ROLE_BRANCH,                 /* of ?:, `if` and `switch`: wants what the whole is */
    TQ_ROLE_CAST, TQ_ROLE_THROWN,
    TQ_ROLE_UNWRAPPED,              /* of `if let x: T = e`: wants a T?, and `annotation` is T */
    TQ_ROLE_UNKNOWN,                /* nobody has worked out what the place wants */
} TqRole;

typedef enum TqState { TQ_UNASKED = 0, TQ_BUSY, TQ_DONE } TqState;

typedef struct TqVar TqVar;
typedef struct TqBodyRec TqBodyRec;
typedef struct TqPlace TqPlace;

/* What a closure is before its body is looked at: all but what it throws. */
typedef struct TqShape {
    TyFunc func;
    DclIso iso;
    const Ty *want_thrown;          /* contextual thrown type of the closure's place, if non-Never */
    bool inherits, keeps, from_caller;    /* the actor of the code around it; as in TqClosure */
    bool checks, older;             /* checks_actor and older in TqClosure */
    bool concurrent;                /* written `@concurrent`: async, and on no actor wherever it stands */
} TqShape;

/* A type argument of a call that is an existential which no argument has: only the place around the call can show it. */
typedef struct TqOpenArg TqOpenArg;
struct TqOpenArg {
    const Ty *param;
    bool apart;                     /* values of two types without anything in common are given for it, or the checker decided by the
                                     * measured rule that the place says it */
    const TqOpenArg *next;
};

typedef struct TqNode {
    const AstExpr *expr;
    struct TqNode *parent;          /* NULL: the expression stands in a statement or declaration */
    struct TqNode *stands_for;      /* of the subscript that a member found at run time means: that member, whose place it has */
    const TqPlace *place;
    uint32_t number, end;           /* in TqFile.nodes; what is inside it stands from the one behind it up to `end` */
    TqRole role;
    uint32_t index;
    const AstDecl *binding_decl;    /* BINDING of a `let`, `var` or property */
    const AstType *annotation;      /* BINDING and UNWRAPPED: written type, or NULL */
    TqVar *var;                     /* the local variable this name means */
    TqVar *self_var;                /* the local that `self` means, written or left out: a capture or `guard let self` */
    bool other_self;                /* without a written base: the local `self` around it is one for which stock wants the base */
    uint8_t chain;                  /* a `?` in the chain up to here: 0 not looked, 1 no, 2 yes */
    uint8_t written_type;           /* tq_is_written_type: 0 not looked, 1 no, 2 yes */
    const uint32_t *to_param;       /* of a call: argument in written order -> parameter; of a tuple: element -> that of the
                                     * tuple that is wanted */
    uint32_t to_param_count;
    uint32_t applied_callback;      /* callback supplying the result of an immediate application, written index plus one */
    bool awaited;                   /* inside an `await` of the same body, or in the value of an `async let` */
    bool tried;                     /* inside a plain `try` of the same body */
    bool guarded_try;               /* inside `try?` or `try!` */
    bool settled;                   /* tq_final_type has looked at it */
    bool may_hide_self;             /* of a call: a closure or a literal gives a T that is made of the class around it */
    bool taken_apart;               /* `if let (a, b) = f()`: stock gives the call the labels of the pattern */
    bool only_named;                /* inside `#selector`: nothing there is read or called */
    bool in_type;                   /* part of a type that is written like a value; set when the gaps are counted */
    const char *reasons[TQ_ASK_COUNT];      /* why an answer is missing, kept for later questions */

    TqState type_state, want_state, ref_state, call_state, lit_state, closure_state, kp_state, shape_state;
    const TqShape *shape;
    const Ty *type, *want;
    const TqRef *ref;
    const TqCall *call;
    const TqOpenArg *open_args;
    const TqLiteral *literal;
    const TqClosure *closure;
    const Ty *cast_to;              /* of `Int8(5)` */
    const TqKeyPath *key_path;
    const Ty *path_type;            /* of the key path in its place: it can be less than its parts allow */
    /* `[i]` in a key path is a node of its own, with a subscript that has no callee. */
    const Ty *part_base;            /* what it is asked of, once the parts before it are known */
} TqNode;

typedef enum TqVarKind {
    TQ_VAR_BINDING = 0,             /* `let a = ..` in a body */
    TQ_VAR_PARAM,                   /* of a function or accessor */
    TQ_VAR_CLOSURE_PARAM,
    TQ_VAR_CAPTURE,
    TQ_VAR_PATTERN,                 /* conditions, cases, loops, catches */
    TQ_VAR_IMPLICIT,                /* error, newValue, oldValue */
    TQ_VAR_MATCHED,                 /* the value that an expression pattern is compared with */
} TqVarKind;

struct TqVar {
    TqVarKind kind;
    StrView name;
    SrcLoc loc;
    bool is_let;
    bool is_element;                /* PATTERN: of a `for`, which is `loop` */
    const AstStmt *loop;
    const TqPlace *place;           /* where it is declared */
    const AstDecl *decl;            /* BINDING; PARAM: the function */
    uint32_t sub;                   /* BINDING: number of the name in `decl`; params: number of the parameter */
    const AstPatternBinding *binding;
    uint32_t binding_index;
    const AstPattern *pattern;      /* the PAT_IDENT */
    const AstExpr *written;         /* the name, where the parser made an expression of the pattern */
    const AstExpr *closure;         /* CLOSURE_PARAM, CAPTURE */
    const AstCaptureItem *capture;
    TqVar *hides;                   /* the variable with the same name around it */
    TqVar *outer;                   /* of `[x]` and `if let x`, which name no value: the variable x around it */
    const AstStmt *caught;          /* IMPLICIT error: the `do` */
    const AstExpr *unwraps;         /* PATTERN: `if let` of a name or of a tuple of names: the Optional */
    const AstPattern *whole;        /* with `unwraps`: the pattern that takes what is in it, `sub` is the number of the name */
    const void *symbol;             /* TcDeclRef.binding of the first use: all others must agree */
    uint32_t block_id;              /* block that declared this binding; 0 outside statement blocks */

    TqState state, dcl_state;
    const Ty *type;
    const char *why, *dcl_why;      /* where `type` or `dcl` is NULL */
    const Dcl *dcl;
};

/* A function, accessor, initial value, default argument or closure: what decides `self`, results and isolation. */
struct TqPlace {
    const TqPlace *outer;           /* of a closure or a local declaration */
    const AstDecl *owner_ast;
    uint32_t sub;
    const AstAccessor *accessor;
    const AstExpr *closure;
    bool is_default;                /* the default of parameter `param` */
    bool is_initial;                /* the initial value of a variable */
    uint32_t param;
    const AstStmt *handler;         /* the `do` with catches around it, as far as it is in the same body */
    bool in_child;                  /* in the value of an `async let`, which is in the same body here */
    bool in_local_type;             /* inside a type declared in a function body */
    const TqPlace *body;            /* the same place without handlers and children */
    uint32_t in_repeat;             /* inside `repeat x`: the number of its current element, plus one */
    TqBodyRec *rec;
    /* Filled in on first use, in `body` only. */
    bool resolved;
    const Dcl *owner;
    const char *why;                /* no owner */
    const GenSig *sig;
    const Ty *self_type;            /* type of the value `self`, NULL if there is none */
};

struct TqBodyRec {
    const TqPlace *place;
    uint32_t first, last;           /* its expressions in TqFile.nodes */
    uint32_t first_pattern, last_pattern, first_loop, last_loop;
    uint32_t line_from, line_to;
    const char *wrong;              /* the error that the checker reported in it, NULL if none */
    uint32_t wrong_from, wrong_to;  /* all of them, in TqFile.errors */
    TqBodyRec *next;                /* of the same declaration */
    bool counted;
    uint32_t gaps;
    SrcLoc gap_loc;
    const char *gap_why;                /* of the first gap */
};

typedef struct TqPatternRec {
    const AstPattern *pattern;
    const TqPlace *place;
    TqVar *var;                     /* the name that the pattern is */
    bool binds;                     /* an expression that declares names: `x as T`, `x?` */
    TqNode *match;                  /* `value ~= matched`, NULL if the checker found no comparison */
} TqPatternRec;

typedef struct TqLoopRec { const AstStmt *stmt; const TqPlace *place; } TqLoopRec;

/* A type of the checker as it is read in one body. */
typedef struct TqConverted {
    const TcType *type;             /* NULL: a free place in the table */
    const TqPlace *place;
    uint32_t in_repeat;             /* of the place */
    const Ty *ty;                   /* NULL: not known, then `why` */
    const char *why;
} TqConverted;

typedef struct TqTypes {
    TqConverted *items;
    uint32_t count, cap;            /* cap: a power of two or 0 */
} TqTypes;

typedef struct TqFile {
    bool undecided;                 /* tq_substs failed since something is not known, not since it is wrong */
    OneCx *cx;
    TqModule *mod;
    TqApi api;
    ONE_VEC(TqNode *) nodes;        /* parents first, every body in one piece */
    ONE_VEC(TqBodyRec *) bodies;
    ONE_VEC(TqPatternRec *) patterns;
    ONE_VEC(TqLoopRec *) loops;
    TqMap by_expr, by_pattern, by_stmt, by_loop;
    TqMap by_owner;                 /* Dcl -> the first TqBodyRec that belongs to it */
    TqMap by_type;                  /* AstType written in a body -> TqPlace */
    TqMap locals;                   /* AstDecl in a body -> the TqPlace around it */
    TqMap enclosing;                /* member of a type in a body -> AstDecl of that type */
    TqMap closure_vars;             /* AstExpr of a closure -> TqVars */
    TqMap sites;                    /* AstStmt, AstExpr of a closure, AstPatternBinding -> TqSites */
    TqTypes converted;
    TqMap protocols;                /* Dcl of a type or protocol -> TqProtocols */
    ONE_VEC(const struct TcDiag *) errors;     /* of this file, by line */
    bool *error_said;               /* one for each: bodies may contain each other */
    const char *why;
    uint32_t asked[TQ_ASK_COUNT], missing[TQ_ASK_COUNT];
} TqFile;

/* What can throw inside a `do` with catches, a closure or an `async let`. */
typedef struct TqSites {
    ONE_VEC(TqNode *) uses;         /* under a plain `try` */
    ONE_VEC(const AstStmt *) inner; /* `for try await`, and a `do` that does not catch everything */
    bool throws;                    /* there is a `throw` */
    bool without_try;               /* an `async let`: its uses need no `try` */
} TqSites;

typedef struct TqVars { const TqPlace *place; ONE_VEC(TqVar *) params, captures; } TqVars;

/* Notes the reason and returns NULL. */
const void *tq_unknown(TqFile *f, const char *why);
/* The same with what the declaration itself says about it. */
const void *tq_unknown_dcl(TqFile *f, const Dcl *d, const char *why);
#define TQ_UNKNOWN(f, why) tq_unknown((f), (why))
/* The same for a function that returns whether it knows. */
#define TQ_NO(f, why) (tq_unknown((f), (why)) != NULL)

/* tq_checker.c. Which question is missing most, for the report: the number of the TqAsk. */
/* Keeps the reason of the first time, or brings it back. */
void tq_remember(TqFile *f, TqNode *n, TqAsk what, bool known);
TqBodyRec *tq_body_rec(TqFile *f, const Dcl *owner);     /* the first one; NULL: none in this file */
uint32_t tq_most_missing(const TqApi *api, uint32_t asked[TQ_ASK_COUNT], uint32_t missing[TQ_ASK_COUNT]);
const char *tq_ask_name(TqAsk what);

/* tq_checker_walk.c */
bool tq_walk_file(TqFile *f, const SourceFile *source);
void tq_walk_decl(TqFile *f, const AstDecl *decl);
/* Whether code at `n` may use the setter of the variable `d`, which can be more private than `d`. */
bool tq_may_set(TqFile *f, const TqNode *n, const Dcl *d);
/* An expression of that kind can throw by itself. */
bool tq_may_throw(const AstExpr *e);
bool tq_names_builtin(TqFile *f, const AstExpr *callee);
bool tq_is_yield(TqFile *f, const TqNode *n);
bool tq_is_discard(TqFile *f, const TqNode *n);
/* `f.isolation`, the only member that a function has: the actor that an @isolated(any) one runs on. */
bool tq_asks_isolation(TqFile *f, const AstExpr *e);
/* False: the checker may have taken another type for a literal of the call than the stock compiler does. To be asked
 * when the calls around it are known. */
bool tq_call_is_settled(TqFile *f, TqNode *n);
/* `n` is the `[Int]` of `[Int](...)`. */
bool tq_is_called_type(const TqFile *f, const TqNode *n);
/* The names that a pattern declares, in order; the number of `p` among them. */
uint32_t tq_pattern_names(const AstPattern *p);
typedef ONE_VEC(const Dcl *) TqDcls;
/* Members of that name of the type `t`, its superclasses and, with `protocols`, of all that it conforms to. */
bool tq_reachable(TqFile *f, const Ty *t, const GenSig *in, StrView name, bool protocols, TqDcls *out);
/* `a` is a special case of `b`: every type that has the one has the other. */
bool tq_more_special(TqFile *f, const Dcl *a, const Dcl *b);
/* The operator of `n` for operands of exactly these types. Without `own` not one that a type declares itself. */
bool tq_find_operator(TqFile *f, const TqNode *n, const Ty *const *operands, uint32_t count, bool own, TqRef *out);
/* An exact instance call following a dynamic class method whose result the checker missed. */
bool tq_method_on_result(TqFile *f, const TqNode *n, const AstExpr *call, const Ty *base, TqRef *out);
/* Whether a use of a subscript has the labels of a declaration. */
bool tq_labels_fit(TqFile *f, const Dcl *subscript, const AstExpr *e);
/* The subscript that a use on a value of `base` with arguments of these types means. NULL: one that is a function
 * whatever its type, as `...` is. */
bool tq_find_subscript(TqFile *f, const TqNode *n, const Ty *base, const Ty *const *types, uint32_t count, TqRef *out);
/* Reads the arguments for the parameters of `sig` in `want` off `have` into `types`. True also where a dependent type
 * can be compared only after the substitution. */
bool tq_match(const Ty *want, const Ty *have, const GenSig *sig, const Ty **types);

/* tq_types.c */
/* `place` gives meaning to generic parameters and Self. NULL if anything in it is not known exactly: then *why. */
const Ty *tq_type_of(TqFile *f, const TcType *t, const TqPlace *place);
const Ty *tq_key_path_root(TqFile *f, const TcType *t, const TqPlace *place, const Ty *root);
bool tq_same_without_tuple_labels(OneCx *cx, const Ty *a, const Ty *b);
const Ty *tq_type_of_closure(TqFile *f, const TcType *t, const TqPlace *place);
/* tq_list.c: of a list with functions in it that the checker has put together. NULL if it is none, or not known. */
const Ty *tq_list_type(TqFile *f, TqNode *n);
bool tq_has_function(TqFile *f, const TcType *t);       /* one that nobody wrote, somewhere in the type */
const Dcl *tq_named_type(TqFile *f, const TcType *t, StrView written);
/* tq_written.c: what an expression like `G<Int>.In`, `[T]` or `P & Q` says as a type. NULL: it names none. */
const AstType *tq_written_type(TqFile *f, const AstExpr *e);
/* `[T]`, `K?` and `P & Q` look like literals, chains and operators. True: this one is a type. */
bool tq_is_written_type(TqFile *f, TqNode *n);
bool tq_is_unbound(TqFile *f, const TcType *t, const Dcl *d, const TqPlace *place);
/* False only if both are known and differ. Attributes of functions are not looked at. */
bool tq_agrees(TqFile *f, const Ty *t, const TcType *tc);
const Dcl *tq_place_owner(TqFile *f, const TqPlace *place);
const Dcl *tq_member_context(const Dcl *d);                     /* the type or extension that it is a member of, or NULL */
const GenSig *tq_place_sig(TqFile *f, const TqPlace *place);
const Ty *tq_value_param(TqFile *f, const TqNode *n);     /* NULL: it is none */
const Ty *tq_of_element(TqFile *f, const Ty *t, const TqPlace *place);       /* inside `repeat`: of its current element */
const Ty *tq_place_self(TqFile *f, const TqPlace *place);
const Dcl *tq_source_decl(TqFile *f, const AstDecl *decl, StrView name);
const Ty *tq_resolve(TqFile *f, const AstType *t, const TqPlace *place);
/* Where a value follows. NULL and *left_out: the value says a part of it, so what the checker found is the answer. */
const Ty *tq_resolve_open(TqFile *f, const AstType *t, const TqPlace *place, bool *left_out);
const Ty *tq_resolve_param(TqFile *f, const AstType *t, const TqPlace *place, TyParam *out, bool *left_out);
/* The nominal type `owner` or the class of `t` that is above it, with its arguments. NULL: `t` is not one. */
const Ty *tq_upcast(TqFile *f, const Ty *t, const Dcl *owner, const GenSig *in);

/* What a member is looked up with, to choose among declarations of one name. */
typedef struct TqUse {
    StrView name;
    TcDeclRefKind kind;
    int is_static;                  /* 0, 1 or -1: either */
    const Ty *base;                 /* instance type of the base, or NULL */
    const TcCallResolution *call;   /* or NULL */
    const AstCallArg *args;
    uint32_t arg_count;
    const AstExpr *whole;           /* the expression with the arguments, or NULL */
    const TqPlace *place;
} TqUse;
const Dcl *tq_choose(TqFile *f, const DclList *all, const TqUse *use);
const Dcl *tq_library_decl(TqFile *f, const TcDeclRef *ref, const TqUse *use);
/* For the signature of `d`, used on a value of type `base`. *out NULL if it is not generic. `call` NULL: `whole` is the
 * name of a function that is not called, or NULL. */
bool tq_substs(TqFile *f, const Dcl *d, const Ty *base, const TcCallResolution *call, const AstExpr *whole,
               const TqPlace *place, const Substs **out);
/* Argument `i` as written of a call, subscript or operator, trailing closures last. */
const AstExpr *tq_argument(const AstExpr *whole, uint32_t i);

/* tq_opening.c */
typedef struct TqOpening {
    const TcCallResolution *call;
    const AstExpr *whole;
    const TqPlace *place;
    const GenSig *in;               /* of the place */
} TqOpening;
/* Puts ty_opened(cx, UINT32_MAX - number of the parameter, box) into `types` where an argument opens its box. `from`:
 * the first generic parameter that `d` declares itself. */
bool tq_open_boxes(TqFile *f, const Dcl *d, const GenSig *sig, uint32_t from, const TqOpening *o, const Ty **types);
/* The opened type of an argument in a type argument, or NULL. */
const Ty *tq_opened_core(const Ty *t);
/* `t` with the boxes in the place of what is inside them. */
const Ty *tq_close_boxes(TqFile *f, const Ty *t, const Substs *subs);
/* The error type that a throwing function parameter of generic error type gets from the argument `e`. */
const Ty *tq_error_argument(TqFile *f, const AstExpr *e);
/* ty_substs looks at conformances only; this at the rest. `strict`: also false for what is not looked at here. */
bool tq_holds(OneCx *cx, const GenSig *sig, const Substs *subs, const GenSig *in, bool strict);

/* tq_checker_expr.c */
TqNode *tq_node(const TqFile *f, const AstExpr *e);
const Ty *tq_expr_type(TqFile *f, TqNode *n);
const Ty *tq_expr_want(TqFile *f, TqNode *n);
const Ty *tq_final_type(TqFile *f, TqNode *n);
const Ty *tq_final_want(TqFile *f, TqNode *n);  /* asked last, when nothing is being worked out: literals settle */
const TqRef *tq_expr_ref(TqFile *f, TqNode *n);
const TqCall *tq_expr_call(TqFile *f, TqNode *n);
const TqCall *tq_index_call(TqFile *f, TqNode *n, const Ty *base);
bool tq_set_base(TqFile *f, const TqNode *n, TqRef *r, TqBase base, const Ty *value);
const TqLiteral *tq_expr_literal(TqFile *f, TqNode *n);
bool tq_expr_lvalue(TqFile *f, TqNode *n, bool *out);
bool tq_applies_key_path(TqFile *f, const TqNode *n);
bool tq_may_force(TqFile *f, TqNode *n, bool *known);      /* the value of something declared with T!, still Optional */
bool tq_expr_forces(TqFile *f, TqNode *n, bool *known);
bool tq_is_wrong(TqFile *f, const TqPlace *place);         /* the checker reported an error in this body */
bool tq_can_answer(TqFile *f, const TqPlace *place);
/* Around the search for an answer: one that fails leaves its own reason, one that succeeds the reason before it. */
const char *tq_open_question(TqFile *f);
void tq_close_question(TqFile *f, const char *before, bool known);
bool tq_is_literal(const AstExpr *e);
bool tq_is_selector(const AstExpr *e);          /* `#selector(..)` */
bool tq_is_labelled_name(const AstExpr *e);     /* `f(a:)`, which names a function and calls nothing */
const AstExpr *tq_strip(const AstExpr *e);      /* without parentheses, and without the labels of such a name */
/* The type of the default `e` of a parameter: that of the parameter, or what it stands for if `e` says what a T is. */
const Ty *tq_fixed_by_default(TqFile *f, const Dcl *func, const DclParam *p, const AstExpr *e);
TqNode *tq_around_parens(TqNode *n);            /* the outermost parentheses around `n`, or `n` */
/* What the element `index` of a tuple in the source becomes in `want`, a tuple with as many. */
const Ty *tq_tuple_part(TqFile *f, TqNode *tuple, const Ty *want, uint32_t index);
bool tq_wants_nothing(TqNode *n);               /* the place takes whatever type the value has */
bool tq_has_wildcard(const AstExpr *e);
const Ty *tq_result_of(TqFile *f, const Ty *func, const Ty *base);

/* tq_checker_body.c */
const Ty *tq_var_type(TqFile *f, TqVar *v);
const Dcl *tq_var_dcl(TqFile *f, TqVar *v);
bool tq_param_is_mutable(TqFile *f, const TqVar *v, bool *out);
bool tq_type_has_some(const AstType *t);
const Ty *tq_binding_type(TqFile *f, const AstDecl *var, uint32_t index, const TqPlace *place);
/* The type of the variable number `sub` of a declaration. */
const Ty *tq_name_type(TqFile *f, const AstDecl *var, uint32_t sub, const TqPlace *place);
const Ty *tq_local_opaque(TqFile *f, const TqOpaque *o);
/* What all returns of `owner` give for its `some` number `index`. */
bool tq_opaque_result(TqFile *f, const Dcl *owner, uint32_t index, const DclBehind **out, uint32_t *count);
/* What a `return` in this place gives back; NULL if not known. */
const Ty *tq_place_result(TqFile *f, const TqPlace *place);
const TqShape *tq_shape(TqFile *f, TqNode *n);
const TqClosure *tq_closure(TqFile *f, TqNode *n);
/* What the parameter says that `n` is the argument of; nothing if it is none or goes to a function value. */
bool tq_closure_place(TqFile *f, TqNode *n, DclParam *out);
const TqBody *tq_body(TqFile *f, const Dcl *func);
const TqKeyPath *tq_key_path(TqFile *f, TqNode *n);
const TqKeyPath *tq_key_path_for(TqFile *f, TqNode *n, const Ty *root);
const Ty *tq_pattern_ty(TqFile *f, const TqPatternRec *p);
const Dcl *tq_pattern_case_of(TqFile *f, const TqPatternRec *p);

/* ---- tq_wrong.c: errors that the checker does not see, once the answers are there ---- */

void tq_check_use(TqFile *f, const TqNode *n);
void tq_check_type_use(TqFile *f, TqNode *n);
void tq_check_unanswered(TqFile *f, const TqNode *n);
void tq_check_implied_self(TqFile *f, const TqNode *n);
void tq_check_pattern(TqFile *f, const TqPatternRec *p);
const TqForIn *tq_loop(TqFile *f, const TqLoopRec *l);
/* What an expression throws, looking at every `try` and `throw` that leaves it. */
const Ty *tq_thrown_by_stmt(TqFile *f, const AstStmt *s, bool *known);
const Ty *tq_thrown_by_closure(TqFile *f, TqNode *n, bool *known);
const Ty *tq_thrown_by_binding(TqFile *f, const AstDecl *var, uint32_t index, bool *known);
/* Whether something in `e` throws that a `try` around it covers, as in the argument for an @autoclosure. False: not
 * known. */
bool tq_throws_inside(TqFile *f, const AstExpr *e, bool *out);
DclIso tq_place_isolation(TqFile *f, const TqPlace *place);
bool tq_use_hop(TqFile *f, TqNode *n, TqHop *out);

/* Whether values of `t` can be shared, also where that is not stated: a struct of Ints is Sendable by itself. */
TyAnswer tq_shares(TqFile *f, const Ty *t, const GenSig *in);

#endif /* RAPIDC_ONE_TQ_CHECKER_H */
