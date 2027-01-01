/*
 * tq_script.c: the answers of tq.h read from a text, so that the tree builder is tested without a checker.
 *
 * The text belongs to the source in cx->source, whose declarations are entered already. It is a list of items; each
 * begins with a word at the start of a line, and what follows is indented or on the same line. Nodes have the form
 * `(word key=value ...)`, types and names are written as in the text form of tt.h.
 *
 * An item points at a piece of the source by its line and its text, in the spelling of ds_print_expr, and with nth=2 at
 * the second one of that text in the line. If nothing fits, the message lists what the line has.
 *
 *   in @"M.f(_:)"#".."                 what follows stands in that body: its generic parameters and its variables. A new
 *                                      `in` forgets the variables. @"x" is a variable, @"x~2" the second one of that name
 *   expr 5 "a + b" type=".." want=".." lvalue forces|keeps iso=.. thrown=".."|none replaced="<source>"
 *        (ref ..) (call ..) (closure ..) (literal ..) (key_path ..) (hop ..)
 *                                      want: the same as type, if left out. lvalue left out: it is none. Neither `forces`
 *                                      nor `keeps`: not decided. No hop: none is needed. iso and thrown: of a closure
 *                                      In a text, \" \\ and \x0a are one character; any other backslash is itself: "\S.a"
 *   type 5 "[Int]" is=".."             TqApi.written
 *   pattern 5 "x" type=".." case=@".." (call ..) var=@"x" let|var ref=weak|unowned|unmanaged
 *                                      var with let or var makes the variable. Without them it is that of the declaration
 *                                      which the pattern belongs to (dcl_add_local), or one that is there already
 *   let 5 "x" type=".." async_thrown=".."|none        one binding of `let` or `var`, by its pattern
 *   func 5 @"name" of=@".."            a local function declared in that line (dcl_add_local), so that it can be named.
 *                                      `of`: the function around it, if that is not the one of `in`
 *   for 5 (for_in ..)                  do 5 thrown=".."|none       throw 5 thrown=".."|none
 *   body @"M.f()"#".." source=".." drops_value implicit_return      without source: as written
 *   gap @"M.f()"#".." at=5:3           one expression without an answer; of a variable: in its initial value; param=N: in
 *                                      the default of that parameter
 *
 * The parts of an item:
 *   (ref @".."#".." expr|self|type|super|module subs=".." of=".." direct opens unbound self=@"self" dynamic="..")
 *        `of`: the type the member was looked up in. `dynamic`: the subscript that a member found at run time stands
 *        for, as source; what it says gets items of its own, in the same line
 *   (call (ref ..) func=".." args={..} order="1 0" throws)           kinds other than FUNC: value, cast, macro, builtin="name"
 *        args    N: operand N; default; given: the value that a pattern looks at; (variadic N ..) (pack N ..) (splat N)
 *                (forward N) (opened N as="..": the box N is opened as that type). Left out: operand N for parameter N
 *                Operands are the arguments as written, closures behind the parentheses last; of an operator its two sides
 *        order   left out: that of the parameters which have an operand
 *        A box that is opened for argument N is @opened(4294967295 - N, ..) in subs= and any P in func=
 *   (closure ty=".." params={(param @"x" ty="..") ..} captures={(capture @"y" ty=".." let|var ref=weak) ..}
 *            source=".." inherits_actor keeps_actor checks_actor older drops_value)
 *   (literal ty=".." conf=".." init=@".." raw="..")
 *   (key_path ty=".." root=".." value=".." function (member (ref ..) ty="..") (subscript (ref ..) args={..} hashable={".."}
 *             ty="..") (chain|force|wrap|self ty="..") (tuple index=N ty=".."))
 *   (hop to=<word of tt.h> suspends throws)                          a hop is needed, or without `to` only the effects
 *   (for_in sequence=".." type=".." iterator=".." element=".." make=@".." next=@".." thrown=".." async iso=..)
 *
 * What the text does not say is "not known", and `why` then says what was asked.
 */
#include "tt_text.h"

#include "desugar.h"
#include "parser.h"
#include "tq.h"

/* ---- Pieces of the source, by line ---- */

typedef enum PieceKind { P_EXPR = 0, P_TYPE, P_PATTERN, P_BINDING, P_FUNC, P_FOR, P_DO, P_THROW } PieceKind;

typedef struct Piece {
    PieceKind kind;
    void *node;                     /* BINDING: the AstPatternBinding */
    AstDecl *decl;                  /* PATTERN, BINDING: the declaration it belongs to */
    uint32_t index;                 /* BINDING: its number there. PATTERN: that of its name */
    uint32_t line;
    const char *text;               /* when first asked for */
    struct Piece *next;             /* in the same line */
} Piece;

typedef struct Line { Piece *first, *last; } Line;

typedef struct Answer {
    const Ty *type, *want, *written;
    bool lvalue, forces, forces_known, thrown_known;
    const Ty *thrown;
    bool iso_known;
    DclIso iso;
    const AstExpr *replaced;
    const TqRef *ref;
    const TqCall *call;
    const TqClosure *closure;
    const TqLiteral *literal;
    const TqKeyPath *key_path;
    const TqForIn *for_in;
    const TqBody *body;
    const Dcl *case_, *var;
    TqHop hop;
} Answer;

typedef struct Owner {
    AstDecl *decl;
    uint32_t index;                 /* the names of the whole declaration are counted, as in Dcl.sub */
} Owner;

typedef struct Gap {
    uint32_t sub;
    SrcLoc loc;
    const struct Gap *next;         /* of the same declaration */
} Gap;

typedef struct Gaps { Gap *first, *last; } Gaps;

typedef struct Script {
    TqApi api;
    OneCx *cx;
    TxReader r;
    TtMap lines;                    /* number of a line to its Line */
    TtMap answers;                  /* node of the source, declaration or binding to its Answer */
    TtMap gaps;                     /* declaration to its Gaps */
    TtMap owners;                   /* pattern of a `let` or `var` to its Owner */
    TtBody around;
    uint32_t line;                  /* of the source, that the item being read is about */
    const char *why;
} Script;

static const void *line_key(uint32_t line) { return (const void *)((uintptr_t)(line + 1) << 3); }

static Piece *add_piece(Script *s, PieceKind kind, void *node, uint32_t line) {
    void **slot = tt_map_at(&s->lines, line_key(line));
    if (!*slot) *slot = ONE_NEW(s->cx->arena, Line);
    Line *l = *slot;
    Piece *p = ONE_NEW(s->cx->arena, Piece);
    p->kind = kind;
    p->node = node;
    p->line = line;
    if (l->last) l->last->next = p;
    else l->first = p;
    l->last = p;
    return p;
}

static DsWalk see_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    if (*slot) add_piece(ctx, P_EXPR, *slot, (*slot)->loc.line);
    return DS_GO;
}

static DsWalk see_type(void *ctx, AstType **slot, const DsScope *scope) {
    (void)scope;
    if (*slot) add_piece(ctx, P_TYPE, *slot, (*slot)->loc.line);
    return DS_GO;
}

static DsWalk see_pattern(void *ctx, AstPattern **slot, const DsScope *scope) {
    (void)scope;
    if (*slot) add_piece(ctx, P_PATTERN, *slot, (*slot)->loc.line);
    return DS_GO;
}

static void own_names(Script *s, AstDecl *d, const AstPattern *p, uint32_t *count) {
    if (!p) return;
    if (p->kind == PAT_VALUE_BINDING) own_names(s, d, p->as.binding.inner, count);
    if (p->kind == PAT_TUPLE)
        for (uint32_t i = 0; i < p->as.tuple.elem_count; i++) own_names(s, d, p->as.tuple.elems[i].pat, count);
    if (p->kind != PAT_IDENT) return;
    Owner *o = ONE_NEW(s->cx->arena, Owner);
    o->decl = d;
    o->index = (*count)++;
    *tt_map_at(&s->owners, p) = o;
}

static DsWalk see_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    Script *s = ctx;
    AstDecl *d = *slot;
    uint32_t names = 0;
    (void)scope;
    if (!d) return DS_GO;
    if (d->kind == DECL_FUNC) add_piece(s, P_FUNC, d, d->loc.line);
    if (d->kind != DECL_VAR && d->kind != DECL_LET) return DS_GO;
    for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
        AstPatternBinding *b = &d->as.var_decl.bindings[i];
        Piece *p = add_piece(s, P_BINDING, b, b->pattern ? b->pattern->loc.line : d->loc.line);
        p->decl = d;
        p->index = i;
        own_names(s, d, b->pattern, &names);
    }
    return DS_GO;
}

static DsWalk see_stmt(void *ctx, AstStmt **slot, const DsScope *scope) {
    Script *s = ctx;
    AstStmt *st = *slot;
    (void)scope;
    if (!st) return DS_GO;
    if (st->kind == STMT_FOR_IN) add_piece(s, P_FOR, st, st->loc.line);
    if (st->kind == STMT_DO) add_piece(s, P_DO, st, st->loc.line);
    if (st->kind == STMT_THROW) add_piece(s, P_THROW, st, st->loc.line);
    return DS_GO;
}

static DsVisitor index_visitor(Script *s) {
    return (DsVisitor){.ctx = s, .decl = see_decl, .stmt = see_stmt, .expr = see_expr, .type = see_type,
                       .pattern = see_pattern};
}

/* ---- Finding a piece by its text ---- */

/* The printer knows expressions and declarations. A pattern or type is printed as part of `let ...`. */
static const char *text_of(Script *s, const AstPattern *pattern, AstType *type, const char *before) {
    AstPattern any = {.kind = PAT_WILDCARD};
    AstPatternBinding binding = {.pattern = &any, .type = type};
    AstPattern copy;
    if (pattern) {
        copy = *pattern;
        binding.pattern = &copy;
    }
    AstDecl d = {.kind = DECL_LET};
    d.as.var_decl.bindings = &binding;
    d.as.var_decl.binding_count = 1;
    DsPrintOptions o = {.keep_dollar = true};
    const char *why = NULL, *text = ds_print_decl(s->cx->arena, &d, &o, &why);
    size_t skip = strlen(before);
    return text && strncmp(text, before, skip) == 0 ? text + skip : "";
}

static const char *piece_text(Script *s, Piece *p) {
    if (p->text) return p->text;
    DsPrintOptions o = {.keep_dollar = true};
    const char *why = NULL;
    switch (p->kind) {
    case P_EXPR: p->text = ds_print_expr(s->cx->arena, p->node, &o, &why); break;
    case P_TYPE: p->text = text_of(s, NULL, p->node, "let _: "); break;
    case P_PATTERN: p->text = text_of(s, p->node, NULL, "let "); break;
    case P_BINDING: p->text = text_of(s, ((AstPatternBinding *)p->node)->pattern, NULL, "let "); break;
    default: break;
    }
    if (!p->text) p->text = "";
    return p->text;
}

static void complain(Script *s, const TxNode *n, PieceKind kind, uint32_t line) {
    static const char *const what[] = {"expression", "type", "pattern", "binding", "function", "for", "do", "throw"};
    OneText t = {s->cx->arena, NULL, 0, 0};
    const Line *l = tt_map_get(&s->lines, line_key(line));
    one_text(&t, "no such %s in line %u; it has", what[kind], line);
    uint32_t start = t.count;
    for (Piece *p = l ? l->first : NULL; p; p = p->next)
        if (p->kind == kind) one_text(&t, " `%s`", piece_text(s, p));
    if (t.count == start) one_text(&t, " none");
    tx_fail(&s->r, n, "%s", t.items);
}

/* `LINE "text" nth=N`. Kinds without a text are counted only. */
static Piece *take_piece(Script *s, TxNode *n, PieceKind kind) {
    TxReader *r = &s->r;
    TxNode *at = n->first, *text = kind <= P_BINDING ? tx_need_positional(r, n, TX_STRING, "the text") : NULL;
    if (!at || at->key.len || at->kind != TX_WORD) tx_fail(r, n, "the number of the line has to come first");
    if (r->error) return NULL;
    uint32_t line = tx_number(r, at), nth = tx_take_number(r, n, "nth");
    at->used = true;
    const Line *l = tt_map_get(&s->lines, line_key(line));
    for (Piece *p = l && !r->error ? l->first : NULL; p; p = p->next) {
        if (p->kind != kind || (text && !sv_eq_cstr(text->text, piece_text(s, p)))) continue;
        if (nth <= 1) return p;
        nth--;
    }
    if (!r->error) complain(s, text ? text : at, kind, line);
    return NULL;
}

static Answer *answer_at(Script *s, const void *node) {
    void **slot = tt_map_at(&s->answers, node);
    if (!*slot) *slot = ONE_NEW(s->cx->arena, Answer);
    return *slot;
}

/* ---- Source that a script brings along ---- */

typedef struct Shift { uint32_t lines, cols; } Shift;       /* `cols`: what stands before the source in its first line */

static void move(const Shift *by, SrcLoc *loc) {
    if (loc->line == 1 && loc->col > by->cols) loc->col -= by->cols;
    if (loc->line) loc->line += by->lines;
}
static DsWalk move_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    if (*slot) move(ctx, &(*slot)->loc);
    return DS_GO;
}
static DsWalk move_stmt(void *ctx, AstStmt **slot, const DsScope *scope) {
    (void)scope;
    if (*slot) move(ctx, &(*slot)->loc);
    return DS_GO;
}
static DsWalk move_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)scope;
    if (*slot) move(ctx, &(*slot)->loc);
    return DS_GO;
}
static DsWalk move_type(void *ctx, AstType **slot, const DsScope *scope) {
    (void)scope;
    if (*slot) move(ctx, &(*slot)->loc);
    return DS_GO;
}
static DsWalk move_pattern(void *ctx, AstPattern **slot, const DsScope *scope) {
    (void)scope;
    if (*slot) move(ctx, &(*slot)->loc);
    return DS_GO;
}

/* Its first line gets the number `line`, and its pieces can be pointed at like all others. */
static AstDecl *read_source(Script *s, const TxNode *n, const char *before, const char *after, uint32_t line) {
    char *text = one_printf(s->cx->module->arena, "%s%.*s%s", before, TX_SV(n->text), after);
    ParseResult result = {0};
    SourceFile *file = parse_source_file(s->cx->module->arena, text, (uint32_t)strlen(text), &result);
    if (!file || !result.ok || file->decl_count != 1) {
        tx_fail(&s->r, n, "the source does not parse: %s",
                result.first_error.msg ? result.first_error.msg : "one piece is expected");
        return NULL;
    }
    Shift shift = {line ? line - 1 : 0, (uint32_t)strlen(before)};
    DsVisitor mover = {.ctx = &shift, .decl = move_decl, .stmt = move_stmt, .expr = move_expr, .type = move_type,
                       .pattern = move_pattern};
    ds_walk_decl(&mover, &file->decls[0], NULL);
    DsVisitor index = index_visitor(s);
    ds_walk_decl(&index, &file->decls[0], NULL);
    return file->decls[0];
}

static const AstExpr *source_expr(Script *s, const TxNode *n, uint32_t line) {
    AstDecl *d = n ? read_source(s, n, "let _ = ", "\n", line) : NULL;
    return d && d->kind == DECL_LET && d->as.var_decl.binding_count == 1 ? d->as.var_decl.bindings[0].init : NULL;
}

static AstStmt *const *source_stmts(Script *s, const TxNode *n, uint32_t line, uint32_t *count) {
    AstDecl *d = read_source(s, n, "func _script() { ", "\n}\n", line);
    *count = d && d->kind == DECL_FUNC ? d->as.func_decl.body_count : 0;
    return *count ? d->as.func_decl.body : NULL;
}

/* ---- The parts of an answer ---- */

typedef struct Operands {
    const AstExpr **items;
    uint32_t count;
} Operands;

static void add_operand(Operands *o, const AstExpr *e) { if (e) o->items[o->count++] = e; }

static Operands operands_of(OneCx *cx, const AstCallArg *args, uint32_t count, const AstTrailingClosure *more,
                            uint32_t more_count) {
    Operands o = {ONE_NEW_N(cx->arena, const AstExpr *, (size_t)count + more_count + 1), 0};
    for (uint32_t i = 0; i < count; i++) add_operand(&o, args[i].value);
    for (uint32_t i = 0; i < more_count; i++) add_operand(&o, more[i].closure);
    return o;
}

static Operands operands(OneCx *cx, const AstExpr *e) {
    Operands two = {ONE_NEW_N(cx->arena, const AstExpr *, 2), 0};
    switch (e->kind) {
    case EXPR_CALL: case EXPR_SUBSCRIPT:
        return operands_of(cx, e->as.call.args, e->as.call.arg_count, e->as.call.trailers, e->as.call.trailer_count);
    case EXPR_POUND_EXPR:
        return operands_of(cx, e->as.pound.args, e->as.pound.arg_count, e->as.pound.trailers, e->as.pound.trailer_count);
    case EXPR_PREFIX: case EXPR_POSTFIX: case EXPR_BINARY: case EXPR_ASSIGN:
        add_operand(&two, e->as.op_expr.lhs);
        add_operand(&two, e->as.op_expr.rhs);
        return two;
    default: return two;
    }
}

static TqRef *read_ref(Script *s, TxNode *n) {
    static const char *const bases[] = {[TQ_BASE_EXPR] = "expr", [TQ_BASE_SELF] = "self", [TQ_BASE_TYPE] = "type",
                                        [TQ_BASE_SUPER] = "super", [TQ_BASE_MODULE] = "module"};
    TxReader *r = &s->r;
    TqRef *out = ONE_NEW(s->cx->arena, TqRef);
    for (uint32_t i = TQ_BASE_EXPR; i <= TQ_BASE_MODULE; i++)
        if (tx_take_flag(n, bases[i])) out->base = (TqBase)i;
    out->direct = tx_take_flag(n, "direct");
    out->opens_base = tx_take_flag(n, "opens");
    out->unbound_method = tx_take_flag(n, "unbound");
    out->dynamic = source_expr(s, tx_take_kind(r, n, "dynamic", TX_STRING), s->line);
    out->decl = tx_read_dcl(r, tx_need_positional(r, n, TX_REF, "a declaration"));
    out->base_type = tx_take_ty(r, n, "of");
    out->subs = tx_take_subs(r, n, out->decl);
    out->self = tx_take_dcl(r, n, "self");
    tx_finish(r, n);
    return out;
}

static const AstExpr *operand(Script *s, const TxNode *n, const Operands *o) {
    uint32_t i = tx_number(&s->r, n);
    if (i < o->count) return o->items[i];
    tx_fail(&s->r, n, "there are only %u operands", o->count);
    return NULL;
}

/* `(variadic 0 1)`: the words behind the first one are numbers. */
static TqArg read_opened(Script *s, TxNode *n, const Operands *o) {
    TqArg a = {.kind = TQ_ARG_VALUE, .count = 1, .opened = tx_take_ty(&s->r, n, "as")};
    const AstExpr **one = ONE_NEW(s->cx->arena, const AstExpr *);
    TxNode *at = n->first;
    const bool is_right = at && at->kind == TX_WORD && !at->key.len && ty_is(a.opened, TY_OPENED);
    if (!is_right) tx_fail(&s->r, n, "a box and the type it is opened as are expected");
    if (is_right) {
        at->used = true;
        *one = operand(s, at, o);
    }
    a.exprs = one;
    tx_finish(&s->r, n);
    return a;
}

static TqArg read_arg_list(Script *s, TxNode *n, const Operands *o) {
    if (sv_eq_cstr(n->text, "opened")) return read_opened(s, n, o);
    static const char *const words[] = {
        [TQ_ARG_VALUE] = "forward", [TQ_ARG_VARIADIC] = "variadic", [TQ_ARG_PACK] = "pack", [TQ_ARG_TUPLE_SPLAT] = "splat",
    };
    TqArg a = {.kind = (TqArgKind)tx_find_word(&s->r, n, words, TQ_ARG_TUPLE_SPLAT + 1)};
    const AstExpr **items = ONE_NEW_N(s->cx->arena, const AstExpr *, tx_child_count(n) + 1);
    a.forwards = a.kind == TQ_ARG_VALUE;
    for (TxNode *c = n->first; c; c = c->next) {
        c->used = true;
        items[a.count++] = operand(s, c, o);
    }
    if ((a.forwards || a.kind == TQ_ARG_TUPLE_SPLAT) && a.count != 1) tx_fail(&s->r, n, "one operand is expected");
    a.exprs = items;
    return a;
}

static TqArg read_arg(Script *s, TxNode *n, const Operands *o) {
    TqArg a = {.kind = TQ_ARG_VALUE};
    if (n->kind == TX_LIST) return read_arg_list(s, n, o);
    if (n->kind != TX_WORD) tx_fail(&s->r, n, "an argument is expected");
    if (sv_eq_cstr(n->text, "given")) return a;
    if (sv_eq_cstr(n->text, "default")) {
        a.kind = TQ_ARG_DEFAULT;
        return a;
    }
    const AstExpr **one = ONE_NEW(s->cx->arena, const AstExpr *);
    *one = operand(s, n, o);
    a.exprs = one;
    a.count = 1;
    return a;
}

static TqArg *read_args(Script *s, const TxNode *n, const Operands *o, uint32_t *count) {
    TxNode *group = tx_take_kind(&s->r, n, "args", TX_GROUP);
    uint32_t most = group ? tx_child_count(group) : o->count;
    TqArg *args = ONE_NEW_N(s->cx->arena, TqArg, most + 1);
    *count = most;
    for (uint32_t i = 0; !group && i < most; i++) args[i] = (TqArg){.exprs = &o->items[i], .count = 1};
    uint32_t at = 0;
    for (TxNode *c = group ? group->first : NULL; c; c = c->next) {
        c->used = true;
        args[at++] = read_arg(s, c, o);
    }
    return args;
}

static void read_order(Script *s, const TxNode *n, TqCall *out) {
    TxNode *text = tx_take_kind(&s->r, n, "order", TX_STRING);
    uint32_t *order = ONE_NEW_N(s->cx->arena, uint32_t, out->arg_count + 1);
    for (uint32_t i = 0; !text && i < out->arg_count; i++)
        if (out->args[i].kind != TQ_ARG_DEFAULT) order[out->order_count++] = i;
    if (text && text->text.len) out->order_count = tx_numbers(&s->r, text, ' ', order, out->arg_count);
    for (uint32_t i = 0; i < out->order_count; i++)
        if (order[i] >= out->arg_count) tx_fail(&s->r, text ? text : n, "there is no parameter %u", order[i]);
    out->order = order;
}

/* The arguments whose boxes are opened, from the type arguments of the callee. */
static void note_opened(const TqCall *call, TqArg *args) {
    const Substs *subs = call->callee.subs;
    for (uint32_t i = 0; subs && i < subs->sig->param_count; i++) {
        const Ty *t = subs->types[i];
        if (ty_is(t, TY_METATYPE)) t = t->as.inner;
        const uint32_t number = ty_is(t, TY_OPENED) ? UINT32_MAX - t->as.opened.id : UINT32_MAX;
        if (number < call->arg_count) args[number].opened = t;
    }
}

static TqCall *read_call(Script *s, TxNode *n, const Operands *o) {
    TxReader *r = &s->r;
    TqCall *out = ONE_NEW(s->cx->arena, TqCall);
    TxNode *builtin = tx_take_kind(r, n, "builtin", TX_STRING), *ref = tx_positional(n);
    if (tx_take_flag(n, "value")) out->kind = TQ_CALL_VALUE;
    if (tx_take_flag(n, "cast")) out->kind = TQ_CALL_CAST;
    if (tx_take_flag(n, "macro")) out->kind = TQ_CALL_MACRO;
    if (builtin) {
        out->kind = TQ_CALL_BUILTIN;
        out->builtin = builtin->text;
        out->builtin_subs = tx_take_plain_subs(r, n);
    }
    if (ref) out->callee = *read_ref(s, ref);
    if (!ref != (out->kind != TQ_CALL_FUNC)) tx_fail(r, n, "a call has either a (ref ...) or another kind");
    out->func_type = tx_take_ty(r, n, "func");
    out->can_throw = tx_take_flag(n, "throws");
    TqArg *args = read_args(s, n, o, &out->arg_count);
    note_opened(out, args);
    out->args = args;
    if (ty_is(out->func_type, TY_FUNC) && out->func_type->as.func.param_count != out->arg_count)
        tx_fail(r, n, "%u parameters and %u arguments: write args=", out->func_type->as.func.param_count, out->arg_count);
    if (out->kind != TQ_CALL_BUILTIN) read_order(s, n, out);
    tx_finish(r, n);
    return out;
}

static const Dcl *make_variable(Script *s, TxNode *n, const TxNode *name, DclKind kind, uint32_t sub, const Ty *type) {
    TxReader *r = &s->r;
    if (!name || r->error) return NULL;
    TxNode *ref = tx_take_kind(r, n, "ref", TX_WORD);
    TyRefKind how = ref ? (TyRefKind)tx_find_word(r, ref, tt_ref_words, TY_REF_UNMANAGED + 1) : TY_REF_WEAK;
    Dcl like = tx_read_like(r, n, name, kind);
    like.sub = sub;
    if (kind == DCL_VAR && !(like.flags & DCL_F_LET)) (void)tx_take_flag(n, "var");
    return tx_add_variable(r, name, &like, type, ref ? &how : NULL);
}

static TqClosure *read_closure(Script *s, TxNode *n, const AstExpr *e) {
    TxReader *r = &s->r;
    TqClosure *out = ONE_NEW(s->cx->arena, TqClosure);
    out->type = tx_take_ty(r, n, "ty");
    out->inherits_actor = tx_take_flag(n, "inherits_actor");
    out->keeps_actor = tx_take_flag(n, "keeps_actor");
    out->checks_actor = tx_take_flag(n, "checks_actor");
    out->older = tx_take_flag(n, "older");
    out->drops_value = tx_take_flag(n, "drops_value");
    TxNode *params = tx_take_kind(r, n, "params", TX_GROUP), *captures = tx_take_kind(r, n, "captures", TX_GROUP);
    const Dcl **param = ONE_NEW_N(s->cx->arena, const Dcl *, params ? tx_child_count(params) + 1 : 1);
    for (TxNode *c; params && (c = tx_positional(params)); tx_finish(r, c)) {
        TxNode *name = tx_need_positional(r, c, TX_REF, "the name");
        param[out->param_count] = make_variable(s, c, name, DCL_PARAM, out->param_count, tx_take_ty(r, c, "ty"));
        out->param_count++;
    }
    TqCapture *capture = ONE_NEW_N(s->cx->arena, TqCapture, captures ? tx_child_count(captures) + 1 : 1);
    for (TxNode *c; captures && (c = tx_positional(captures)); tx_finish(r, c)) {
        TxNode *name = tx_need_positional(r, c, TX_REF, "the name");
        TqCapture *to = &capture[out->capture_count++];
        to->type = tx_take_ty(r, c, "ty");
        to->inner = make_variable(s, c, name, DCL_VAR, 0, to->type);
    }
    out->params = param;
    out->captures = capture;
    TxNode *source = tx_take_kind(r, n, "source", TX_STRING);
    if (!source && e->kind != EXPR_CLOSURE) tx_fail(r, n, "this is no closure");
    if (r->error) return NULL;
    out->body = source ? source_stmts(s, source, e->loc.line, &out->body_count) : e->as.closure.body;
    if (!source) out->body_count = e->as.closure.body_count;
    tx_finish(r, n);
    return out;
}

static TqLiteral *read_literal(Script *s, TxNode *n) {
    TqLiteral *out = ONE_NEW(s->cx->arena, TqLiteral);
    out->type = tx_take_ty(&s->r, n, "ty");
    out->conf = tx_take_conf(&s->r, n, "conf");
    out->init = tx_take_dcl(&s->r, n, "init");
    out->raw = tx_take_ty(&s->r, n, "raw");
    tx_finish(&s->r, n);
    return out;
}

/* The arguments of the subscript number `nth` in a key path. */
static Operands path_operands(OneCx *cx, const AstExpr *e, uint32_t nth) {
    Operands none = {NULL, 0};
    for (uint32_t i = 0; i < e->as.keypath.comp_count; i++) {
        const AstKeyPathComp *c = &e->as.keypath.comps[i];
        if (c->kind == KEYPATH_SUBSCRIPT && !nth--) return operands_of(cx, c->args, c->arg_count, NULL, 0);
    }
    return none;
}

static TqKeyPath *read_key_path(Script *s, TxNode *n, const AstExpr *e) {
    static const char *const words[] = {[TQ_KP_MEMBER] = "member", [TQ_KP_SUBSCRIPT] = "subscript", [TQ_KP_CHAIN] = "chain",
                                        [TQ_KP_FORCE] = "force", [TQ_KP_WRAP] = "wrap", [TQ_KP_TUPLE] = "tuple",
                                        [TQ_KP_SELF] = "self"};
    TxReader *r = &s->r;
    TqKeyPath *out = ONE_NEW(s->cx->arena, TqKeyPath);
    if (e->kind != EXPR_KEYPATH) {
        tx_fail(r, n, "this is no key path");
        return NULL;
    }
    out->type = tx_take_ty(r, n, "ty");
    out->root = tx_take_ty(r, n, "root");
    out->value = tx_take_ty(r, n, "value");
    out->as_function = tx_take_flag(n, "function");
    TqKeyPathPart *parts = ONE_NEW_N(s->cx->arena, TqKeyPathPart, tx_child_count(n) + 1);
    uint32_t subscripts = 0;
    for (TxNode *c; (c = tx_positional(n)) && !r->error; tx_finish(r, c)) {
        TqKeyPathPart *p = &parts[out->part_count++];
        uint32_t kind = tx_find_word(r, c, words, TQ_KP_SELF + 1), conf_count = 0;
        p->kind = kind;
        p->type = tx_take_ty(r, c, "ty");
        p->index = tx_take_number(r, c, "index");
        TxNode *ref = kind <= TQ_KP_SUBSCRIPT ? tx_need_positional(r, c, TX_LIST, "(ref ...)") : NULL;
        if (ref) p->ref = *read_ref(s, ref);
        if (kind != TQ_KP_SUBSCRIPT) continue;
        Operands o = path_operands(s->cx, e, subscripts++);
        p->args = read_args(s, c, &o, &p->arg_count);
        p->hashable = tx_take_confs(r, c, "hashable", &conf_count);
        if (conf_count != p->arg_count) tx_fail(r, c, "one conformance to Hashable per argument is expected");
    }
    out->parts = parts;
    tx_finish(r, n);
    return out;
}

static const DclIso no_iso = {.kind = DCL_ISO_NONE};

static TqHop read_hop(Script *s, TxNode *n) {
    TqHop out = {.needed = tx_has_key(n, "to")};
    out.to = tx_take_iso(&s->r, n, "to", no_iso);
    out.suspends = tx_take_flag(n, "suspends");
    out.can_throw = tx_take_flag(n, "throws");
    tx_finish(&s->r, n);
    return out;
}

static TqForIn *read_for_in(Script *s, TxNode *n) {
    TxReader *r = &s->r;
    TqForIn *out = ONE_NEW(s->cx->arena, TqForIn);
    out->sequence = tx_take_conf(r, n, "sequence");
    out->sequence_type = tx_take_ty(r, n, "type");
    out->iterator_type = tx_take_ty(r, n, "iterator");
    out->element_type = tx_take_ty(r, n, "element");
    out->make_iterator = tx_take_dcl(r, n, "make");
    out->next = tx_take_dcl(r, n, "next");
    out->thrown = tx_take_ty(r, n, "thrown");
    out->is_async = tx_take_flag(n, "async");
    out->iso = tx_take_iso(r, n, "iso", no_iso);
    tx_finish(r, n);
    return out;
}

/* ---- Items ---- */

/* `thrown=none` says that nothing is thrown; without the word it is not known. */
static void read_thrown(Script *s, const TxNode *n, const char *key, Answer *a) {
    TxNode *c = tx_take(n, key);
    if (!c) return;
    a->thrown_known = true;
    if (c->kind != TX_WORD || !sv_eq_cstr(c->text, "none")) a->thrown = tx_read_text(&s->r, c, TX_AS_TY, NULL);
}

static void read_expr_parts(Script *s, TxNode *n, const AstExpr *e, Answer *a) {
    TxReader *r = &s->r;
    Operands o = operands(s->cx, e);
    for (TxNode *c; (c = tx_positional(n)) && !r->error;) {
        if (sv_eq_cstr(c->text, "ref")) a->ref = read_ref(s, c);
        else if (sv_eq_cstr(c->text, "call")) a->call = read_call(s, c, &o);
        else if (sv_eq_cstr(c->text, "closure")) a->closure = read_closure(s, c, e);
        else if (sv_eq_cstr(c->text, "literal")) a->literal = read_literal(s, c);
        else if (sv_eq_cstr(c->text, "key_path")) a->key_path = read_key_path(s, c, e);
        else if (sv_eq_cstr(c->text, "hop")) a->hop = read_hop(s, c);
        else tx_fail(r, c, "`%.*s` is no part of an answer", TX_SV(c->text));
    }
}

static void read_expr_item(Script *s, TxNode *n) {
    TxReader *r = &s->r;
    Piece *p = take_piece(s, n, P_EXPR);
    if (!p) return;
    const AstExpr *e = p->node;
    Answer *a = answer_at(s, e);
    s->line = p->line;
    a->type = tx_take_ty(r, n, "type");
    a->want = tx_has_key(n, "want") ? tx_take_ty(r, n, "want") : a->type;
    a->lvalue = tx_take_flag(n, "lvalue");
    a->forces = tx_take_flag(n, "forces");
    a->forces_known = tx_take_flag(n, "keeps") || a->forces;
    a->iso_known = tx_has_key(n, "iso");
    a->iso = tx_take_iso(r, n, "iso", no_iso);
    read_thrown(s, n, "thrown", a);
    a->replaced = source_expr(s, tx_take_kind(r, n, "replaced", TX_STRING), p->line);
    read_expr_parts(s, n, e, a);
}

static const Dcl *pattern_variable(Script *s, TxNode *n, const AstPattern *p, const Ty *type) {
    TxReader *r = &s->r;
    TxNode *name = tx_take_kind(r, n, "var", TX_REF);
    if (!name) return NULL;
    bool is_let = false, is_var = false;
    for (const TxNode *c = n->first; c; c = c->next) {
        is_let |= c->kind == TX_WORD && !c->key.len && sv_eq_cstr(c->text, "let");
        is_var |= c->kind == TX_WORD && !c->key.len && sv_eq_cstr(c->text, "var");
    }
    if (is_let || is_var) return make_variable(s, n, name, DCL_VAR, 0, type);
    const Owner *o = tt_map_get(&s->owners, p);
    if (!o || !s->around.decl || tt_names_get(&r->locals, name->text)) return tx_read_dcl(r, name);
    const Dcl *d = dcl_add_local(s->cx, o->decl, o->index, s->around.decl);
    if (!d) tx_fail(r, name, "the declaration cannot be entered");
    tx_enter_local(r, name, name->text, d);
    return d;
}

static void read_pattern_item(Script *s, TxNode *n) {
    Piece *p = take_piece(s, n, P_PATTERN);
    if (!p) return;
    const AstPattern *pattern = p->node;
    Answer *a = answer_at(s, pattern);
    a->type = tx_take_ty(&s->r, n, "type");
    a->case_ = tx_take_dcl(&s->r, n, "case");
    a->var = pattern_variable(s, n, pattern, a->type);
    TxNode *call = tx_positional(n);
    if (!call) return;
    const AstExpr *one[1] = {pattern->kind == PAT_EXPR ? pattern->as.expr_pat.expr : NULL};
    Operands o = {one, one[0] ? 1 : 0};
    const AstExpr **kept = ONE_NEW(s->cx->arena, const AstExpr *);
    *kept = one[0];
    o.items = kept;
    a->call = read_call(s, call, &o);
}

static void read_let_item(Script *s, TxNode *n) {
    Piece *p = take_piece(s, n, P_BINDING);
    if (!p) return;
    Answer *a = answer_at(s, p->node);
    a->type = tx_take_ty(&s->r, n, "type");
    read_thrown(s, n, "async_thrown", a);
}

static void read_func_item(Script *s, TxNode *n) {
    TxReader *r = &s->r;
    TxNode *name = tx_need_positional(r, n, TX_REF, "the name");
    const Dcl *of = tx_has_key(n, "of") ? tx_take_dcl(r, n, "of") : s->around.decl;
    Piece *p = take_piece(s, n, P_FUNC);
    if (!p) return;
    const Dcl *d = of ? dcl_add_local(s->cx, p->node, 0, of) : NULL;
    if (!d) tx_fail(r, n, "it stands in no function, or cannot be entered");
    else tx_enter_local(r, name, name->text, d);
}

static void read_in_item(Script *s, TxNode *n) {
    TxReader *r = &s->r;
    TxNode *name = tx_positional(n);
    TtBodyFacts facts;
    tx_start_item(r);
    s->around = (TtBody){0};
    if (name) s->around.decl = tx_read_dcl(r, name);
    r->body = &s->around;
    if (r->error || !s->around.decl) return;
    (void)tt_body_facts(s->cx, s->around.decl, NULL, &facts);
    r->sig = s->around.sig = facts.sig;
    tx_name_params(r, n, facts.params, facts.param_count);
}

static void written_body(const Dcl *d, TqBody *out) {
    if (d->kind == DCL_ACCESSOR) {
        out->stmts = d->acc_ast ? d->acc_ast->body : NULL;
        out->count = d->acc_ast ? d->acc_ast->body_count : 0;
    } else if (d->ast && (d->kind == DCL_FUNC || d->kind == DCL_INIT || d->kind == DCL_DEINIT)) {
        out->stmts = d->ast->as.func_decl.body;
        out->count = d->ast->as.func_decl.body_count;
    }
}

static void read_body_item(Script *s, TxNode *n) {
    TxReader *r = &s->r;
    const Dcl *d = tx_read_dcl(r, tx_need_positional(r, n, TX_REF, "a function"));
    if (!d) return;
    TqBody *b = ONE_NEW(s->cx->arena, TqBody);
    TxNode *source = tx_take_kind(r, n, "source", TX_STRING);
    written_body(d, b);
    if (source) b->stmts = source_stmts(s, source, d->loc.line, &b->count);
    b->drops_value = tx_take_flag(n, "drops_value");
    b->implicit_return = tx_take_flag(n, "implicit_return");
    answer_at(s, d)->body = b;
}

static void read_gap_item(Script *s, TxNode *n) {
    const Dcl *owner = tx_read_dcl(&s->r, tx_need_positional(&s->r, n, TX_REF, "a declaration"));
    if (!owner) return;
    void **slot = tt_map_at(&s->gaps, owner);
    if (!*slot) *slot = ONE_NEW(s->cx->arena, Gaps);
    Gaps *of = *slot;
    Gap *g = ONE_NEW(s->cx->arena, Gap);
    g->sub = tx_take_number(&s->r, n, "param");
    g->loc = tx_take_loc(&s->r, n, "at");
    if (of->last) of->last->next = g;
    else of->first = g;
    of->last = g;
}

static void read_stmt_item(Script *s, TxNode *n, PieceKind kind) {
    Piece *p = take_piece(s, n, kind);
    if (!p) return;
    Answer *a = answer_at(s, p->node);
    if (kind == P_FOR) {
        TxNode *c = tx_need_positional(&s->r, n, TX_LIST, "(for_in ...)");
        if (c) a->for_in = read_for_in(s, c);
    } else {
        read_thrown(s, n, "thrown", a);
    }
}

static void read_type_item(Script *s, TxNode *n) {
    Piece *p = take_piece(s, n, P_TYPE);
    if (p) answer_at(s, p->node)->written = tx_take_ty(&s->r, n, "is");
}

static void read_item(Script *s) {
    static const char *const words[] = {"in", "expr", "type", "pattern", "let", "func", "for", "do", "throw", "body", "gap"};
    TxReader *r = &s->r;
    uint32_t line = r->line, col = tx_column(r), which = 0;
    StrView word = tx_read_word(r);
    while (which < 11 && !sv_eq_cstr(word, words[which])) which++;
    if (which == 11 || col != 1) tx_fail_at(r, line, col, "an item has to begin here, at the start of the line");
    TxNode *n = r->error ? NULL : tx_read_item(r, word, line, col, false);
    if (!n) return;
    switch (which) {
    case 0: read_in_item(s, n); break;
    case 1: read_expr_item(s, n); break;
    case 2: read_type_item(s, n); break;
    case 3: read_pattern_item(s, n); break;
    case 4: read_let_item(s, n); break;
    case 5: read_func_item(s, n); break;
    case 6: read_stmt_item(s, n, P_FOR); break;
    case 7: read_stmt_item(s, n, P_DO); break;
    case 8: read_stmt_item(s, n, P_THROW); break;
    case 9: read_body_item(s, n); break;
    default: read_gap_item(s, n); break;
    }
    tx_finish(r, n);
}

/* ---- The questions ---- */

static const Answer *find(void *ctx, const void *node, const char *question, uint32_t line) {
    Script *s = ctx;
    const Answer *a = node ? tt_map_get(&s->answers, node) : NULL;
    if (!a) s->why = one_printf(s->cx->arena, "the script says nothing about %s in line %u", question, line);
    return a;
}

#define ASK_EXPR(e, question) find(ctx, (e), question, (e) ? (e)->loc.line : 0)

/* The item is there and leaves this part out. */
static void left_out(void *ctx, const Answer *a, const void *part, const char *question, uint32_t line) {
    Script *s = ctx;
    if (a && !part) s->why = one_printf(s->cx->arena, "the script leaves out %s in line %u", question, line);
}

/* A part of the answer about a node; NULL with a reason if the script does not tell it. */
#define PART(e, part, question) do { \
        const Answer *a = ASK_EXPR(e, question); \
        left_out(ctx, a, a ? a->part : NULL, question, (e) ? (e)->loc.line : 0); \
        return a ? a->part : NULL; \
    } while (0)
#define PART_TYPE(e, part, question) do { \
        const Answer *a = ASK_EXPR(e, question); \
        left_out(ctx, a, a ? a->part : NULL, question, (e) ? (e)->loc.line : 0); \
        return known_or_unknown(ctx, a ? a->part : NULL); \
    } while (0)

static const Ty *known_or_unknown(void *ctx, const Ty *t) { return t ? t : ty_unknown(((Script *)ctx)->cx); }

static const Ty *ask_type(void *ctx, const AstExpr *e) { PART_TYPE(e, type, "the type of an expression"); }
static const Ty *ask_want(void *ctx, const AstExpr *e) { PART_TYPE(e, want, "the type a place wants"); }
static bool ask_forces(void *ctx, const AstExpr *e, bool *known) {
    static const char question[] = "whether a T! is forced";
    const Answer *a = ASK_EXPR(e, question);
    *known = a && a->forces_known;
    left_out(ctx, a, *known ? a : NULL, question, e ? e->loc.line : 0);
    return a && a->forces;
}
static bool ask_lvalue(void *ctx, const AstExpr *e, bool *out) {
    const Answer *a = ASK_EXPR(e, "whether an expression is a place");
    *out = a && a->lvalue;
    return a != NULL;
}
static const TqRef *ask_ref(void *ctx, const AstExpr *e) { PART(e, ref, "what a name means"); }
static const TqCall *ask_call(void *ctx, const AstExpr *e) { PART(e, call, "a call"); }
static const TqClosure *ask_closure(void *ctx, const AstExpr *e) { PART(e, closure, "a closure"); }
static const TqLiteral *ask_literal(void *ctx, const AstExpr *e) { PART(e, literal, "a literal"); }
static const TqKeyPath *ask_key_path(void *ctx, const AstExpr *e) { PART(e, key_path, "a key path"); }
static const AstExpr *ask_replaced(void *ctx, const AstExpr *e) {
    const Answer *a = tt_map_get(&((Script *)ctx)->answers, e);
    return a ? a->replaced : NULL;
}

/* A body of one expression returns or drops its value, which the text has to say. All others are as written. */
static const TqBody *ask_body(void *ctx, const Dcl *func) {
    Script *s = ctx;
    const Answer *a = tt_map_get(&s->answers, func);
    if (a && a->body) return a->body;
    TqBody *b = ONE_NEW(s->cx->arena, TqBody);
    written_body(func, b);
    bool one = b->count == 1 && b->stmts[0]
               && (b->stmts[0]->kind == STMT_EXPR || b->stmts[0]->kind == STMT_IF || b->stmts[0]->kind == STMT_SWITCH);
    if (!one) return b;
    s->why = one_printf(s->cx->arena, "the script does not say what the one expression of the body in line %u is for",
                        func->loc.line);
    return NULL;
}

static const Ty *ask_written(void *ctx, const AstType *t) { PART_TYPE(t, written, "a written type"); }
static const Ty *ask_pattern_type(void *ctx, const AstPattern *p) { PART_TYPE(p, type, "the type of a pattern"); }
static const Dcl *ask_pattern_case(void *ctx, const AstPattern *p) { PART(p, case_, "the case of a pattern"); }
static const TqCall *ask_pattern_match(void *ctx, const AstPattern *p) { PART(p, call, "the comparison of a pattern"); }
static const Dcl *ask_pattern_var(void *ctx, const AstPattern *p) { PART(p, var, "the variable of a pattern"); }
static const TqForIn *ask_for_in(void *ctx, const AstStmt *st) { PART(st, for_in, "a loop"); }

static const Answer *binding(void *ctx, const AstDecl *var, uint32_t index, const char *question) {
    bool there = var && (var->kind == DECL_VAR || var->kind == DECL_LET) && index < var->as.var_decl.binding_count;
    return find(ctx, there ? &var->as.var_decl.bindings[index] : NULL, question, var ? var->loc.line : 0);
}
static const Ty *ask_binding_type(void *ctx, const AstDecl *var, uint32_t index) {
    static const char question[] = "the type of a binding";
    const Answer *a = binding(ctx, var, index, question);
    left_out(ctx, a, a ? a->type : NULL, question, var ? var->loc.line : 0);
    return known_or_unknown(ctx, a ? a->type : NULL);
}

static const Ty *thrown_of(void *ctx, const Answer *a, const char *question, uint32_t line, bool *known) {
    *known = a && a->thrown_known;
    left_out(ctx, a, *known ? a : NULL, question, line);
    return a ? a->thrown : NULL;
}
static const Ty *ask_thrown(void *ctx, const AstStmt *st, bool *known) {
    static const char question[] = "what is thrown";
    return thrown_of(ctx, ASK_EXPR(st, question), question, st ? st->loc.line : 0, known);
}
static const Ty *ask_closure_thrown(void *ctx, const AstExpr *e, bool *known) {
    static const char question[] = "what a closure throws";
    return thrown_of(ctx, ASK_EXPR(e, question), question, e ? e->loc.line : 0, known);
}
static const Ty *ask_async_let_thrown(void *ctx, const AstDecl *var, uint32_t index, bool *known) {
    static const char question[] = "what an `async let` throws";
    return thrown_of(ctx, binding(ctx, var, index, question), question, var ? var->loc.line : 0, known);
}

static bool ask_hop(void *ctx, const AstExpr *use, TqHop *out) {
    const Answer *a = ASK_EXPR(use, "a hop");
    if (a) *out = a->hop;
    return a != NULL;
}
static DclIso ask_isolation(void *ctx, const AstExpr *closure) {
    static const char question[] = "the isolation of a closure";
    const Answer *a = ASK_EXPR(closure, question);
    DclIso unknown = {.kind = DCL_ISO_UNKNOWN};
    left_out(ctx, a, a && a->iso_known ? a : NULL, question, closure ? closure->loc.line : 0);
    return a && a->iso_known ? a->iso : unknown;
}

static uint32_t ask_gaps(void *ctx, const Dcl *owner, uint32_t sub, SrcLoc *first) {
    const Gaps *of = tt_map_get(&((const Script *)ctx)->gaps, owner);
    uint32_t count = 0;
    for (const Gap *g = of ? of->first : NULL; g; g = g->next) {
        if (g->sub != sub) continue;
        if (!count++ && first) *first = g->loc;
    }
    return count;
}

static const char *ask_why(void *ctx) { return ((const Script *)ctx)->why; }

/* ---- The whole text ---- */

static const TqApi script_api = {
    .type = ask_type, .want = ask_want, .forces = ask_forces, .is_lvalue = ask_lvalue, .ref = ask_ref, .call = ask_call,
    .closure = ask_closure, .body_of = ask_body, .literal = ask_literal, .key_path = ask_key_path,
    .replaced = ask_replaced, .written = ask_written, .pattern_type = ask_pattern_type, .pattern_case = ask_pattern_case,
    .pattern_match = ask_pattern_match, .pattern_var = ask_pattern_var, .for_in = ask_for_in,
    .binding_type = ask_binding_type, .thrown = ask_thrown, .closure_thrown = ask_closure_thrown,
    .async_let_thrown = ask_async_let_thrown, .hop = ask_hop, .isolation = ask_isolation, .gaps = ask_gaps, .why = ask_why,
};

const TqApi *tq_from_script(OneCx *cx, const char *text, const char **why) {
    Script *s = ONE_NEW(cx->arena, Script);
    TtNames names = {cx->arena, NULL, 0, 0};
    TtMap map = {cx->arena, NULL, 0, 0};
    s->cx = cx;
    s->r = (TxReader){.cx = cx, .p = text, .line_start = text, .line = 1, .plain_escapes = true, .outside = names};
    s->lines = s->answers = s->owners = s->gaps = map;
    s->api = script_api;
    s->api.ctx = s;
    tx_start_item(&s->r);
    s->r.body = &s->around;
    if (cx->source) {
        DsVisitor index = index_visitor(s);
        ds_walk_file(&index, cx->source);
    }
    for (tx_skip_space(&s->r); *s->r.p && !s->r.error; tx_skip_space(&s->r)) read_item(s);
    if (why) *why = s->r.error;
    return s->r.error ? NULL : &s->api;
}
