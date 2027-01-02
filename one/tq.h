/*
 * tq.h: what the type checker has to answer. The tree builder (tb_*.c) is the only reader.
 *
 * The questions go through a table of functions, so that a test can answer them from a script. The real answers come
 * from tq_checker.c, which turns the checker's own types and declarations into Ty and Dcl.
 *
 * Every answer is the final solution: no type variables, no literal placeholders, aliases resolved. Something the
 * checker did not decide is "not known" (NULL, TY_UNKNOWN or false). `why` then gives the reason. An answer that is
 * merely likely must be "not known".
 *
 * Declarations: all come from dcl.h. The checker makes none of its own for members that nobody wrote (inits, derived
 * members, projected values): dcl_* creates each once and the checker looks it up, so that pointers can be compared.
 *
 * Conversions are not asked for one by one: the builder finds them from the type an expression has (`type`) and the
 * type its place wants. Where the checker had a choice that this does not settle (how deep an Optional is wrapped, which
 * overload an `as` or a Double for a CGFloat selects), `want` has the answer, and the builder compares.
 */
#ifndef RAPIDC_ONE_TQ_H
#define RAPIDC_ONE_TQ_H

#include "dcl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum TqBase {
    TQ_BASE_NONE = 0,       /* global or local */
    TQ_BASE_EXPR,           /* the written base expression */
    TQ_BASE_SELF,           /* implicit self */
    TQ_BASE_TYPE,           /* a type, written or implied: static member, init, enum case, `.member` */
    TQ_BASE_SUPER,
    TQ_BASE_MODULE,         /* `Module.name` */
} TqBase;

/* What a name, member, subscript, operator or `.member` refers to. */
typedef struct TqRef {
    /* For `x.init` the init; for callAsFunction that method. For a member found through a protocol always the
     * requirement, never the default implementation behind it: the call goes through the witness table. A member that
     * only an extension of the protocol has is that member, with `direct` set. */
    const Dcl *decl;
    bool direct;
    const Substs *subs;     /* for the signature of decl; NULL if it is not generic */
    TqBase base;
    const Ty *base_type;    /* what the member was looked up in, after optional chaining and before opening */
    bool opens_base;        /* the base is an existential and is opened for this use: `subs` maps Self to
                             * ty_opened(cx, 0, base_type), which the builder replaces with a number of its own */
    const Dcl *self;        /* BASE_SELF: the declaration that `self` means here, which `guard let self` changes.
                             * BASE_TYPE: that of a closure with a `self` of its own, else NULL */
    bool unbound_method;    /* `Type.method`: a function that takes self first */
    /* `@dynamicMemberLookup`: decl is the subscript, and this its use, `x[dynamicMember: "name"]` or with a key path
     * \.name. It can be asked about like a written one. NULL: nothing of that kind. */
    const AstExpr *dynamic;
} TqRef;

typedef enum TqArgKind {
    TQ_ARG_VALUE = 0,       /* exprs[0] */
    TQ_ARG_DEFAULT,         /* the default of the parameter */
    TQ_ARG_VARIADIC,        /* exprs[0..<count] as an array */
    TQ_ARG_PACK,            /* exprs[0..<count] for a pack parameter */
    TQ_ARG_TUPLE_SPLAT,     /* closure parameters taken from one tuple argument; exprs[0] is the tuple */
} TqArgKind;

typedef struct TqArg {
    TqArgKind kind;
    const AstExpr *const *exprs;
    uint32_t count;
    /* The type of the parameter in func_type tells the rest: an autoclosure parameter wraps the expression, unless the
     * expression is such a parameter itself (`forwards`). A key path literal for a function is TqKeyPath.as_function,
     * a method for a function a TqRef with its base. */
    bool forwards;          /* `f(cond)` where cond is an autoclosure parameter and is passed on, not called */
    /* The argument is a box that is opened for a type argument of the callee: the ty_opened that stands for it in
     * callee.subs, which the builder replaces with one of its own. func_type has the box there. NULL: it is not. */
    const Ty *opened;
    const Ty *context_actor; /* actor guaranteed at this call even if the declaration omits it */
} TqArg;

typedef enum TqCallKind {
    TQ_CALL_FUNC = 0,       /* function, method, init, operator, subscript, enum case with values */
    TQ_CALL_VALUE,          /* a value of function type */
    TQ_CALL_CAST,           /* `Type(x)` that means a literal or a conversion, not an init call */
    TQ_CALL_MACRO,          /* see `replaced` */
    TQ_CALL_BUILTIN,        /* `Builtin.name(...)` in a library body */
} TqCallKind;

typedef struct TqCall {
    TqCallKind kind;
    TqRef callee;           /* FUNC */
    const Ty *func_type;    /* of the callee after substitution, without self */
    const TqArg *args;      /* one per parameter of func_type, in declaration order */
    uint32_t arg_count;
    const uint32_t *order;  /* parameter numbers in the order the arguments are written */
    uint32_t order_count;
    StrView builtin;        /* BUILTIN: the name; args as written, order NULL */
    const Substs *builtin_subs;     /* BUILTIN: its type arguments, `Pointee.self` and the like; NULL: none */
    bool can_throw;         /* this call: false also for `rethrows` when no argument throws */
} TqCall;

typedef struct TqCapture {
    const Dcl *inner;       /* the variable that the item declares */
    const Ty *type;         /* as dcl_type: of a weak one the Optional */
} TqCapture;

typedef struct TqClosure {
    const Ty *type;         /* a TY_FUNC with effects, isolation, sendable, escaping */
    AstStmt *const *body;   /* after a result builder was applied; else the written body */
    uint32_t body_count;
    const Dcl *const *params;   /* DCL_PARAM, `$0` ones included */
    uint32_t param_count;
    const TqCapture *captures;  /* one per item of the capture list, in order */
    uint32_t capture_count;
    bool inherits_actor;    /* runs on the actor of the code around it; if that is a value, only when it uses it */
    bool keeps_actor;       /* runs on that actor even if it does not use it */
    bool from_caller;       /* if it does not use that actor, it runs on the one of its caller: its type is another then */
    bool checks_actor;      /* asks at its start whether it runs on its actor: whoever calls it may not know about actors */
    bool older;             /* for a function from before concurrency, or inside a closure for one: what belongs to a global
                             * actor may be used in it without `await`, with a warning */
    bool drops_value;       /* a single expression whose value is not returned, since the closure returns Void */
} TqClosure;

/* The body of a function as it is to be compiled. Written, or rewritten by a result builder: only the checker knows
 * the calls that then stand there. */
typedef struct TqBody {
    AstStmt *const *stmts;
    uint32_t count;
    bool drops_value;       /* as above, for `func f() { g() }` */
    bool implicit_return;   /* a single expression, `if` or `switch` whose value is returned */
} TqBody;

typedef struct TqLiteral {
    const Ty *type;
    const Conf *conf;       /* to the ExpressibleBy... protocol; NULL for a Builtin type and for a regex */
    const Dcl *init;        /* the witness that takes the value */
    const Ty *raw;          /* the type of the value that init takes: Int, String, ... */
} TqLiteral;

typedef struct TqForIn {
    const Conf *sequence;   /* conformance to Sequence or AsyncSequence */
    const Ty *sequence_type, *iterator_type, *element_type;
    const Dcl *make_iterator, *next;    /* requirements; `next(isolation:)` where it is available, else `next()` */
    const Ty *thrown;       /* what `next` throws, NULL: nothing. A rethrowing `next()` is decided for this sequence */
    bool is_async;
    DclIso iso;             /* passed to next(isolation:): the isolation of the body */
} TqForIn;

typedef struct TqKeyPathPart {
    enum { TQ_KP_MEMBER = 0, TQ_KP_SUBSCRIPT, TQ_KP_CHAIN, TQ_KP_FORCE, TQ_KP_WRAP, TQ_KP_TUPLE, TQ_KP_SELF } kind;
    TqRef ref;              /* MEMBER, SUBSCRIPT */
    const TqArg *args;      /* SUBSCRIPT */
    uint32_t arg_count;
    const Conf *const *hashable;    /* one per argument */
    uint32_t index;         /* TUPLE */
    const Ty *type;         /* after this part */
} TqKeyPathPart;

typedef struct TqKeyPath {
    const Ty *type, *root, *value;
    const TqKeyPathPart *parts;
    uint32_t part_count;
    bool as_function;       /* the literal stands for `{ $0[keyPath: ...] }` */
} TqKeyPath;

typedef struct TqHop {
    bool needed;            /* the callee runs elsewhere */
    DclIso to;
    bool suspends;          /* the operation is async, or is made so by the hop */
    bool can_throw;         /* for a read: the getter throws */
} TqHop;

typedef struct TqApi {
    void *ctx;
    /* The type of the value before it is converted for its place. For `f()!` that of the result. */
    const Ty *(*type)(void *ctx, const AstExpr *e);
    /* The type that the place of `e` wants: that of the parameter, the variable, the result, the other branch. The
     * same as `type` where nothing changes. The builder's conversion must end in exactly this. */
    const Ty *(*want)(void *ctx, const AstExpr *e);
    /* `e` is of type T! and its place wants something else than a T?: nil traps there, unless a T? fits as it is, which
     * the builder decides. False with *known false: not decided. */
    bool (*forces)(void *ctx, const AstExpr *e, bool *known);
    bool (*is_lvalue)(void *ctx, const AstExpr *e, bool *out);
    /* Names, members, subscripts, operators used as values, `.member`. */
    const TqRef *(*ref)(void *ctx, const AstExpr *e);
    /* Calls, operators, subscripts and constructor calls. */
    const TqCall *(*call)(void *ctx, const AstExpr *e);             /* NULL for `x[keyPath: p]`, which has no declaration */
    const TqClosure *(*closure)(void *ctx, const AstExpr *e);
    const TqBody *(*body_of)(void *ctx, const Dcl *func);           /* functions, accessors, inits of this file */
    const TqLiteral *(*literal)(void *ctx, const AstExpr *e);
    const TqKeyPath *(*key_path)(void *ctx, const AstExpr *e);
    /* An expression that took the place of `e`: interpolation, #macro, `if` written by a builder. NULL: none. */
    const AstExpr *(*replaced)(void *ctx, const AstExpr *e);
    /* The type written in a cast, a type expression or a generic argument list, with its arguments inferred. */
    const Ty *(*written)(void *ctx, const AstType *t);
    /* `N` of `struct Ring<let N: Int>`, also as `Ring<3>.N`: the parameter or the number. NULL: `e` is none. */
    const Ty *(*value_param)(void *ctx, const AstExpr *e);

    const Ty *(*pattern_type)(void *ctx, const AstPattern *p);
    const Dcl *(*pattern_case)(void *ctx, const AstPattern *p);     /* enum case that the pattern names */
    const TqCall *(*pattern_match)(void *ctx, const AstPattern *p); /* the `~=` of an expression pattern */
    const Dcl *(*pattern_var)(void *ctx, const AstPattern *p);      /* the variable a name pattern declares */
    const TqForIn *(*for_in)(void *ctx, const AstStmt *s);
    const Ty *(*binding_type)(void *ctx, const AstDecl *var, uint32_t index);       /* the binding's number, as in AstDecl */
    /* The type that `throw`, `try` and `do` hand on, and what the body of a closure or the value of an `async let`
     * throws: NULL if nothing is thrown. *known says whether it is decided. */
    const Ty *(*thrown)(void *ctx, const AstStmt *do_or_throw, bool *known);
    const Ty *(*closure_thrown)(void *ctx, const AstExpr *closure, bool *known);
    const Ty *(*async_let_thrown)(void *ctx, const AstDecl *var, uint32_t index, bool *known);
    /* Calls and subscripts, and every name or member that is read: `await counter.value`. */
    bool (*hop)(void *ctx, const AstExpr *use, TqHop *out);
    DclIso (*isolation)(void *ctx, const AstExpr *closure);

    /* Expressions without an answer: 0 before the builder starts, else that body is refused. For functions, and also for
     * the initial value of a global or stored property and for the default of parameter `sub`. */
    uint32_t (*gaps)(void *ctx, const Dcl *owner, uint32_t sub, SrcLoc *first);
    const char *(*why)(void *ctx);
} TqApi;

/* tq_checker.c: check the bodies of file cx->file and make the answers readable. NULL after a refusal. */
const TqApi *tq_check_file(OneCx *cx);
/* Whether the checker found no error in this file. An error closes the bodies on its line, and a body that nobody asks for tells
 * nobody: so this is asked as soon as the bodies are built. It names the first error. */
bool tq_found_no_error(OneCx *cx);
/* The same for one body from an SDK or module image, in the scope of its own module. */
const TqApi *tq_check_body(OneCx *cx, const Dcl *func);
/* Frees what the checker keeps outside of the arena of the file. Last use of `cx`. */
void tq_close(OneCx *cx);
/* After the last file, before closing the declaration images. */
void tq_close_module(OneModule *module);
/* The same for one expression that has to have type `want`: default arguments, initial values. `want` NULL: any. */
const TqApi *tq_check_expr(OneCx *cx, const AstExpr *e, const Ty *want, const Dcl *scope);
/* The type of a binding without annotation, `sub` counting the names in its pattern, from its initial value alone. Runs
 * before any body is checked, for dcl_type. TY_UNKNOWN if it is not decided. Answers are the same as later, when the
 * initial value itself is compiled. */
const Ty *tq_infer_binding(OneCx *cx, const AstDecl *var, uint32_t sub, const Dcl *scope);
/* True while check_module is still running on this module (so re-entrant tq_infer_binding calls must not be cached). */
bool tq_in_progress(OneCx *cx);
/* What the function for a default argument gives, in terms of the signature of `func`: the type of the parameter, or, if the
 * default says what a type parameter is where it is left out (`x: T = Cat()`), that type. TY_UNKNOWN if it is not decided. */
const Ty *tq_default_type(OneCx *cx, const Dcl *func, uint32_t number);
/* For dcl_opaque_choices: the type that all returns of `owner`, or its initial value, agree on for the `some` number
 * `index`, in terms of the owner's signature, or one for each system that #available tells apart. False if it is not
 * decided. */
bool tq_opaque_choices(OneCx *cx, const Dcl *owner, uint32_t index, const DclBehind **out, uint32_t *count);
/* Why the last answer about this file was "not known", for messages. */
const char *tq_last_gap(OneCx *cx);

/* tq_script.c, for tests: answers read from text next to a source file. */
const TqApi *tq_from_script(OneCx *cx, const char *text, const char **why);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_TQ_H */
