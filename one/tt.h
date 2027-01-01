/*
 * tt.h: the typed tree, the only thing that lowering reads.
 *
 * The tree builder (tb_*.c) makes it from the syntax tree and the checker's answers. Nothing is implied any more:
 *   - every expression has its exact type, and an argument, operand or result has exactly the type its place wants.
 *     Every implicit change of type is a CONVERT node;
 *   - every read of a place (an expression with `lvalue`) is a LOAD node. VAR, MEMBER, SUBSCRIPT, ELEM, OPT_BIND and
 *     FORCE without `lvalue` are values: nobody can write there (a `let`, a member of an immutable self, a property
 *     without setter), and they give the value directly, by a getter if need be. A LOAD stands around such a value only
 *     where the read hops, throws or suspends;
 *   - all types are formal and reduced under TtBody.sig (ty.h);
 *   - a place never lies on the other side of an isolation border: see LOAD;
 *   - implicit self, default arguments, variadic arrays, autoclosures, accessors, hops and captures are written out;
 *   - names are gone: a reference is a Dcl with its Substs. Jumps point at their target.
 * tt_verify checks exactly that. A tree that passes can be lowered without asking the checker anything.
 *
 * The tree has a text form so that lowering is tested without a checker. See the end of this file.
 */
#ifndef RAPIDC_ONE_TT_H
#define RAPIDC_ONE_TT_H

#include "dcl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TtExpr TtExpr;
typedef struct TtStmt TtStmt;
typedef struct TtPat TtPat;
typedef struct TtBody TtBody;

typedef enum TtExprKind {
    TT_E_NONE = 0,
#define TT_EXPR(ID, name, cap) TT_E_##ID,
#include "tt_nodes.def"
    TT_E_COUNT
} TtExprKind;

typedef enum TtStmtKind {
    TT_S_NONE = 0,
#define TT_STMT(ID, name, cap) TT_S_##ID,
#include "tt_nodes.def"
    TT_S_COUNT
} TtStmtKind;

typedef enum TtConvKind {
    TT_C_NONE = 0,
#define TT_CONV(ID, name) TT_C_##ID,
#include "tt_nodes.def"
    TT_C_COUNT
} TtConvKind;

/* ---- References and calls ---- */

/* Builtin.globalStringTablePointer takes a text that has to be constant once the bodies of @_transparent functions stand in
 * place of their calls. Stock puts them there; we make a copy of every library function on the way for this one call. */
typedef struct TtConstant {
    StrView text;
    const Dcl *const *chain;    /* the functions, each called by the one before; the last one asks for the address */
    uint32_t count;
    uint32_t number;            /* for the symbols of the copies */
    uint32_t *uses;             /* how often lowering has met the call of chain[i], or the address behind the last one */
} TtConstant;

typedef enum TtDispatch {
    TT_DIRECT = 0,          /* the symbol of `decl`, or the memory of a stored property */
    TT_CLASS,               /* through the vtable, or the dispatch thunk of a resilient class */
    TT_SUPER,
    TT_WITNESS,             /* a requirement of `conf`, which the type of the base satisfies */
    TT_OBJC,
    TT_OBJC_SUPER,
    TT_VALUE,               /* call of the function value `callee` */
} TtDispatch;

typedef struct TtRef {
    const Dcl *decl;
    const Substs *subs;     /* for the signature of decl; NULL if not generic */
    /* self, an instance or a metatype; a place if the use mutates it. NULL: none. Its type is exactly the type of self
     * of `decl` after substitution (UPCAST where needed), with one exception: for a method that returns dynamic Self the
     * base keeps the static type of the receiver, and the result has that type. */
    TtExpr *base;
    TtDispatch dispatch;
    const Conf *conf;       /* WITNESS */
    /* init: makes the object. False for self.init and super.init: such a CALL initializes the self of the body and has
     * type `()`, a failable one `()?`. An EXPR statement whose value is that `()?`, also below TRY and AWAIT, makes the
     * init around it return nil when it is nil; under a FORCE it traps. */
    bool allocating;
    bool delegates;         /* `self.init(..)` that lowering made into an ordinary call; in no tree */
    bool direct_storage;    /* property: touch the memory, no accessor */
    /* A library function that says it works with constants. If its body only traps without one (tt_needs_constant),
     * tt_fold.c has to find `constant`, or it cannot be called. */
    bool wants_constant;
    const TtConstant *constant;
} TtRef;

typedef enum TtArgKind {
    TT_ARG_VALUE = 0,       /* `expr`; an INOUT node for inout parameters */
    TT_ARG_VARIADIC,        /* `expr` is the ARRAY node */
    TT_ARG_PACK,            /* `items` */
} TtArgKind;

/* The arguments, with the items of each PACK put in its place, match func_type->params one by one. An item that is a
 * `repeat ...` is a PACK_EXPAND node and matches a parameter of kind PACK_EXPANSION. */
typedef struct TtArg {
    TtArgKind kind;
    TtExpr *expr;
    TtExpr *const *items;
    uint32_t item_count;
    bool local_default;     /* a default expression without a separate generator, evaluated with the other defaults */
} TtArg;

typedef struct TtHop {
    bool needed;
    DclIso to;              /* where the callee runs */
    TtExpr *actor;          /* the actor value for DCL_ISO_SELF and DCL_ISO_PARAM; may be a PLACEHOLDER */
} TtHop;

/* A read of a place. If that runs a getter that throws or is async, or if the storage belongs to another actor than the
 * body, it says so here, and only here: the place below it carries no hop. Such storage is loaded as a whole value at
 * the border: `await other.point.x` is ELEM or MEMBER of a LET of LOAD(hop, other.point), never a place that reaches
 * across. Writes across a border do not exist in the language. tt_verify wants a hop, or a DclIso that is equal,
 * wherever the isolation of the storage is not that of the body. */
typedef struct TtLoad {
    TtExpr *place;
    TtHop hop;
    bool can_throw, is_async;
} TtLoad;

typedef struct TtCall {
    TtRef callee;           /* decl NULL for TT_VALUE */
    TtExpr *value;          /* TT_VALUE: the function */
    const Ty *func_type;    /* TY_FUNC after substitution, without self */
    const TtArg *args;      /* one per parameter of the declaration, in its order; see TtArg for packs */
    uint32_t arg_count;
    const uint32_t *order;  /* evaluation order: parameter numbers; defaults last */
    bool can_throw, is_async;
    TtHop hop;
} TtCall;

/* ---- Closures and captures ---- */

typedef enum TtCaptureKind {
    TT_CAP_VALUE = 0,       /* a copy: `let`s, and `var`s listed in [x] */
    TT_CAP_BOX,             /* shared variable: retains its box */
    TT_CAP_ADDRESS,         /* the variable itself; if a closure that can escape keeps it, ir_escape.c finds out */
    TT_CAP_WEAK, TT_CAP_UNOWNED, TT_CAP_UNMANAGED,
    TT_CAP_METATYPE,        /* dynamic Self */
} TtCaptureKind;

typedef struct TtCapture {
    TtCaptureKind kind;
    const Dcl *var;         /* the variable outside */
    const Dcl *inner;       /* its name inside; the same Dcl unless the capture list makes a new one */
    TtExpr *init;           /* capture list entry `[x = expr]`, of type `type`; for WEAK, UNOWNED and
                             * UNMANAGED the reference itself. Else NULL */
    const Ty *type;         /* of the variable inside */
    bool is_actor;          /* the body runs on it, and it is not the isolated parameter itself: the `self` of `[self]` */
} TtCapture;

/* A function body with everything around it that code needs. Functions, accessors, closures, initial values. */
struct TtBody {
    const Dcl *decl;        /* NULL for a closure */
    const TtBody *outer;    /* closures and local functions: where they are written */
    const Dcl *value_of;    /* the value of a variable or parameter: whose, for the names of what is written in it */
    /* Closures: number in their symbols. Explicit closures and autoclosures are counted apart. An autoclosure takes part in
     * the counters of the closure or function around it; an explicit closure, a local function and an initial value start
     * both at 0 for what is inside them. A `defer` has no counters of its own. */
    uint32_t number;
    bool autoclosure;
    bool waited_for;        /* the value of an `async let`: the code around does not end before it */
    const Ty *type;         /* TY_FUNC, without self */
    const GenSig *sig;      /* all generic parameters in scope, or NULL */
    const Dcl *const *params;   /* DCL_PARAM in order, self last if there is one */
    uint32_t param_count;
    bool has_self;
    const TtCapture *captures;
    uint32_t capture_count;
    DclIso iso;
    bool checks_actor;      /* a closure: stops the program if it does not run on the actor of `iso` */
    bool older;             /* a closure: as in TqClosure */
    TtStmt *const *stmts;
    uint32_t stmt_count;
    SrcLoc loc, end;
    const char *symbol;     /* set for closures and other bodies without a Dcl, by the lowering driver */
    bool refused;           /* a part could not be built; not lowered */
    const TtConstant *constant;     /* a library function: the copy of it that this is, or NULL */
    const struct TtFile *beside;    /* of tt_build_value: the types declared in it, with their bodies. NULL: none */
};

/* ---- Key paths ---- */

typedef struct TtKeyPathPart {
    enum { TT_KP_STORED = 0, TT_KP_COMPUTED, TT_KP_CHAIN, TT_KP_FORCE, TT_KP_WRAP, TT_KP_TUPLE } kind;
    TtRef ref;              /* STORED, COMPUTED (property or subscript); base NULL */
    const TtArg *args;      /* subscript arguments, evaluated when the literal is */
    uint32_t arg_count;
    const Conf *const *equatable, *const *hashable;
    uint32_t index;         /* TUPLE */
    const Ty *type;         /* after this part */
} TtKeyPathPart;

typedef struct TtKeyPath {
    const Ty *root, *value;
    const TtKeyPathPart *parts;
    uint32_t part_count;
} TtKeyPath;

/* ---- Expressions ---- */

struct TtExpr {
    TtExprKind kind;
    bool lvalue;            /* a place that can be read and written; `ty` is the type of what it holds */
    uint8_t known;          /* tt_fold.c, for a condition: 0 open, IR_ALWAYS or IR_NEVER */
    bool nil_in_payload;    /* OPT_SCOPE: a nil receiver gives .some(.none) for a mapped dynamic lookup */
    const Ty *ty;
    SrcLoc loc;
    union {
        struct {
            StrView text;           /* digits as written without `_`; decoded bytes of a string */
            bool negative;
            /* To the literal protocol. NULL: a Builtin value, or `nil` whose ty is an Optional (no init either) */
            const Conf *conf;
            TtRef init;             /* the init that takes the value */
            const Ty *raw;          /* type of that value */
            bool settled;           /* tt_fold.c: an integer that fits into its type, or that is never reached */
        } lit;
        struct {                    /* ARRAY, DICT, TUPLE */
            TtExpr *const *items;
            uint32_t count;
            const Conf *conf;       /* to the literal protocol; NULL for a tuple or a plain Array or Dictionary */
            TtRef init;
        } list;
        TtRef ref;
        TtCall call;
        struct { TtExpr *base; uint32_t index; } elem;
        TtLoad load;
        TtExpr *unary;
        struct { TtExpr *lhs, *rhs; } binary;
        struct { TtExpr *cond, *yes, *no; } ternary;
        TtStmt *stmt;
        TtBody *closure;
        const TtKeyPath *keypath;
        struct { TtExpr *expr; const Ty *to; bool bridges; } cast;
        struct {
            TtConvKind how;
            TtExpr *expr;
            TtExpr *inner, *inner2;         /* conversion of one element, applied to a PLACEHOLDER */
            uint32_t hole, hole2;           /* numbers of these placeholders */
            TtExpr *const *elems;           /* TUPLE: `hole` stands for the whole source tuple, and elems[i] is built from
                                             * ELEM(PLACEHOLDER(hole), i) */
            uint32_t elem_count;
            const Conf *const *confs;       /* ERASE, ERASE_META: one per protocol; HASHABLE: Hashable */
            uint32_t conf_count;
            bool is_explicit;               /* written with `as` */
            const Ty *argument_actor;       /* FUNC: global actor inferred for this argument by the call */
            bool preserves_actor;           /* the parameter at this call runs on the source's actor */
        } convert;
        struct { TtExpr *value; uint32_t hole; uint32_t opened_id; TtExpr *body; } open;
        struct {                            /* BUILTIN: a function of the Builtin module, in library bodies */
            StrView name;                   /* a row in builtins.def */
            const Substs *subs;             /* ty_substs_plain of its type arguments; NULL: none */
            TtExpr *const *args;            /* values, or INOUT nodes; without the metatypes that only name a type */
            uint32_t arg_count;
        } builtin;
        uint32_t hole;                      /* PLACEHOLDER: number, unique in the body */
        struct { uint32_t version; bool negated; } available;   /* least system version, 0: any; negated: #unavailable */
        struct { const Dcl *func; uint32_t param; const Substs *subs; } default_arg;
    } as;
};

/* ---- Patterns: what is left of them for `let`, `for` and as input of pattern.h ---- */

typedef enum TtPatKind {
    TT_P_ANY = 0, TT_P_VAR, TT_P_TUPLE, TT_P_CASE, TT_P_SOME, TT_P_BOOL, TT_P_IS, TT_P_EXPR
} TtPatKind;

struct TtPat {
    TtPatKind kind;
    const Ty *ty;                   /* of the value it looks at */
    SrcLoc loc;
    const Dcl *decl;                /* VAR: the variable. CASE: the enum case */
    /* TUPLE, CASE: one per value; or for a CASE with several values a single one whose ty is the tuple of them all.
     * SOME: one. IS: one for the cast value, or none */
    TtPat *const *subs;
    uint32_t sub_count;
    const Ty *cast;                 /* IS */
    TtExpr *match;                  /* EXPR: a Bool, the value is PLACEHOLDER `hole` */
    uint32_t hole;
    bool value;                     /* BOOL */
};

/* `case a, b where c:` is one clause with several patterns. A variable that all of them bind is one Dcl, that of the first
 * pattern: every VAR for it carries that one, and so does the body. */
typedef struct TtClause {
    TtPat *const *pats;
    TtExpr *const *wheres;          /* one per pattern, NULL for none */
    uint32_t pat_count;
    TtStmt *const *body;
    uint32_t body_count;
    bool is_default, is_unknown;
    SrcLoc loc;
    SrcLoc place;                   /* of a `catch`: where the program is while it looks at the error */
} TtClause;

typedef struct TtCond {
    enum { TT_COND_BOOL = 0, TT_COND_PATTERN } kind;
    TtExpr *expr;                   /* the Bool, or the value to match; #available is a Bool */
    TtPat *pat;                     /* `let x = y` is SOME(VAR) */
} TtCond;

/* ---- Statements ---- */

struct TtStmt {
    TtStmtKind kind;
    SrcLoc loc;                                                 /* RETURN that nobody wrote: where the body ends */
    SrcLoc end;                                                 /* as in AstStmt */
    union {
        TtExpr *expr;
        struct { TtPat *pat; TtExpr *init; } let_var;           /* init NULL: declared, set later */
        TtBody *func;
        const Dcl *decl;
        TtStmt *target;
        uint32_t fall;
        struct { TtStmt *const *items; uint32_t count; } block;
        struct {
            const TtCond *conds; uint32_t cond_count;
            TtStmt *const *then_items; uint32_t then_count;     /* GUARD: none */
            TtStmt *const *else_items; uint32_t else_count;     /* `else if` is one IF */
            SrcLoc else_end;
        } if_;
        struct { const TtCond *conds; uint32_t cond_count; TtStmt *const *items; uint32_t count; } loop;
        struct {
            TtPat *pat;
            /* A call, or the iterator. A PACK_EXPAND: the pattern sees each of its elements, and there is no `next`. */
            TtExpr *make_iterator;
            /* The call on PLACEHOLDER `hole`; an Optional. The placeholder is a place that holds the iterator (lvalue). */
            TtExpr *next;
            uint32_t hole;
            TtExpr *where;
            TtStmt *const *items; uint32_t count;
            bool is_async;
            bool by_value;                 /* a class instance whose `next` changes no place: the placeholder is a value */
        } for_in;
        struct { TtExpr *subject; const TtClause *clauses; uint32_t clause_count; } switch_;
        struct {
            TtStmt *const *items; uint32_t count;
            const TtClause *catches; uint32_t catch_count;
            const Ty *thrown;                                   /* type of the error the catches see; NULL: none */
            bool exhaustive;                                    /* false: errors that match nothing go on */
        } do_;
    } as;
};

/* ---- One file ---- */

typedef struct TtGlobal {           /* a global or static with its initial value */
    const Dcl *const *vars;         /* several for a tuple pattern */
    uint32_t var_count;
    TtPat *pat;
    TtBody *init;                   /* the value is what it returns */
    bool top_level;                 /* main file: runs in order, not lazily */
} TtGlobal;

typedef struct TtFile {
    ONE_VEC(TtBody *) bodies;       /* functions, inits, deinits, accessors; closures hang below their bodies */
    ONE_VEC(TtGlobal) globals;
    TtBody *main;                   /* top-level statements, or NULL */
    ONE_VEC(const Dcl *) types;     /* everything that needs metadata, nested and local types included */
} TtFile;

/* ---- tb_*.c: the builder ---- */
struct TqApi;
/* Bodies that cannot be built are marked refused; the others are complete. NULL only if nothing can be built. */
TtFile *tt_build_file(OneCx *cx, const struct TqApi *tq);
/* A single body that somebody asks for later: a library function, or a value such as a default argument that is returned. */
TtBody *tt_build_body(OneCx *cx, const struct TqApi *tq, const Dcl *func);
TtBody *tt_build_value(OneCx *cx, const struct TqApi *tq, const AstExpr *e, const Ty *want, const Dcl *scope);
SrcLoc tt_place(const AstExpr *e);      /* of the code for a call or a member, for debug info */

/* Three library functions are not calls, since their bodies only trap: dcl_semantics gives "typechecker.type(of:)",
 * "typechecker.withoutActuallyEscaping(_:do:)" and "typechecker._openExistential(_:do:)". They become TYPE_OF,
 * MAKE_ESCAPABLE and OPEN. Any other text that starts with "typechecker." is refused. */

/* tt_fold.c: refuses numbers that do not fit and constant arithmetic that can only trap, as the stock compiler does. */
bool tt_check_numbers(OneCx *cx, const TtFile *file);
bool tt_check_numbers_in(OneCx *cx, const TtBody *body);
/* Whether a library function only traps unless a text is constant. */
bool tt_needs_constant(OneCx *cx, const Dcl *d);
/* Whether that has to be asked, although `d` does not say it: functions for signposts do not. */
bool tt_may_need_constant(OneCx *cx, const Dcl *d);
/* In the body of a library function that is made once more for one text: finds the texts that its other calls have of their
 * own, the words for a second end of an interval. What is not found is refused when the call is lowered. */
void tt_find_own_constants(OneCx *cx, const TtBody *body);

/* tb_conv.c: `e` as a value of type `want`: the node itself, or CONVERT nodes around it. NULL after a refusal. The
 * order of the rules is that of the language, so that two ways never compete. */
TtExpr *tt_convert(OneCx *cx, TtExpr *e, const Ty *want, const GenSig *in, bool is_explicit);
/* A pattern cast to the exact object type of a bridge covers every value. */
bool tt_bridges_to(OneCx *cx, const Ty *from, const Ty *to, const GenSig *in);

/* Used by the builder, by lowering of derived code and by tests. */
TtExpr *tt_expr(OneCx *cx, TtExprKind kind, const Ty *ty, SrcLoc loc);
/* The parameter that is the actor of `body`, a function or anything written in one. NULL: it does not run on a parameter. */
const Dcl *tt_isolated_param(const TtBody *body);
/* Whether the actor is a parameter of this very body. A closure without an isolated parameter of its own, and a function in the
 * body of another one, have it from the body around them. */
bool tt_brings_actor(const TtBody *body);
/* The capture that is the actor which `body` runs on, or UINT32_MAX. */
uint32_t tt_actor_capture(const TtBody *body);
/* What the initial value of a property and a default argument run on: there is no `self` or argument yet. */
DclIso tt_iso_of_value(OneCx *cx, const Dcl *owner);
/* tt_value.c: the tree of a value that a declaration states, only to look at; `value` NULL: nil. `written`: the type that the
 * checker wants of the text, if that is another one than `type`. NULL: refused. */
TtBody *tt_text_tree_as(OneCx *cx, const Dcl *decl, const AstExpr *value, const Ty *type, const Ty *written);
const TtBody *tt_text_tree(OneCx *cx, const Dcl *decl, const AstExpr *value, const Ty *type);
/* Whether the initial value of a property can be made only on `actor`. NO if it has none. */
TyAnswer tt_value_needs(OneCx *cx, const Dcl *field, DclIso actor);
/* The variable that is this actor inside of `body`: its own parameter or the capture. */
const Dcl *tt_actor_inside(const TtBody *body);
TtStmt *tt_stmt(OneCx *cx, TtStmtKind kind, SrcLoc loc);
uint32_t tt_new_hole(OneCx *cx);                                /* ++cx->hole_count */

/* ---- tt_verify.c ---- */
/* True if the file keeps all promises at the top. Refuses with ONE_WHY_BUG and marks the body otherwise. */
bool tt_verify_file(OneCx *cx, TtFile *file);
bool tt_verify_body(OneCx *cx, TtBody *body);

/* ---- tt_print.c, tt_parse.c ----
 * One node is `(name key=value ... child ...)`; the names are those in tt_nodes.def. Types are written by ty_print in
 * double quotes, declarations as dcl_full_name gives them, `@"M.Box.set(_:at:)"`, with `#"<type>"` behind every function,
 * init and subscript. Every expression has ty=; lvalue and loc=line:col are written when set. Example:
 *
 *   decls { struct Box { var n: Int; func get() -> Int; mutating func up() } }
 *   opaque @"M.shape()" { "M.Circle" }
 *   body @"M.Box.get()"#"() -> Swift.Int" {
 *     (return (member ty="Swift.Int" ref=@"M.Box.n" direct base=(var ty="M.Box" ref=@"self")))
 *   }
 *   body @"M.Box.up()"#"() -> ()" {
 *     (expr (assign ty="()" (member ty="Swift.Int" lvalue ref=@"M.Box.n" direct base=(var ty="M.Box" lvalue ref=@"self"))
 *                           (int ty="Swift.Int" text="1" ...)))
 *   }
 *
 * Names of variables, parameters and local functions are not unique in a body: the first `x` that the text declares is
 * @"x", the second @"x~2", and so on. An `opaque` line, behind the decls, says what lies behind the `some` results of a
 * declaration (dcl_set_opaque), since `decls` has no bodies. All attributes of every node, in order:
 *
 *   REF        ref=@".."#".." subs="<..>" dispatch=class|super|witness|objc|objc_super|value conf=".." allocating direct
 *              base=(..)
 *   HOP        hop=none|caller|self|param|erased|"<actor type>" actor=(..)
 *   literals   text=".." negative conf=".." init=@".."#".." raw=".."
 *   array, dict, tuple            conf=".." init=@".."#".." items
 *   var, func, member, selector   REF          elem  index=N (e)      placeholder  hole=N      type  nothing
 *   call, case, subscript         REF or value=(..); func="<type>" order="1 0" throws async HOP
 *                                 args: (e) | local_default=(e) | variadic=(array ..) | pack={(e) ..}
 *   load       throws async HOP (place)        is, as_opt, as_force   to="T" bridges (e)
 *   convert    how=wrap explicit confs={"T: P" ..} hole=N inner=(..) hole2=N inner2=(..) elems={(e) ..} (e)
 *   open, let, make_escapable     hole=N opened=N value=(..) body=(..)
 *   available  version="27.0.0" negated        default_arg   func=@".."#".." param=N subs=".."
 *   builtin    name=".." subs="<..>" (e) ..
 *   keypath    root="T" value="T" parts: (stored|computed ty=".." REF args={(e) ..} equatable={".."} hashable={".."})
 *              (chain|force|wrap ty="..") (tuple ty=".." index=N)
 *   closure    number=N auto iso=HOP-word params={(param @"x" ty=".." own=inout|borrowing|consuming) ..}
 *              captures={(value|box|address|weak|unowned|unmanaged|metatype var=@"x" inner=@"y" ty=".." init=(..)) ..}
 *              { stmts }
 *   statements (expr (e))  (let_var pat=(..) init=(..))  (func @"name" ty=".." as closure)  (type @"..")  (return (e))
 *              while, repeat, for_in, switch, do, if and block may have id=N; (break to=N) (continue to=N)
 *              (fallthrough to=<clause>)
 *              (if cond=(e) cond=(match pat=(..) (e)) .. then={ } else={ })   (guard cond=.. else={ })
 *              (while cond=.. do={ })
 *              (for_in async pat=(..) iterator=(..) hole=N next=(..) where=(..) do={ })
 *              (switch subject=(..) (clause default unknown pat=(..) where=(..) .. do={ }) ..)
 *              (do thrown=".." exhaustive do={ } (clause ..) ..)
 *   patterns   (any ty) (var ty let|var @"x" ref=weak|unowned|unmanaged) (tuple ty ..) (case ty ref=@".." ..)
 *              (some ty (..)) (bool ty true|false) (is ty to="T" (..)) (expr ty hole=N (e))
 *   bodies     body @".."#".." refused="<reason>" { stmts }      accessors: @"M.Box.n.get"
 *   globals    global top_level pat=(..) { stmts }               main { stmts }
 *
 * Substitutions and conformances are written as in ty.h: subs="<Swift.Int>", conf="M.A: M.P".
 * `decls { ... }` is Swift source without bodies; it is parsed by the ordinary parser and read by dcl_add_source.
 * The standard library comes from the SDK image, or without one from tests/one/prelude.swift. */
void tt_print_file(OneCx *cx, OneText *out, const TtFile *file);
void tt_print_body(OneCx *cx, OneText *out, const TtBody *body);
void tt_print_expr(OneCx *cx, OneText *out, const TtExpr *e);
/* NULL with *why ("line:col: reason") if the text is wrong. */
TtFile *tt_parse(OneCx *cx, const char *text, const char **why);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_TT_H */
