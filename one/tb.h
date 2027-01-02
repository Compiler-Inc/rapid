/*
 * tb.h: what the files of the tree builder share. Private to tb_*.c; everybody else uses tt.h.
 *
 *   P12  tb_file.c tb_expr.c tb_call.c tb_ref.c tb_keypath.c     expressions, calls, names, files
 *   P13  tb_conv.c tb_closure.c tb_stmt.c tb_pattern.c tb_hop.c  conversions, bodies, statements, patterns, hops
 *
 * Every function that returns a pointer gives NULL after a refusal, and takes NULL from another one without a second
 * refusal: tb_convert(f, NULL, ...) is NULL. One that returns bool gives false. After a refusal the body is marked with
 * tb_failed and the next statement is tried, so that the report lists every reason.
 */
#ifndef RAPIDC_ONE_TB_H
#define RAPIDC_ONE_TB_H

#include "tq.h"
#include "tt.h"

/* A statement that `break` and `continue` may lead to. On the C stack of the builder. */
typedef struct TbJump {
    struct TbJump *up;
    TtStmt *stmt;
    StrView label;
    bool is_loop, is_switch;
} TbJump;

/* A `catch` without a pattern: its variable `error` is found at its first use. On the C stack too. */
typedef struct TbCatch {
    struct TbCatch *up;
    TtPat *pat;                     /* ANY until then */
} TbCatch;

typedef struct TbCounters { uint32_t closures, autoclosures; } TbCounters;

/* One function, accessor, closure, autoclosure or initial value while its body is built. */
/* The whole argument, or the right side of the assignment, that is built now. What is wrong with giving a function that
 * may not escape is said in terms of it. */
typedef struct TbGiven {
    const AstExpr *expr;            /* NULL: neither */
    bool is_argument;
    const Ty *param;                /* what the declaration `to` says of the parameter, NULL if that is not known */
    const Dcl *to;
} TbGiven;

typedef struct TbFn {
    OneCx *cx;
    const TqApi *tq;
    TtFile *file;                   /* NULL for a late body */
    struct TbFn *outer;             /* closures and local functions */
    TtBody *body;
    const Dcl *scope;               /* the nearest function, variable or type */
    const Ty *result;               /* what `return` wants */
    struct TbLocals *locals;        /* shared by a function and all closures in it */
    uint32_t node;                  /* of this body in `locals` */
    TbCounters *counters;           /* an autoclosure shares those of the code around it */
    TbCounters own;
    TbJump *jumps;
    TbCatch *catches;
    uint32_t clause, clause_count;  /* of the innermost switch, for `fallthrough` */
    bool in_stmt_value;             /* inside `if` or `switch` used as a value */
    const Dcl *self;                /* what `self`, written or implied, means here. P13 sets it: the parameter, or
                                     * the variable of that name while it is in scope. NULL: none */
    bool in_list;                   /* inside a value of a capture list */
    bool bound;                     /* P12: an OPT_BIND waits for its OPT_SCOPE */
    uint32_t write_depth;           /* >0 while building an assignment LHS or inout place (allows weak optional writeback) */
    struct TbOpen *opens;           /* P12: existentials opened for a place, their OPEN still to be written */
    TbGiven given;
    const SrcLoc *call_place;       /* inside what a default argument like `#line` stands for: the call that left it out */
    const struct TbDefaultUse *active_default;   /* defaults of local functions being built in this body */
} TbFn;

#define tb_refuse(f, why, cap, loc, ...) one_refuse((f)->cx, ONE_TREE, ONE_WHY_##why, ONE_CAP_##cap, (loc), __VA_ARGS__)
static inline void tb_failed(TbFn *f) { f->body->refused = true; }

/* ---- P12 ---- */

/* `e` with the type that TqApi.type gives. A place that can be written has `lvalue` set and is not loaded. Everything
 * that needs a value calls tb_value. Weak and unowned storage, and a property of an opened existential, come as
 * values. */
TtExpr *tb_expr(TbFn *f, const AstExpr *e);
/* The call that the checker describes, with argument `given` already built, not converted yet: `~=` of a pattern. */
TtExpr *tb_call_with(TbFn *f, const TqCall *call, uint32_t given, TtExpr *value, SrcLoc loc);
/* A type declared inside a function: put into file->types, its members built. */
bool tb_local_type(TbFn *f, const Dcl *type);

/* ---- P12, among its own files ---- */

/* tb_alias.c: refuses a call that lends the same place twice. The rest of the body is still built, to find more errors. */
void tb_check_aliases(TbFn *f, const TtCall *call);

/* An existential whose value is used by a place that is still being built: `p.x` in `p.x = 1`. The first expression
 * around it that is a value becomes the body of the OPEN node. What has to be evaluated before the value of a later one
 * stands between them as a LET. */
typedef struct TbOpen {
    struct TbOpen *up;
    TtExpr *node;                   /* OPEN or LET, type and body missing */
} TbOpen;

static inline const GenSig *tb_sig(const TbFn *f) { return f->body->sig; }
/* tt_expr, and the type is noted. */
TtExpr *tb_node(TbFn *f, TtExprKind kind, const Ty *ty, SrcLoc loc);
TtExpr *tb_hole(TbFn *f, uint32_t hole, const Ty *ty, SrcLoc loc);
/* The expression inside parentheses. */
const AstExpr *tb_core(const AstExpr *e);
SrcLoc tb_name_loc(const AstExpr *e);                      /* where the name of a function stands that is called or taken */

/* tb_expr.c. One link of a chain, not loaded: `x?` sets f->bound, and a place behind an existential leaves an entry in
 * f->opens. A value never does. */
TtExpr *tb_link(TbFn *f, const AstExpr *e);
/* The value in a link, storage of weak and unowned references included. `ast` is what was read. */
TtExpr *tb_read(TbFn *f, const AstExpr *ast, TtExpr *link);
/* The same as a T for storage of type T!, if `ast` is used so. A place stays one. */
TtExpr *tb_forced(TbFn *f, const AstExpr *ast, TtExpr *e);
bool tb_is_type_expr(TbFn *f, const AstExpr *e);
bool tb_is_self_member(const AstExpr *e);                          /* `x.self`: x itself */
/* The substitutions for `member` of `type`, or of a protocol that `type` conforms to. *out NULL: it is not generic. */
bool tb_member_substs(TbFn *f, const Dcl *member, const Ty *type, SrcLoc loc, const Substs **out);

/* tb_ref.c. What is done with a member decides what its base has to be. */
typedef enum TbUse {
    TB_USE_FUNC = 0,                /* called, or taken as a function */
    TB_USE_STORAGE,                 /* a property or subscript: read or written, that is not known yet */
} TbUse;
typedef struct TbMember {
    TtRef ref;                      /* complete */
    const Ty *opened;               /* the base was opened: its type in this body. The answers call it number 0 */
    bool lvalue;                    /* STORAGE: it can be written */
    bool only_read;                 /* STORAGE: it lies in memory that others change, but the setter is out of reach here */
    bool is_ref;                    /* STORAGE: weak or unowned */
    TyRefKind ref_kind;
} TbMember;
/* `written`: the base in the source, NULL if it is implied. `use`: the whole expression, NULL if there is none. */
bool tb_member(TbFn *f, const TqRef *r, TbUse how, const AstExpr *use, const AstExpr *written, SrcLoc loc,
               TbMember *out);
/* What is inside the box, as ty_opened(cx, hole, ...). Leaves an entry in f->opens. NULL after a refusal. */
TtExpr *tb_open_box(TbFn *f, TtExpr *box, uint32_t hole);
/* A type of the answers, with the number of the opened type that this use has. */
const Ty *tb_own_type(TbFn *f, const TbMember *m, const Ty *t);
/* A name, member or operator that is not called. */
TtExpr *tb_ref(TbFn *f, const TqRef *r, const AstExpr *use, const AstExpr *written, SrcLoc loc);
TtExpr *tb_type_value(TbFn *f, const Ty *metatype, SrcLoc loc);
void tb_drop_type_base(TtRef *ref);
/* The self of the body, as it is held. NULL after a refusal. */
TtExpr *tb_self(TbFn *f, const Dcl *self, const Ty *ty, SrcLoc loc);
bool tb_is_member(const Dcl *d);
/* May this use touch the memory of a stored property? `on_self`: the base is the self of the body. */
bool tb_is_direct(TbFn *f, const Dcl *d, const DclStorage *s, TtDispatch dispatch, bool on_self);
TtDispatch tb_dispatch(TbFn *f, const TqRef *r, bool dynamic_base);
/* The conformance of Self that a requirement of `proto` is found through. NULL: none. */
const Conf *tb_self_conf(const Substs *subs, const Dcl *proto);

/* An argument has opened existentials: those above `mark`. Their values must not be evaluated before `*first`, the base
 * or the called value, and the `count` arguments that come before in `order`. */
bool tb_keep_order(TbFn *f, TbOpen *mark, TtExpr **first, TtArg *args, const uint32_t *order, uint32_t count);

/* tb_call.c. CALL, SUBSCRIPT, operators. */
TtExpr *tb_call(TbFn *f, const AstExpr *e);
/* The arguments of a call, evaluated in `order`, defaults last. `m` NULL: a function value. */
typedef struct TbArgs {
    const TqArg *args;
    uint32_t count;
    const uint32_t *order;
    uint32_t order_count;
    const Ty *func_type;            /* with the types of this use */
    const TbMember *m;
    const AstExpr *use;             /* the call; NULL: none is written, so #line and its like have no place */
    uint32_t given;                 /* UINT32_MAX: none */
    TtExpr *value;
    TtExpr **first;                 /* evaluated before all arguments; NULL: nothing */
    TtExpr *const *opened;          /* per argument: what was taken out of its box, or NULL. NULL: no box was opened */
    const Ty *outside;              /* with `opened`: func_type as the code around the call sees it */
} TbArgs;
bool tb_args(TbFn *f, const TbArgs *a, SrcLoc loc, TtArg **out, uint32_t **order);
/* `&place` for a parameter of type `want`, which may be a pointer type. */
SrcLoc tb_start_of(const AstExpr *e);                      /* the place of a member or a call is its name or its parenthesis */
TtExpr *tb_inout(TbFn *f, const AstExpr *place, const Ty *want);

/* tb_keypath.c */
TtExpr *tb_keypath(TbFn *f, const AstExpr *e);
/* `x[keyPath: p]`; *is_one false: it is another subscript. */
TtExpr *tb_apply_keypath(TbFn *f, const AstExpr *e, bool *is_one);
TtExpr *tb_dynamic(TbFn *f, const TqRef *r, const AstExpr *written, SrcLoc loc);
TtExpr *tb_builtin(TbFn *f, const AstExpr *e, const TqCall *call);

/* tb_expr.c: #line, #function and the others, as they are at `loc` in this body, for the literal `lit`. */
TtExpr *tb_magic(TbFn *f, const TqApi *tq, const AstExpr *lit, const Ty *want, SrcLoc loc);
/* A string as a value of the type that `lit` says. */
TtExpr *tb_string(TbFn *f, const TqLiteral *lit, StrView text, SrcLoc loc);

/* ---- P13: conversions, tb_conv.c ---- */

/* The value of `e` as its place wants it: loaded, forced if it is a T! used as T, converted. */
TtExpr *tb_value(TbFn *f, const AstExpr *e);
/* The same where the builder knows the type of the place; the checker must agree. */
TtExpr *tb_value_as(TbFn *f, const AstExpr *e, const Ty *want);
/* The value with the type it has by itself: subject of a switch, statement of its own. */
TtExpr *tb_value_any(TbFn *f, const AstExpr *e);
TtExpr *tb_forced_to(TbFn *f, TtExpr *e, const Ty *want);     /* a T! as the T that is `want`; everything else as it is */
/* tb_value for an expression that is already built. `want` NULL: ask the checker. */
TtExpr *tb_fit(TbFn *f, const AstExpr *ast, TtExpr *e, const Ty *want);
/* tt_convert under the signature of the body. */
TtExpr *tb_convert(TbFn *f, TtExpr *e, const Ty *want, bool is_explicit);
/* The same, and tb_value_as, for an argument of a function or method of a header: C knows fewer kinds of pointers. */
TtExpr *tb_convert_for_c(TbFn *f, TtExpr *e, const Ty *want);
TtExpr *tb_value_for_c(TbFn *f, const AstExpr *e, const Ty *want);
/* A value that leaves the body, a branch or a closure: as tb_value_as, and `Never` fits every type. */
TtExpr *tb_result(TbFn *f, const AstExpr *e, const Ty *want);

/* ---- P13: bodies, closures and captures, tb_closure.c ---- */

/* The whole body of a function, init, deinit or accessor, with parameters, captures and isolation. `outer` NULL: not a
 * local one. Never NULL; `refused` is set if a part failed. */
TtBody *tb_func(OneCx *cx, const TqApi *tq, TtFile *file, TbFn *outer, const Dcl *func);
/* A body without a function: an initial value, a default argument. `value` is returned as a `want`. */
TtBody *tb_initial_value(OneCx *cx, const TqApi *tq, TtFile *file, const Dcl *scope, const AstExpr *value,
                         const Ty *want);
/* By hand: tb_open, then declare parameters, build, tb_close. `result` is what `return` wants. */
void tb_open(TbFn *f, OneCx *cx, const TqApi *tq, TtFile *file, TbFn *outer, TtBody *body, const Dcl *scope,
             const Ty *result, bool escapes);
bool tb_close(TbFn *f);

typedef enum TbVarKind { TB_LET = 0, TB_VAR, TB_INOUT } TbVarKind;
/* A variable, parameter or `self` of this body. `type` is that of the value in it. */
void tb_declare(TbFn *f, const Dcl *d, TbVarKind kind, const Ty *type);
/* EVERY name that means a variable, parameter, self or local function goes through here before it is put into a node:
 * notes the capture and gives the Dcl to use. Other declarations come back as they are. */
const Dcl *tb_local(TbFn *f, const Dcl *d, SrcLoc loc);
/* May this body write to it? A `var`, an `inout` or `consuming` parameter, self of a mutating function. */
bool tb_local_is_place(TbFn *f, const Dcl *d);
/* `e` for a call that keeps it. A parameter that is `consuming` ends there, as if `consume` were written. */
TtExpr *tb_hand_on(TbFn *f, TtExpr *e);
/* For every type written into a node: dynamic Self inside a closure is a capture too. */
void tb_note_type(TbFn *f, const Ty *t);

TtExpr *tb_closure(TbFn *f, const AstExpr *e);
/* The capture list of a closure of this body; its values are evaluated where the closure is made. Nobody has used them yet:
 * they may be replaced by what gives the same. NULL: it has none. */
TtCapture *tb_listed(TbFn *f, const TtBody *closure, uint32_t *count);
/* `e` as argument of an autoclosure parameter of function type `func`. */
TtExpr *tb_autoclosure(TbFn *f, const AstExpr *e, const Ty *func);
DclIso tb_autoclosure_iso(const TbFn *f, const TyFunc *func);

/* tb_implicit.c: a closure of type `func` that the source does not write. `held`, if any, is evaluated outside and is
 * captures[0]; the parameters are declared. tb_implicit_close gives the closure that returns `value`; NULL: refused. */
bool tb_implicit_open(TbFn *g, TbFn *f, const Ty *func, DclIso iso, const char *name, TtExpr *held, SrcLoc loc);
bool tb_implicit_open_keypath(TbFn *g, TbFn *f, const Ty *func, DclIso iso, const char *name, TtExpr *held, SrcLoc loc);
TtExpr *tb_implicit_close(TbFn *g, TbFn *f, TtExpr *value);
TtExpr *tb_implicit_var(TbFn *f, const Dcl *d, const Ty *type, SrcLoc loc);
TtExpr *tb_init_value(TbFn *f, const TtRef *made, const Ty *func, SrcLoc loc);
/* A case with values as a function of them. */
TtExpr *tb_case_function(TbFn *f, const TtRef *the_case, const Ty *func, SrcLoc loc);

/* ---- P13: statements and patterns, tb_stmt.c, tb_pattern.c ---- */

bool tb_stmts(TbFn *f, AstStmt *const *stmts, uint32_t count, TtStmt *const **out, uint32_t *out_count);
/* Fills f->body->stmts. */
bool tb_fill_body(TbFn *f, const TqBody *body);
/* EXPR_IF, EXPR_SWITCH, EXPR_DO, or such a statement as the only one of a body, as a value of type `ty`. */
TtExpr *tb_stmt_value(TbFn *f, const AstStmt *s, const Ty *ty);
/* `ty`: the type of the value the pattern looks at. Declares its variables. */
TtPat *tb_pattern(TbFn *f, const AstPattern *p, const Ty *ty);

/* ---- P13: effects and isolation, tb_hop.c ---- */

/* The value in a place, with the hop, throws and async of the read that `ast` stands for (NULL: none of them). */
TtExpr *tb_load(TbFn *f, const AstExpr *ast, TtExpr *place);
/* For a place that is the base of another: loaded here if the storage belongs to another actor, else as it is. */
TtExpr *tb_border(TbFn *f, const AstExpr *ast, TtExpr *place);
/* Puts the hop of `use` into a finished CALL or SUBSCRIPT node. Gives the node, or a LET around it that evaluates the
 * actor once. */
TtExpr *tb_hop_call(TbFn *f, const AstExpr *use, TtExpr *call);

/* ---- P13, among its own files ---- */

void tb_declare_func(TbFn *f, const Dcl *func);
void tb_escape_local(TbFn *f, const Dcl *d);
void tb_declare_computed(TbFn *f, const Dcl *var, TbVarKind kind, const Ty *type, bool has_memory,
                         const Dcl *const *accessors, uint32_t count);
void tb_declare_ref(TbFn *f, const Dcl *var, TbVarKind kind, const Ty *type, TyRefKind ref);
void tb_declare_same(TbFn *f, const Dcl *var, const Dcl *first);
TtExpr *tb_async_value(TbFn *f, const AstExpr *e, const Ty *ty, const Ty *thrown);
TtStmt *tb_return(TbFn *f, const AstExpr *e, SrcLoc loc);
bool tb_is_value_stmt(const AstStmt *s);
/* What `#available(...)` asks of our platform: the least version, 0 if it is left to the `*`. `negated`: #unavailable. */
bool tb_available(OneCx *cx, const AstCondition *c, uint32_t *version, bool *negated);
TtExpr *tb_condition(TbFn *f, const AstExpr *e);
bool tb_clause(TbFn *f, AstPattern *const *pats, AstExpr *const *wheres, uint32_t count, const Ty *ty, TtClause *out);
bool tb_always_matches(TbFn *f, const TtPat *p);
bool tb_converts(TbFn *f, const Ty *from, const Ty *to);
TtPat *tb_new_pat(TbFn *f, TtPatKind kind, const Ty *ty, SrcLoc loc);

#endif /* RAPIDC_ONE_TB_H */
