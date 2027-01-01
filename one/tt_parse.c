/*
 * tt_parse.c: reads the text form that tt_print.c writes. The grammar is at the end of tt.h.
 *
 * Two steps. The text becomes a tree of plain nodes first; then each top-level item is built from its nodes. In
 * between, the local functions of the item are declared, because functions may call each other before they are written.
 * The first mistake is kept in *why; building goes on with NULL in that place and the result is thrown away.
 */
#include "tt_text.h"

#include <stdio.h>

#include "parser.h"


/* ---- Expressions ---- */

static TtExpr *read_expr(TxReader *r, TxNode *n);
static TtStmt *read_stmt(TxReader *r, TxNode *n);
static TtPat *read_pat(TxReader *r, TxNode *n);
static TtBody *read_body(TxReader *r, TxNode *n, const Dcl *decl, const Ty *usual_type, const char *loc_key);

static bool is_none(const TxNode *n) { return n->kind == TX_LIST && sv_eq_cstr(n->text, "none"); }

static TtExpr *take_expr(TxReader *r, const TxNode *n, const char *key) {
    TxNode *c = tx_take(n, key);
    return c ? read_expr(r, c) : NULL;
}

static TtExpr *need_expr(TxReader *r, TxNode *n) {
    TxNode *c = tx_need_positional(r, n, TX_LIST, "an expression");
    return c ? read_expr(r, c) : NULL;
}

static TtExpr **read_exprs(TxReader *r, TxNode *group, uint32_t *count) {
    if (group->kind != TX_GROUP) tx_fail(r, group, "{ ... } is expected");
    TtExpr **items = ONE_NEW_N(r->cx->arena, TtExpr *, tx_child_count(group) + 1);
    *count = 0;
    for (TxNode *c; (c = tx_positional(group));) items[(*count)++] = read_expr(r, c);
    tx_finish(r, group);
    return items;
}

/* All expressions among the children that have no key yet read. */
static TtExpr **rest_exprs(TxReader *r, TxNode *n, uint32_t *count) {
    TtExpr **items = ONE_NEW_N(r->cx->arena, TtExpr *, tx_child_count(n) + 1);
    *count = 0;
    for (TxNode *c; (c = tx_positional(n));) items[(*count)++] = read_expr(r, c);
    return items;
}

static uint32_t take_hole(TxReader *r, const TxNode *n, const char *key) {
    uint32_t written = tx_take_number(r, n, key);
    if (!written) return 0;
    void **slot = tt_map_at(&r->holes, (const void *)((uintptr_t)written << 3));
    if (!*slot) *slot = (void *)(uintptr_t)tt_new_hole(r->cx);
    return (uint32_t)(uintptr_t)*slot;
}

static void take_dispatch(TxReader *r, const TxNode *n, TtRef *out) {
    TxNode *c = tx_take_kind(r, n, "dispatch", TX_WORD);
    if (c) out->dispatch = (TtDispatch)tx_find_word(r, c, tt_dispatch_words, TT_VALUE + 1);
}

static void read_ref(TxReader *r, const TxNode *n, TtRef *out) {
    out->decl = tx_take_dcl(r, n, "ref");
    out->subs = tx_take_subs(r, n, out->decl);
    take_dispatch(r, n, out);
    out->conf = tx_take_conf(r, n, "conf");
    out->allocating = tx_take_flag(n, "allocating");
    out->direct_storage = tx_take_flag(n, "direct");
    out->base = take_expr(r, n, "base");
}

/* The init of a literal: the conformance through which it is found is that of the literal. */
static void take_init(TxReader *r, const TxNode *n, const Conf *conf, TtRef *out) {
    out->decl = tx_take_dcl(r, n, "init");
    out->subs = tx_take_subs(r, n, out->decl);
    take_dispatch(r, n, out);
    if (out->dispatch == TT_WITNESS) out->conf = conf;
    out->allocating = tx_take_flag(n, "allocating");
}

static void take_hop(TxReader *r, const TxNode *n, TtHop *out) {
    const TxNode *c = tx_take(n, "hop");
    if (!c) return;
    out->needed = true;
    out->to = tx_read_iso(r, c);
    out->actor = take_expr(r, n, "actor");
}

static TtArg *read_args(TxReader *r, TxNode *n, uint32_t *count) {
    TtArg *args = ONE_NEW_N(r->cx->arena, TtArg, tx_child_count(n) + 1);
    *count = 0;
    for (TxNode *c = n->first; c; c = c->next) {
        if (c->used || c->kind == TX_WORD) continue;
        TtArg a = {.kind = TT_ARG_VALUE};
        if (sv_eq_cstr(c->key, "pack")) {
            a.kind = TT_ARG_PACK;
            a.items = read_exprs(r, c, &a.item_count);
        } else if (sv_eq_cstr(c->key, "variadic")) {
            a.kind = TT_ARG_VARIADIC;
            a.expr = read_expr(r, c);
        } else if (sv_eq_cstr(c->key, "local_default")) {
            a.local_default = true;
            a.expr = read_expr(r, c);
        } else if (!c->key.len && c->kind == TX_LIST) {
            a.expr = read_expr(r, c);
        } else {
            continue;
        }
        c->used = true;
        args[(*count)++] = a;
    }
    return args;
}

/* `order=""` is a list that is missing, which only the verifier's tests need. */
static const uint32_t *read_order(TxReader *r, const TxNode *text, uint32_t count) {
    if (text && !text->text.len) return NULL;
    uint32_t *order = ONE_NEW_N(r->cx->arena, uint32_t, count + 1);
    for (uint32_t i = 0; i < count; i++) order[i] = i;
    if (text && tx_numbers(r, text, ' ', order, count) != count) tx_fail(r, text, "order= wants one number per argument");
    return order;
}

static void read_call(TxReader *r, TxNode *n, TtCall *out) {
    out->value = take_expr(r, n, "value");
    read_ref(r, n, &out->callee);
    if (out->value && !out->callee.decl) out->callee.dispatch = TT_VALUE;
    out->func_type = tx_take_ty(r, n, "func");
    TxNode *order = tx_take_kind(r, n, "order", TX_STRING);
    out->can_throw = tx_take_flag(n, "throws");
    out->is_async = tx_take_flag(n, "async");
    take_hop(r, n, &out->hop);
    out->args = read_args(r, n, &out->arg_count);
    out->order = read_order(r, order, out->arg_count);
}

static void read_kp_part(TxReader *r, TxNode *n, TtKeyPathPart *out) {
    uint32_t equatable = 0, hashable = 0;
    if (n->kind != TX_LIST) tx_fail(r, n, "a part of the key path is expected");
    uint32_t kind = tx_find_word(r, n, tt_kp_words, TT_KP_TUPLE + 1);
    out->kind = kind;
    out->type = tx_take_ty(r, n, "ty");
    out->index = tx_take_number(r, n, "index");
    if (kind == TT_KP_STORED || kind == TT_KP_COMPUTED) read_ref(r, n, &out->ref);
    TxNode *args = tx_take_kind(r, n, "args", TX_GROUP);
    if (args) {
        out->args = read_args(r, args, &out->arg_count);
        tx_finish(r, args);
    }
    out->equatable = tx_take_confs(r, n, "equatable", &equatable);
    out->hashable = tx_take_confs(r, n, "hashable", &hashable);
    if ((out->equatable && equatable != out->arg_count) || (out->hashable && hashable != out->arg_count))
        tx_fail(r, n, "one conformance per argument is expected");
    tx_finish(r, n);
}

static const TtKeyPath *read_keypath(TxReader *r, TxNode *n) {
    TtKeyPath *k = ONE_NEW(r->cx->arena, TtKeyPath);
    k->root = tx_take_ty(r, n, "root");
    k->value = tx_take_ty(r, n, "value");
    TtKeyPathPart *parts = ONE_NEW_N(r->cx->arena, TtKeyPathPart, tx_child_count(n) + 1);
    for (TxNode *c; (c = tx_positional(n));) read_kp_part(r, c, &parts[k->part_count++]);
    k->parts = parts;
    return k;
}

static uint32_t kind_of(TxReader *r, const TtNames *kinds, const TxNode *n, const char *what) {
    uint32_t k = n->kind == TX_LIST ? (uint32_t)(uintptr_t)tt_names_get(kinds, n->text) : 0;
    if (!k) tx_fail(r, n, "%s is expected instead of `%.*s`", what, TX_SV(n->text));
    return k;
}

static void read_convert(TxReader *r, TxNode *n, TtExpr *e) {
    TxNode *how = tx_take_kind(r, n, "how", TX_WORD);
    if (!how) {
        tx_fail(r, n, "how= is missing");
        return;
    }
    e->as.convert.how = (TtConvKind)(uintptr_t)tt_names_get(&r->conv_kinds, how->text);
    if (!e->as.convert.how) tx_fail(r, how, "no conversion is called %.*s", TX_SV(how->text));
    e->as.convert.is_explicit = tx_take_flag(n, "explicit");
    e->as.convert.confs = tx_take_confs(r, n, "confs", &e->as.convert.conf_count);
    e->as.convert.hole = take_hole(r, n, "hole");
    e->as.convert.inner = take_expr(r, n, "inner");
    e->as.convert.hole2 = take_hole(r, n, "hole2");
    e->as.convert.inner2 = take_expr(r, n, "inner2");
    TxNode *elems = tx_take(n, "elems");
    if (elems) e->as.convert.elems = read_exprs(r, elems, &e->as.convert.elem_count);
    e->as.convert.expr = need_expr(r, n);
}

static void read_builtin(TxReader *r, TxNode *n, TtExpr *e) {
    TxNode *name = tx_take_kind(r, n, "name", TX_STRING);
    if (name) e->as.builtin.name = name->text;
    e->as.builtin.subs = tx_take_plain_subs(r, n);
    e->as.builtin.args = rest_exprs(r, n, &e->as.builtin.arg_count);
}

static uint32_t take_version(TxReader *r, const TxNode *n) {
    TxNode *c = tx_take_kind(r, n, "version", TX_STRING);
    uint32_t v[3] = {0, 0, 0};
    if (c && (tx_numbers(r, c, '.', v, 3) != 3 || v[0] > 0xffff || v[1] > 255 || v[2] > 255))
        tx_fail(r, c, "major.minor.patch is expected");
    return v[0] << 16 | v[1] << 8 | v[2];
}

static void read_literal(TxReader *r, const TxNode *n, TtExpr *e) {
    TxNode *text = tx_take_kind(r, n, "text", TX_STRING);
    if (text) e->as.lit.text = text->text;
    e->as.lit.negative = tx_take_flag(n, "negative");
    e->as.lit.conf = tx_take_conf(r, n, "conf");
    take_init(r, n, e->as.lit.conf, &e->as.lit.init);
    e->as.lit.raw = tx_take_ty(r, n, "raw");
}

static void read_expr_fields(TxReader *r, TxNode *n, TtExpr *e) {
    switch (tt_expr_shape(e->kind)) {
    case TT_SH_LIT: read_literal(r, n, e); break;
    case TT_SH_LIST:
        e->as.list.conf = tx_take_conf(r, n, "conf");
        take_init(r, n, e->as.list.conf, &e->as.list.init);
        e->as.list.items = rest_exprs(r, n, &e->as.list.count);
        break;
    case TT_SH_REF: read_ref(r, n, &e->as.ref); break;
    case TT_SH_CALL: read_call(r, n, &e->as.call); break;
    case TT_SH_ELEM:
        e->as.elem.index = tx_take_number(r, n, "index");
        e->as.elem.base = need_expr(r, n);
        break;
    case TT_SH_LOAD:
        e->as.load.can_throw = tx_take_flag(n, "throws");
        e->as.load.is_async = tx_take_flag(n, "async");
        take_hop(r, n, &e->as.load.hop);
        e->as.load.place = need_expr(r, n);
        break;
    case TT_SH_UNARY: e->as.unary = need_expr(r, n); break;
    case TT_SH_BINARY:
        e->as.binary.lhs = need_expr(r, n);
        e->as.binary.rhs = need_expr(r, n);
        break;
    case TT_SH_TERNARY:
        e->as.ternary.cond = need_expr(r, n);
        e->as.ternary.yes = need_expr(r, n);
        e->as.ternary.no = need_expr(r, n);
        break;
    case TT_SH_STMT: {
        TxNode *s = tx_need_positional(r, n, TX_LIST, "a statement");
        if (s) e->as.stmt = read_stmt(r, s);
        break;
    }
    case TT_SH_CLOSURE: e->as.closure = read_body(r, n, NULL, e->ty, "from"); break;
    case TT_SH_KEYPATH: e->as.keypath = read_keypath(r, n); break;
    case TT_SH_CAST:
        e->as.cast.to = tx_take_ty(r, n, "to");
        e->as.cast.bridges = tx_take_flag(n, "bridges");
        e->as.cast.expr = need_expr(r, n);
        break;
    case TT_SH_CONVERT: read_convert(r, n, e); break;
    case TT_SH_OPEN:
        e->as.open.hole = take_hole(r, n, "hole");
        e->as.open.opened_id = tx_take_number(r, n, "opened");
        e->as.open.value = take_expr(r, n, "value");
        e->as.open.body = take_expr(r, n, "body");
        break;
    case TT_SH_BUILTIN: read_builtin(r, n, e); break;
    case TT_SH_HOLE: e->as.hole = take_hole(r, n, "hole"); break;
    case TT_SH_AVAILABLE:
        e->as.available.version = take_version(r, n);
        e->as.available.negated = tx_take_flag(n, "negated");
        break;
    case TT_SH_DEFAULT_ARG:
        e->as.default_arg.func = tx_take_dcl(r, n, "func");
        e->as.default_arg.subs = tx_take_subs(r, n, e->as.default_arg.func);
        e->as.default_arg.param = tx_take_number(r, n, "param");
        break;
    default: break;
    }
}

static TtExpr *read_expr(TxReader *r, TxNode *n) {
    if (r->error || is_none(n) || !tx_has_room(r, n)) return NULL;
    TtExprKind kind = (TtExprKind)kind_of(r, &r->expr_kinds, n, "an expression");
    TtExpr *e = tt_expr(r->cx, kind, tx_take_ty(r, n, "ty"), tx_take_loc(r, n, "loc"));
    e->lvalue = tx_take_flag(n, "lvalue");
    if (r->error) return NULL;
    read_expr_fields(r, n, e);
    tx_finish(r, n);
    return e;
}

/* ---- Patterns ---- */

/* `let|var @"x" ref=weak`. The patterns of one clause bind the same variables: the first one that names it makes it. */
static const Dcl *read_var_pat(TxReader *r, TxNode *n, const Ty *type) {
    TxNode *name = tx_positional(n);
    if (!name || name->kind != TX_REF) {
        tx_fail(r, name ? name : n, "a variable @\"x\" is expected");
        return NULL;
    }
    bool is_let = tx_take_flag(n, "let");
    if (tx_take_flag(n, "var") == is_let) tx_fail(r, n, "either `let` or `var` is expected");
    TxNode *ref = tx_take_kind(r, n, "ref", TX_WORD);
    TyRefKind kind = ref ? (TyRefKind)tx_find_word(r, ref, tt_ref_words, TY_REF_UNMANAGED + 1) : TY_REF_WEAK;
    if (!tx_is_local_name(name->text)) return tx_read_dcl(r, name);
    if (r->clause && tt_names_get(r->clause, name->text)) return tx_read_dcl(r, name);
    Dcl like = tx_read_like(r, n, name, DCL_VAR);
    if (is_let) like.flags |= DCL_F_LET;
    const Dcl *d = tx_add_variable(r, name, &like, type, ref ? &kind : NULL);
    if (r->clause) *tt_names_at(r->clause, name->text) = (void *)(uintptr_t)d;
    return d;
}

static TtPat *read_pat(TxReader *r, TxNode *n) {
    if (r->error || is_none(n) || !tx_has_room(r, n)) return NULL;
    TtPat *p = ONE_NEW(r->cx->arena, TtPat);
    uint32_t kind = kind_of(r, &r->pat_kinds, n, "a pattern");
    if (!kind) return NULL;
    p->kind = (TtPatKind)(kind - 1);    /* entered plus one, since ANY is 0 */
    p->ty = tx_take_ty(r, n, "ty");
    p->loc = tx_take_loc(r, n, "loc");
    p->decl = p->kind == TT_P_VAR ? read_var_pat(r, n, p->ty) : tx_take_dcl(r, n, "ref");
    p->cast = tx_take_ty(r, n, "to");
    if (p->kind == TT_P_BOOL) {
        p->value = tx_take_flag(n, "true");
        if (tx_take_flag(n, "false") == p->value) tx_fail(r, n, "either `true` or `false` is expected");
    }
    p->hole = take_hole(r, n, "hole");
    if (p->kind == TT_P_EXPR) p->match = need_expr(r, n);
    TtPat **subs = ONE_NEW_N(r->cx->arena, TtPat *, tx_child_count(n) + 1);
    for (TxNode *c; (c = tx_positional(n));) subs[p->sub_count++] = read_pat(r, c);
    p->subs = subs;
    tx_finish(r, n);
    return p;
}

static TtPat *take_pat(TxReader *r, const TxNode *n) {
    TxNode *c = tx_take(n, "pat");
    return c ? read_pat(r, c) : NULL;
}

/* ---- Statements ---- */

static TtStmt **read_stmts(TxReader *r, TxNode *group, uint32_t *count) {
    *count = 0;
    if (!group) return NULL;
    TtStmt **items = ONE_NEW_N(r->cx->arena, TtStmt *, tx_child_count(group) + 1);
    for (TxNode *c; (c = tx_positional(group));) items[(*count)++] = read_stmt(r, c);
    tx_finish(r, group);
    return items;
}

static TtStmt **need_stmts(TxReader *r, TxNode *n, uint32_t *count) {
    return read_stmts(r, tx_need_positional(r, n, TX_GROUP, "{ statements }"), count);
}

static TtStmt **take_stmts(TxReader *r, const TxNode *n, const char *key, uint32_t *count) {
    return read_stmts(r, tx_take_kind(r, n, key, TX_GROUP), count);
}

static TtCond *read_conds(TxReader *r, const TxNode *n, uint32_t *count) {
    TtCond *conds = ONE_NEW_N(r->cx->arena, TtCond, tx_child_count(n) + 1);
    *count = 0;
    for (TxNode *c = n->first; c; c = c->next) {
        if (c->used || !sv_eq_cstr(c->key, "cond")) continue;
        TtCond *cond = &conds[(*count)++];
        c->used = true;
        if (c->kind != TX_LIST || !sv_eq_cstr(c->text, "match")) {
            cond->expr = read_expr(r, c);
            continue;
        }
        cond->kind = TT_COND_PATTERN;
        cond->pat = take_pat(r, c);
        cond->expr = need_expr(r, c);
        tx_finish(r, c);
    }
    return conds;
}

static void read_clause(TxReader *r, TxNode *n, TtClause *out) {
    uint32_t most = tx_child_count(n) + 1;
    TtPat **pats = ONE_NEW_N(r->cx->arena, TtPat *, most);
    TtExpr **wheres = ONE_NEW_N(r->cx->arena, TtExpr *, most);
    TtNames vars = {r->cx->arena, NULL, 0, 0};
    r->clause = &vars;
    out->loc = tx_take_loc(r, n, "loc");
    out->is_default = tx_take_flag(n, "default");
    out->is_unknown = tx_take_flag(n, "unknown");
    for (TxNode *c = n->first; c; c = c->next) {
        if (sv_eq_cstr(c->key, "pat")) pats[out->pat_count++] = read_pat(r, c);
        else if (sv_eq_cstr(c->key, "where") && out->pat_count && !wheres[out->pat_count - 1])
            wheres[out->pat_count - 1] = read_expr(r, c);
        else continue;
        c->used = true;
    }
    r->clause = NULL;
    out->pats = pats;
    out->wheres = wheres;
    out->body = take_stmts(r, n, "do", &out->body_count);
    tx_finish(r, n);
}

static TtClause *read_clauses(TxReader *r, TxNode *n, uint32_t *count) {
    TtClause *clauses = ONE_NEW_N(r->cx->arena, TtClause, tx_child_count(n) + 1);
    *count = 0;
    for (TxNode *c; (c = tx_positional(n));) {
        if (c->kind != TX_LIST || !sv_eq_cstr(c->text, "clause")) tx_fail(r, c, "(clause ...) is expected");
        else read_clause(r, c, &clauses[(*count)++]);
    }
    return clauses;
}

static void read_target(TxReader *r, const TxNode *n, TtStmt *s) {
    TxNode *to = tx_take_kind(r, n, "to", TX_WORD);
    if (!to || sv_eq_cstr(to->text, "none")) return;
    s->as.target = tt_map_get(&r->labels, (const void *)((uintptr_t)tx_number(r, to) << 3));
    if (!s->as.target) tx_fail(r, to, "no statement around this one has id=%.*s", TX_SV(to->text));
}

static void enter_label(TxReader *r, const TxNode *n, TtStmt *s) {
    TxNode *label = tx_take_kind(r, n, "id", TX_WORD);
    uint32_t written = label ? tx_number(r, label) : 0;
    if (!label || r->error) return;
    if (!written) {
        tx_fail(r, label, "id= begins at 1");
        return;
    }
    void **slot = tt_map_at(&r->labels, (const void *)((uintptr_t)written << 3));
    if (*slot) tx_fail(r, label, "id=%u is used twice", (unsigned)written);
    *slot = s;
}

static TtBody *read_func_stmt(TxReader *r, TxNode *n) {
    if (!n->func) {
        tx_fail(r, n, "a local function needs a name");
        return NULL;
    }
    (void)tx_positional(n);
    const Dcl *d = n->func->decl;
    const Ty *type = tx_take_ty(r, n, "ty");
    return read_body(r, n, d, type, "from");
}

static void read_for(TxReader *r, const TxNode *n, TtStmt *s) {
    s->as.for_in.is_async = tx_take_flag(n, "async");
    s->as.for_in.by_value = tx_take_flag(n, "by_value");
    s->as.for_in.make_iterator = take_expr(r, n, "iterator");
    s->as.for_in.hole = take_hole(r, n, "hole");
    s->as.for_in.next = take_expr(r, n, "next");
    s->as.for_in.pat = take_pat(r, n);
    s->as.for_in.where = take_expr(r, n, "where");
    s->as.for_in.items = take_stmts(r, n, "do", &s->as.for_in.count);
}

static void read_stmt_fields(TxReader *r, TxNode *n, TtStmt *s) {
    TxNode *c;
    switch (tt_stmt_shape(s->kind)) {
    case TT_SH_S_EXPR:
        c = tx_positional(n);
        if (c) s->as.expr = read_expr(r, c);
        break;
    case TT_SH_S_LET:
        s->as.let_var.pat = take_pat(r, n);
        s->as.let_var.init = take_expr(r, n, "init");
        break;
    case TT_SH_S_FUNC: s->as.func = read_func_stmt(r, n); break;
    case TT_SH_S_DECL:
        c = tx_need_positional(r, n, TX_REF, "a type");
        s->as.decl = tx_read_dcl(r, c);
        break;
    case TT_SH_S_TARGET: read_target(r, n, s); break;
    case TT_SH_S_FALL: s->as.fall = tx_take_number(r, n, "to"); break;
    case TT_SH_S_BLOCK: s->as.block.items = need_stmts(r, n, &s->as.block.count); break;
    case TT_SH_S_IF:
        s->as.if_.conds = read_conds(r, n, &s->as.if_.cond_count);
        s->as.if_.then_items = take_stmts(r, n, "then", &s->as.if_.then_count);
        s->as.if_.else_items = take_stmts(r, n, "else", &s->as.if_.else_count);
        break;
    case TT_SH_S_LOOP:
        s->as.loop.conds = read_conds(r, n, &s->as.loop.cond_count);
        s->as.loop.items = take_stmts(r, n, "do", &s->as.loop.count);
        break;
    case TT_SH_S_FOR: read_for(r, n, s); break;
    case TT_SH_S_SWITCH:
        s->as.switch_.subject = take_expr(r, n, "subject");
        s->as.switch_.clauses = read_clauses(r, n, &s->as.switch_.clause_count);
        break;
    case TT_SH_S_DO:
        s->as.do_.thrown = tx_take_ty(r, n, "thrown");
        s->as.do_.exhaustive = tx_take_flag(n, "exhaustive");
        s->as.do_.items = take_stmts(r, n, "do", &s->as.do_.count);
        s->as.do_.catches = read_clauses(r, n, &s->as.do_.catch_count);
        break;
    default: break;
    }
}

static TtStmt *read_stmt(TxReader *r, TxNode *n) {
    if (r->error || is_none(n) || !tx_has_room(r, n)) return NULL;
    TtStmt *s = tt_stmt(r->cx, (TtStmtKind)kind_of(r, &r->stmt_kinds, n, "a statement"), tx_take_loc(r, n, "loc"));
    enter_label(r, n, s);
    if (r->error) return NULL;
    read_stmt_fields(r, n, s);
    tx_finish(r, n);
    return s;
}

/* ---- Bodies ---- */

static const GenSig *take_sig(TxReader *r, const TxNode *n, const GenSig *usual) {
    TxNode *c = tx_take(n, "sig");
    if (!c) return usual;
    if (c->kind == TX_WORD && sv_eq_cstr(c->text, "none")) return NULL;
    return tx_read_text(r, c, TX_AS_SIG, NULL);
}

/* params={ (param @"x" ty="T" own=inout) ... (param @"self" ty="T" self) } */
static void read_params(TxReader *r, TxNode *group, TtBody *b) {
    const Dcl **list = ONE_NEW_N(r->cx->arena, const Dcl *, tx_child_count(group) + 1);
    uint32_t count = 0;
    b->has_self = false;
    for (TxNode *c; (c = tx_positional(group)) && !r->error;) {
        TxNode *name = tx_need_positional(r, c, TX_REF, "the name");
        if (b->has_self) tx_fail(r, c, "self is the last parameter");
        if (!name) return;
        b->has_self = tx_take_flag(c, "self");
        Dcl like = tx_read_like(r, c, name, DCL_PARAM);
        like.sub = b->has_self ? UINT32_MAX : count;
        list[count++] = tx_add_variable(r, name, &like, tx_take_ty(r, c, "ty"), NULL);
        (void)tx_take(c, "own");           /* the type of the body says it */
        tx_finish(r, c);
    }
    tx_finish(r, group);
    b->params = list;
    b->param_count = count;
}

static const Dcl *take_inner(TxReader *r, const TxNode *n, const TtCapture *cap) {
    TxNode *name = tx_take(n, "inner");
    if (!name) return cap->var;
    bool is_let = tx_take_flag(n, "let") || (!tx_take_flag(n, "var") && cap->kind != TT_CAP_WEAK);
    Dcl like = tx_read_like(r, n, name, DCL_VAR);
    if (is_let) like.flags |= DCL_F_LET;
    TyRefKind ref = cap->kind == TT_CAP_WEAK ? TY_REF_WEAK
                  : cap->kind == TT_CAP_UNOWNED ? TY_REF_UNOWNED : TY_REF_UNMANAGED;
    bool is_ref = cap->kind == TT_CAP_WEAK || cap->kind == TT_CAP_UNOWNED || cap->kind == TT_CAP_UNMANAGED;
    return tx_add_variable(r, name, &like, cap->type, is_ref ? &ref : NULL);
}

static void read_captures(TxReader *r, TxNode *group, TtBody *b) {
    TtCapture *list = ONE_NEW_N(r->cx->arena, TtCapture, tx_child_count(group) + 1);
    for (TxNode *c; (c = tx_positional(group)) && !r->error;) {
        TtCapture *cap = &list[b->capture_count++];
        cap->kind = (TtCaptureKind)tx_find_word(r, c, tt_capture_words, TT_CAP_METATYPE + 1);
        cap->var = tx_take_dcl(r, c, "var");
        cap->type = tx_take_ty(r, c, "ty");
        cap->is_actor = tx_take_flag(c, "actor");
        cap->init = take_expr(r, c, "init");
        cap->inner = take_inner(r, c, cap);
        tx_finish(r, c);
    }
    tx_finish(r, group);
    b->captures = list;
}

static void take_facts(TxReader *r, const TxNode *n, TtBody *b, const TtBodyFacts *f, bool known) {
    b->type = tx_has_key(n, "type") ? tx_take_ty(r, n, "type") : f->type;
    b->iso = tx_take_iso(r, n, "iso", f->iso);
    TxNode *params = tx_take_kind(r, n, "params", TX_GROUP);
    if (params) {
        read_params(r, params, b);
    } else {
        if (!known && !r->error) tx_fail(r, n, "type and parameters of this declaration are not known: write them out");
        b->params = f->params;
        b->param_count = f->param_count;
        b->has_self = f->has_self;
        tx_name_params(r, n, b->params, b->param_count);
    }
}

static void take_local_facts(TxReader *r, const TxNode *n, TtBody *b) {
    const TxFunc *f = n->func;
    const DclParam *params = NULL;
    uint32_t count = 0;
    b->type = f->type;
    b->iso = f->iso;
    if (r->error || !dcl_params(r->cx, f->decl, &params, &count)) return;
    const Dcl **list = ONE_NEW_N(r->cx->arena, const Dcl *, count + 1);
    for (uint32_t i = 0; i < count; i++) list[i] = params[i].decl;
    b->params = list;
    b->param_count = count;
}

static TtBody *read_body(TxReader *r, TxNode *n, const Dcl *decl, const Ty *usual_type, const char *loc_key) {
    TtBody *b = ONE_NEW(r->cx->arena, TtBody);
    TtBodyFacts facts;
    const TtBody *outer = r->body;
    const GenSig *outer_sig = r->sig;
    TtNames *clause = r->clause;
    r->clause = NULL;
    b->decl = decl;
    b->outer = outer;
    bool known = tt_body_facts(r->cx, n->func ? NULL : decl, outer, &facts);
    if (!facts.type) facts.type = usual_type;
    r->sig = b->sig = n->func ? n->func->sig : take_sig(r, n, facts.sig);
    TxNode *captures = tx_take_kind(r, n, "captures", TX_GROUP);
    if (captures) read_captures(r, captures, b);        /* outside of the body: `[x = x]` */
    r->body = b;
    if (n->func) take_local_facts(r, n, b);
    else take_facts(r, n, b, &facts, known);
    b->number = tx_take_number(r, n, "number");
    b->autoclosure = tx_take_flag(n, "auto");
    b->checks_actor = tx_take_flag(n, "checks_actor");
    b->older = tx_take_flag(n, "older");
    b->refused = tx_take_kind(r, n, "refused", TX_STRING) != NULL;
    b->loc = tx_take_loc(r, n, loc_key);
    b->end = tx_take_loc(r, n, "end");
    TxNode *symbol = tx_take_kind(r, n, "symbol", TX_STRING);
    if (symbol) b->symbol = symbol->text.ptr;
    if (!r->error) b->stmts = need_stmts(r, n, &b->stmt_count);
    r->body = outer;
    r->sig = outer_sig;
    r->clause = clause;
    return b;
}

/* ---- Local functions, ahead of the statements they stand in ---- */

/* The parameters come before their function, which takes them over, so their parent is what the function stands in. */
static DclParam read_local_param(TxReader *r, TxNode *n, const TxFunc *func, uint32_t i, const Dcl *around) {
    const TyFunc *f = &func->type->as.func;
    DclParam p = {.label = sv_empty(), .name = sv_empty()};
    TxNode *name = tx_need_positional(r, n, TX_REF, "the name"), *label = tx_take_kind(r, n, "label", TX_STRING);
    const Ty *type = tx_take_ty(r, n, "ty");
    (void)tx_take(n, "own");
    if (!name || i >= f->param_count) {
        tx_fail(r, n, "one named parameter for each one of the type is expected");
        return p;
    }
    const TyParam *t = &f->params[i];
    const DclIso none = {.kind = DCL_ISO_NONE};
    Dcl like = tx_read_like(r, n, name, DCL_PARAM);
    like.parent = around;
    like.sub = i;
    p.name = like.name;
    if (!r->error) p.decl = dcl_add_fact(r->cx, &like, type ? type : t->type, func->sig, NULL, 0, NULL, none);
    if (label) p.label = arena_copy_sv(r->cx->module->arena, label->text);
    p.type = t->type;
    p.own = t->own;
    p.variadic = t->variadic;
    p.autoclosure = t->autoclosure;
    p.isolated = t->isolated;
    p.sending = t->sending;
    tx_finish(r, n);
    return p;
}

/* The parameters of a local function under the names that the text gives them. */
static void enter_params(TxReader *r, const TxNode *group, const Dcl *func) {
    const DclParam *params = NULL;
    uint32_t count = 0, i = 0;
    if (r->error || !group) return;
    if (!dcl_params(r->cx, func, &params, &count)) tx_fail(r, group, "the parameters are not known");
    for (const TxNode *c = group->first; c && i < count; c = c->next, i++)
        for (const TxNode *name = c->first; name; name = name->next)
            if (name->kind == TX_REF && !name->key.len && params[i].decl)
                tx_enter_local(r, name, name->text, params[i].decl);
}

static void declare_func(TxReader *r, TxFunc *f, const GenSig *item_sig) {
    const TxFunc *outer = f->outer;
    f->sig = outer ? outer->sig : item_sig;
    if (!f->node->func || r->error) return;
    TxNode *n = f->node, *name = NULL, *type = NULL;
    DclIso none = {.kind = DCL_ISO_NONE};
    r->sig = f->sig = take_sig(r, n, f->sig);
    for (TxNode *c = n->first; c; c = c->next) {
        if (c->kind == TX_REF && !c->key.len) name = c;
        if (sv_eq_cstr(c->key, "ty")) type = c;         /* stays for read_func_stmt */
    }
    f->type = tx_read_text(r, type, TX_AS_TY, NULL);
    f->iso = tx_take_iso(r, n, "iso", none);
    if (!ty_is(f->type, TY_FUNC)) {
        tx_fail(r, n, "a local function needs ty= with a function type");
        return;
    }
    Dcl like = tx_read_like(r, n, name, DCL_FUNC);
    while (outer && !outer->decl) outer = outer->outer;
    if (outer) like.parent = outer->decl;
    TxNode *group = tx_take_kind(r, n, "params", TX_GROUP);
    DclParam *params = ONE_NEW_N(r->cx->arena, DclParam, f->type->as.func.param_count + 1);
    uint32_t count = 0;
    for (TxNode *c; group && !r->error && (c = tx_positional(group)); count++)
        params[count < f->type->as.func.param_count ? count : 0] = read_local_param(r, c, f, count, like.parent);
    if (count != f->type->as.func.param_count) tx_fail(r, n, "params= has to name every parameter of the type");
    if (r->error) return;
    f->decl = dcl_add_fact(r->cx, &like, f->type, f->sig, params, count, NULL, f->iso);
    tx_enter_local(r, name, name->text, f->decl);
    enter_params(r, group, f->decl);
}

/* ---- Whole texts ---- */

/* `{ source }`: finds the brace that closes it. Strings and comments may hold braces. */
static const char *end_of_source(const char *p) {
    uint32_t depth = 0;
    for (; *p; p++) {
        if (p[0] == '/' && p[1] == '/') {
            p += strcspn(p, "\n");
            if (!*p) break;
        } else if (p[0] == '/' && p[1] == '*') {
            const char *end = strstr(p + 2, "*/");
            if (!end) break;
            p = end + 1;
        } else if (*p == '"') {
            for (p++; *p && *p != '"'; p++)
                if (p[0] == '\\' && p[1]) p++;
            if (!*p) break;
        } else if (*p == '{') {
            depth++;
        } else if (*p == '}' && --depth == 0) {
            return p;
        }
    }
    return NULL;
}

static void read_decls(TxReader *r, uint32_t line, uint32_t col) {
    tx_skip_space(r);
    const char *end = *r->p == '{' ? end_of_source(r->p) : NULL;
    if (!end) {
        tx_fail_at(r, line, col, "decls { ... } has no end");
        return;
    }
    const char *why = NULL;
    SourceFile *file = one_parse_decls(r->cx, sv_make(r->p + 1, (uint32_t)(end - r->p - 1)), &why);
    if (!file) {
        /* The first line of the source stands behind the brace, so its numbers begin there. */
        unsigned at_line = 0, at_col = 0;
        int used = 0;
        if (sscanf(why, "%u:%u: %n", &at_line, &at_col, &used) != 2) at_line = 1;
        uint32_t at = line + at_line - 1;
        tx_fail_at(r, at, at_line == 1 ? col + 1 + at_col : at_col, "the declarations do not parse: %s", why + used);
        return;
    }
    if (!dcl_add_source(r->cx, file, r->cx->file)) tx_fail_at(r, line, col, "the declarations are not understood");
    r->outside = (TtNames){r->cx->arena, NULL, 0, 0};       /* a name may mean more than one thing now */
    for (const char *p = r->p; p < end; p++) {
        if (*p != '\n') continue;
        r->line++;
        r->line_start = p + 1;
    }
    r->p = end + 1;
}

static void read_types(TxReader *r, TxNode *n) {
    TxNode *group = tx_need_positional(r, n, TX_GROUP, "{ types }");
    if (!group) return;
    for (TxNode *c; (c = tx_positional(group));) *ONE_PUSH(r->cx->arena, &r->file->types) = tx_read_dcl(r, c);
    tx_finish(r, group);
}

/* opaque @"M.f()" { "M.Circle" } */
static void read_opaque(TxReader *r, TxNode *n) {
    const Dcl *owner = tx_read_dcl(r, tx_need_positional(r, n, TX_REF, "a declaration"));
    TxNode *group = tx_need_positional(r, n, TX_GROUP, "{ types }");
    const Ty **types = ONE_NEW_N(r->cx->arena, const Ty *, group ? tx_child_count(group) + 1 : 1);
    uint32_t count = 0;
    if (!owner || !group) return;
    if (!dcl_sig(r->cx, owner, &r->sig)) tx_fail(r, n, "the generic signature of the declaration is not known");
    for (TxNode *c; (c = tx_positional(group));) types[count++] = tx_read_text(r, c, TX_AS_TY, NULL);
    tx_finish(r, group);
    if (!r->error && !dcl_set_opaque(r->cx, owner, types, count)) tx_fail(r, n, "it does not have that many opaque results");
}

typedef struct Vars {
    Arena *arena;
    ONE_VEC(const Dcl *) list;
} Vars;

static bool note_var(void *ctx, const TtPat *p) {
    Vars *v = ctx;
    if (p->kind == TT_P_VAR && p->decl) *ONE_PUSH(v->arena, &v->list) = p->decl;
    return true;
}

static void read_global(TxReader *r, TxNode *n, const Dcl *decl) {
    TtGlobal g = {0};
    Vars vars = {r->cx->arena, {NULL, 0, 0}};
    TtVisit visit = {.ctx = &vars, .pat = note_var};
    g.top_level = tx_take_flag(n, "top_level");
    g.pat = take_pat(r, n);
    tt_walk_pat(&visit, g.pat);
    g.vars = vars.list.items;
    g.var_count = vars.list.count;
    if (g.pat && !r->error) g.init = read_body(r, n, decl, tt_getter_type(r->cx, g.pat->ty), "loc");
    else if (!g.pat) tx_fail(r, n, "pat= is missing");
    if (g.init && !g.init->stmt_count) g.init = NULL;
    *ONE_PUSH(r->cx->arena, &r->file->globals) = g;
}

/* Local functions need the signature around them, so sig= is looked at before the body is read. */
static void declare_funcs(TxReader *r, const TxNode *n, const Dcl *decl) {
    TtBodyFacts facts;
    if (!r->funcs.count) return;
    (void)tt_body_facts(r->cx, decl, NULL, &facts);
    TxNode *own = NULL;
    for (TxNode *c = n->first; c; c = c->next)
        if (sv_eq_cstr(c->key, "sig")) own = c;
    if (own) facts.sig = own->kind == TX_WORD ? NULL : tx_read_text(r, own, TX_AS_SIG, NULL);
    TtBody around = {.decl = decl, .sig = facts.sig};
    for (uint32_t i = 0; i < r->funcs.count; i++) {
        r->body = &around;
        declare_func(r, r->funcs.items[i], facts.sig);
    }
    r->body = NULL;
    r->sig = NULL;
}

static void read_body_item(TxReader *r, TxNode *n) {
    const Dcl *decl = n->first->kind == TX_REF && !n->first->key.len ? tx_read_dcl(r, tx_positional(n)) : NULL;
    declare_funcs(r, n, decl);
    if (r->error) return;
    if (sv_eq_cstr(n->text, "global")) {
        read_global(r, n, decl);
        return;
    }
    TtBody *b = read_body(r, n, decl, decl ? NULL : tt_getter_type(r->cx, ty_void(r->cx)), "loc");
    if (sv_eq_cstr(n->text, "body")) {
        *ONE_PUSH(r->cx->arena, &r->file->bodies) = b;
        return;
    }
    if (r->file->main) tx_fail(r, n, "there is one main");
    r->file->main = b;
}

static void read_top(TxReader *r) {
    static const char *const words[] = {"types", "opaque", "global", "main", "body"};
    uint32_t line = r->line, col = tx_column(r);
    StrView word = tx_read_word(r);
    if (sv_eq_cstr(word, "decls")) {
        read_decls(r, line, col);
        return;
    }
    tx_start_item(r);
    uint32_t which = 0;
    while (which < 5 && !sv_eq_cstr(word, words[which])) which++;
    if (which == 5) tx_fail_at(r, line, col, "decls, opaque, types, global, main or body is expected");
    TxNode *n = r->error ? NULL : tx_read_item(r, word, line, col, true);
    if (!n) return;
    if (which == 0) read_types(r, n);
    else if (which == 1) read_opaque(r, n);
    else read_body_item(r, n);
    tx_finish(r, n);
}

static void enter_kinds(TxReader *r) {
    for (uint32_t i = 1; i < TT_E_COUNT; i++)
        *tt_names_at(&r->expr_kinds, sv_from_cstr(tt_expr_name((TtExprKind)i))) = (void *)(uintptr_t)i;
    for (uint32_t i = 1; i < TT_S_COUNT; i++)
        *tt_names_at(&r->stmt_kinds, sv_from_cstr(tt_stmt_name((TtStmtKind)i))) = (void *)(uintptr_t)i;
    for (uint32_t i = 1; i < TT_C_COUNT; i++)
        *tt_names_at(&r->conv_kinds, sv_from_cstr(tt_conv_name((TtConvKind)i))) = (void *)(uintptr_t)i;
    for (uint32_t i = 0; i <= TT_P_EXPR; i++)
        *tt_names_at(&r->pat_kinds, sv_from_cstr(tt_pat_name((TtPatKind)i))) = (void *)(uintptr_t)(i + 1);
}

TtFile *tt_parse(OneCx *cx, const char *text, const char **why) {
    TtNames names = {cx->arena, NULL, 0, 0};
    TxReader r = {.cx = cx, .p = text, .line_start = text, .line = 1, .outside = names, .expr_kinds = names,
                .stmt_kinds = names, .conv_kinds = names, .pat_kinds = names};
    r.file = ONE_NEW(cx->arena, TtFile);
    enter_kinds(&r);
    for (tx_skip_space(&r); *r.p && !r.error; tx_skip_space(&r)) read_top(&r);
    if (why) *why = r.error;
    return r.error ? NULL : r.file;
}
