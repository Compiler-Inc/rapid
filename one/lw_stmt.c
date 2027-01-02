/*
 * lw_stmt.c: if, guard, defer, the jumps, and expressions with several ways to their value.
 */
#include "lw_flow.h"
#include "tt_priv.h"
#include "ty_table.h"

void lw_go_on(LwFn *f, const LwJump *at) { irb_at(&f->b, at->used ? at->block : NULL); }

/* ---- Several ways to one value ---- */

static bool is_closure_expr(const TtExpr *e) {
    while (e && e->kind == TT_E_CONVERT) e = e->as.convert.expr;
    return e && (e->kind == TT_E_CLOSURE || e->kind == TT_E_FUNC);
}

static void join_begin(LwFn *f, LwJoin *j, const Ty *formal, LwWant want, bool heap_closures) {
    *j = (LwJoin){.want = want};
    const Ty *ty = lw_lowered(f, formal, want.pattern);
    if (want.use == LW_INTO && !ty_is_void(ty)) {
        j->ty = ty;
        j->memory = want.into;
    } else if (want.use != LW_IGNORE && !ty_is_void(ty)) {
        if (heap_closures && ty_is(ty, TY_LFUNC) && ty->as.lfunc->noescape && ty->as.lfunc->rep == IR_REP_THICK) {
            IrSig esc = *ty->as.lfunc;
            esc.noescape = false;
            j->noescape_ty = ty;
            j->ty = ty_lfunc(f->cx, ir_sig(f->cx, &esc));
            j->end = lw_jump_here(f);
            j->param = irb_param(&f->b, j->end.block, j->ty, false, IR_OWNED);
            return;
        }
        TlClass c = lw_class(f, ty);
        j->ty = ty;
        if (c.address_only) j->memory = lw_temp(f, ty);
        j->end = lw_jump_here(f);
        if (!j->memory) j->param = irb_param(&f->b, j->end.block, ty, false, c.trivial ? IR_NONE : IR_OWNED);
        return;
    }
    j->end = lw_jump_here(f);
}

void lw_join_begin(LwFn *f, LwJoin *j, const Ty *formal, LwWant want) { join_begin(f, j, formal, want, false); }

void lw_join_value(LwFn *f, LwJoin *j, LwVal v) {
    if (!irb_reachable(&f->b)) return;
    if (!j->param) {
        if (j->memory) lw_put(f, v, j->memory);
        lw_go(f, &j->end, NULL, 0);
        return;
    }
    IrValue *value = lw_forward(f, v);
    lw_go(f, &j->end, &value, 1);
}

bool lw_join_expr(LwFn *f, LwJoin *j, const TtExpr *e) {
    LwScope scope = lw_scope(f);
    LwWant want = {!j->ty ? LW_IGNORE : j->memory ? LW_INTO : LW_OWNED, j->memory, lw_pattern_here(f, j->want.pattern), false};
    LwVal v;
    const bool saved = f->heap_closure;
    if (j->noescape_ty) f->heap_closure = true;
    const bool ok = lw_expr(f, e, want, &v);
    f->heap_closure = saved;
    if (!ok) return false;
    lw_join_value(f, j, v);
    lw_end_scope(f, scope);
    return true;
}

LwVal lw_join_end(LwFn *f, LwJoin *j) {
    lw_go_on(f, &j->end);
    if (!irb_reachable(&f->b)) return lw_plain(NULL);
    if (j->param) {
        LwVal v = lw_own(f, j->param);
        return j->noescape_ty ? lw_to_lowered(f, v, j->noescape_ty) : v;
    }
    return j->memory && j->want.use != LW_INTO ? lw_own(f, j->memory) : lw_plain(NULL);
}

bool lw_expr_ternary(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    LwJoin join;
    join_begin(f, &join, e->ty, want, is_closure_expr(e->as.ternary.yes) && is_closure_expr(e->as.ternary.no));
    LwJump otherwise = lw_jump_here(f);
    if (!lw_test(f, e->as.ternary.cond, &otherwise) || !lw_join_expr(f, &join, e->as.ternary.yes)) return false;
    lw_go_on(f, &otherwise);
    if (irb_reachable(&f->b) && !lw_join_expr(f, &join, e->as.ternary.no)) return false;
    *out = lw_join_end(f, &join);
    return true;
}

/* `let x = if ... { a } else { b }`: a value is given to the innermost of these expressions. */
static const TtStmt value_of_statement;

bool lw_expr_stmt(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    LwJoin join;
    lw_join_begin(f, &join, e->ty, want);
    lw_push_target(f, &value_of_statement, &join.end, NULL);
    if (!lw_stmt(f, e->as.stmt)) return false;
    lw_pop_target(f);
    if (irb_reachable(&f->b)) {
        if (join.ty) return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_CONTROL, e->loc, "a way through a statement gives no value");
        lw_go(f, &join.end, NULL, 0);
    }
    *out = lw_join_end(f, &join);
    return true;
}

bool lw_stmt_yield_value(LwFn *f, const TtStmt *s) {
    LwJump *end = lw_target(f, &value_of_statement, false);
    return end && lw_join_expr(f, (LwJoin *)(void *)end, s->as.expr);
}

/* ---- if and guard ---- */

bool lw_stmt_if(LwFn *f, const TtStmt *s) {
    LwJump end = lw_jump_here(f), other = {0};
    bool has_else = s->as.if_.else_count != 0;
    if (has_else) other = lw_jump_here(f);
    lw_push_target(f, s, &end, NULL);
    LwScope scope = lw_scope(f);
    if (!lw_cond(f, s->as.if_.conds, s->as.if_.cond_count, has_else ? &other : &end) ||
        !lw_block(f, s->as.if_.then_items, s->as.if_.then_count, s->end)) return false;
    lw_go(f, &end, NULL, 0);
    lw_end_scope(f, scope);
    if (has_else) {
        lw_go_on(f, &other);
        if (!lw_block(f, s->as.if_.else_items, s->as.if_.else_count, s->as.if_.else_end)) return false;
        lw_go(f, &end, NULL, 0);
    }
    lw_pop_target(f);
    lw_go_on(f, &end);
    return true;
}

/* The variables stay for the statements that follow, so the other way is made first: it must not see them. */
bool lw_stmt_guard(LwFn *f, const TtStmt *s) {
    LwJump otherwise = lw_jump_here(f);
    IrBlock *here = f->b.block;
    irb_at(&f->b, otherwise.block);
    if (!lw_block(f, s->as.if_.else_items, s->as.if_.else_count, s->as.if_.else_end)) return false;
    if (irb_reachable(&f->b)) {
        return lw_refuse(f, ONE_WHY_SOURCE, ONE_CAP_CONTROL, s->loc, "the else of a guard goes on behind it");
    }
    irb_at(&f->b, here);
    f->b.loc = s->loc;
    return lw_cond(f, s->as.if_.conds, s->as.if_.cond_count, &otherwise);
}

/* ---- Jumps ---- */

static bool jump(LwFn *f, const TtStmt *s, bool is_continue) {
    LwJump *to = lw_target(f, s->as.target, is_continue);
    if (!to) return lw_refuse(f, ONE_WHY_BUG, ONE_CAP_CONTROL, s->loc, "a jump without a place to go to");
    lw_go(f, to, NULL, 0);
    return true;
}
bool lw_stmt_break(LwFn *f, const TtStmt *s) { return jump(f, s, false); }
bool lw_stmt_continue(LwFn *f, const TtStmt *s) { return jump(f, s, true); }

/* ---- defer ---- */

typedef struct DeferEntry {
    const TtStmt *stmt;
    bool emitted;
} DeferEntry;

typedef struct OpenPair { uint32_t from, to; } OpenPair;
typedef struct StmtPair { const TtStmt *from; TtStmt *to; } StmtPair;

typedef struct DeferClone {
    TyMapper map;                /* first: map_opened recovers DeferClone from it */
    LwFn *f;
    ONE_VEC(OpenPair) opens;
    ONE_VEC(StmtPair) stmts;
    bool failed;
} DeferClone;

static bool skip_body(void *ctx, const TtBody *b) { (void)ctx; (void)b; return false; }

static bool find_open(DeferClone *c, uint32_t id, uint32_t *out) {
    for (uint32_t i = 0; i < c->opens.count; i++) {
        if (c->opens.items[i].from == id) { *out = c->opens.items[i].to; return true; }
    }
    return false;
}

static bool scan_open(void *ctx, const TtExpr *e) {
    DeferClone *c = ctx;
    uint32_t unused;
    if (e->kind == TT_E_OPEN && !find_open(c, e->as.open.opened_id, &unused)) {
        *ONE_PUSH(c->f->cx->arena, &c->opens) = (OpenPair){e->as.open.opened_id, 0};
    }
    return true;
}

static const Ty *map_opened(OneCx *cx, TyMapper *m, const Ty *t) {
    DeferClone *c = (DeferClone *)m;
    uint32_t to;
    if (t->kind != TY_OPENED || !find_open(c, t->as.opened.id, &to)) return NULL;
    return ty_opened(cx, to, ty_map(cx, m, t->as.opened.exist));
}

static const Ty *remap_ty(DeferClone *c, const Ty *t) {
    if (!t || !(t->flags & TY_HAS_OPENED)) return t;
    c->map.steps = 0;
    c->map.seen = (TyMap){0};
    return ty_map(c->f->cx, &c->map, t);
}

static const Conf *remap_conf(DeferClone *c, const Conf *conf) {
    if (!conf || c->failed || !(conf->flags & TY_HAS_OPENED)) return conf;
    const Ty *type = remap_ty(c, conf->type);
    const Conf *out = NULL;
    if (ty_conforms(c->f->cx, type, conf->proto, c->f->sig, &out) == TY_YES) return out;
    c->failed = true;
    lw_refuse(c->f, ONE_WHY_UNKNOWN, ONE_CAP_EXISTENTIALS, c->f->b.loc,
              "a conformance for a reopened existential in a defer is not known");
    return conf;
}

static const Conf *const *remap_confs(DeferClone *c, const Conf *const *in, uint32_t count) {
    if (!in || !count) return in;
    const Conf **out = ONE_NEW_N(c->f->cx->arena, const Conf *, count);
    for (uint32_t i = 0; i < count; i++) out[i] = remap_conf(c, in[i]);
    return out;
}

static const Substs *remap_subs(DeferClone *c, const Substs *subs, bool plain) {
    if (!subs || c->failed) return subs;
    const uint32_t count = subs->sig->param_count;
    uint32_t flags = 0;
    for (uint32_t i = 0; i < count; i++) flags |= subs->types[i]->flags;
    if (!(flags & TY_HAS_OPENED)) return subs;
    const Ty **types = ONE_NEW_N(c->f->cx->arena, const Ty *, count);
    for (uint32_t i = 0; i < count; i++) types[i] = remap_ty(c, subs->types[i]);
    const Substs *out = plain ? ty_substs_plain(c->f->cx, types, count) : ty_substs(c->f->cx, subs->sig, types, c->f->sig);
    if (!out) {
        c->failed = true;
        lw_refuse(c->f, ONE_WHY_UNKNOWN, ONE_CAP_EXISTENTIALS, c->f->b.loc,
                  "generic arguments for a reopened existential in a defer are not known");
        return subs;
    }
    return out;
}

static TtExpr *clone_expr(DeferClone *c, const TtExpr *src);
static TtStmt *clone_stmt(DeferClone *c, const TtStmt *src);

static TtExpr *const *clone_exprs(DeferClone *c, TtExpr *const *items, uint32_t count) {
    if (!items || !count) return items;
    TtExpr **out = ONE_NEW_N(c->f->cx->arena, TtExpr *, count);
    for (uint32_t i = 0; i < count; i++) out[i] = clone_expr(c, items[i]);
    return out;
}

static TtStmt *const *clone_stmts(DeferClone *c, TtStmt *const *items, uint32_t count) {
    if (!items || !count) return items;
    TtStmt **out = ONE_NEW_N(c->f->cx->arena, TtStmt *, count);
    for (uint32_t i = 0; i < count; i++) out[i] = clone_stmt(c, items[i]);
    return out;
}

static void remap_ref(DeferClone *c, TtRef *ref) {
    ref->subs = remap_subs(c, ref->subs, false);
    ref->base = clone_expr(c, ref->base);
    ref->conf = remap_conf(c, ref->conf);
}

static const TtArg *clone_args(DeferClone *c, const TtArg *args, uint32_t count) {
    if (!args || !count) return args;
    TtArg *out = ONE_NEW_N(c->f->cx->arena, TtArg, count);
    for (uint32_t i = 0; i < count; i++) {
        out[i] = args[i];
        out[i].expr = clone_expr(c, args[i].expr);
        out[i].items = clone_exprs(c, args[i].items, args[i].item_count);
    }
    return out;
}

static void remap_hop(DeferClone *c, TtHop *hop) {
    hop->to.actor = remap_ty(c, hop->to.actor);
    hop->actor = clone_expr(c, hop->actor);
}

static void remap_call(DeferClone *c, TtCall *call) {
    remap_ref(c, &call->callee);
    call->value = clone_expr(c, call->value);
    call->func_type = remap_ty(c, call->func_type);
    call->args = clone_args(c, call->args, call->arg_count);
    remap_hop(c, &call->hop);
}

static const TtKeyPath *clone_keypath(DeferClone *c, const TtKeyPath *src) {
    if (!src) return NULL;
    TtKeyPath *kp = ONE_NEW(c->f->cx->arena, TtKeyPath);
    *kp = *src;
    kp->root = remap_ty(c, kp->root);
    kp->value = remap_ty(c, kp->value);
    if (kp->part_count) {
        TtKeyPathPart *parts = ONE_NEW_N(c->f->cx->arena, TtKeyPathPart, kp->part_count);
        for (uint32_t i = 0; i < kp->part_count; i++) {
            parts[i] = src->parts[i];
            remap_ref(c, &parts[i].ref);
            parts[i].args = clone_args(c, src->parts[i].args, src->parts[i].arg_count);
            parts[i].equatable = remap_confs(c, src->parts[i].equatable, src->parts[i].arg_count);
            parts[i].hashable = remap_confs(c, src->parts[i].hashable, src->parts[i].arg_count);
            parts[i].type = remap_ty(c, src->parts[i].type);
        }
        kp->parts = parts;
    }
    return kp;
}

static TtExpr *clone_expr(DeferClone *c, const TtExpr *src) {
    if (!src) return NULL;
    TtExpr *e = ONE_NEW(c->f->cx->arena, TtExpr);
    *e = *src;
    e->ty = remap_ty(c, e->ty);
    switch (tt_expr_shape(e->kind)) {
    case TT_SH_LIT:
        e->as.lit.conf = remap_conf(c, e->as.lit.conf);
        remap_ref(c, &e->as.lit.init);
        e->as.lit.raw = remap_ty(c, e->as.lit.raw);
        break;
    case TT_SH_LIST:
        e->as.list.items = clone_exprs(c, e->as.list.items, e->as.list.count);
        e->as.list.conf = remap_conf(c, e->as.list.conf);
        remap_ref(c, &e->as.list.init);
        break;
    case TT_SH_REF: remap_ref(c, &e->as.ref); break;
    case TT_SH_CALL: remap_call(c, &e->as.call); break;
    case TT_SH_ELEM: e->as.elem.base = clone_expr(c, e->as.elem.base); break;
    case TT_SH_LOAD:
        e->as.load.place = clone_expr(c, e->as.load.place);
        remap_hop(c, &e->as.load.hop);
        break;
    case TT_SH_UNARY: e->as.unary = clone_expr(c, e->as.unary); break;
    case TT_SH_BINARY:
        e->as.binary.lhs = clone_expr(c, e->as.binary.lhs);
        e->as.binary.rhs = clone_expr(c, e->as.binary.rhs);
        break;
    case TT_SH_TERNARY:
        e->as.ternary.cond = clone_expr(c, e->as.ternary.cond);
        e->as.ternary.yes = clone_expr(c, e->as.ternary.yes);
        e->as.ternary.no = clone_expr(c, e->as.ternary.no);
        break;
    case TT_SH_STMT: e->as.stmt = clone_stmt(c, e->as.stmt); break;
    case TT_SH_CLOSURE: break;   /* closures are lowered once and keep their TtBody identity */
    case TT_SH_KEYPATH: e->as.keypath = clone_keypath(c, e->as.keypath); break;
    case TT_SH_CAST:
        e->as.cast.expr = clone_expr(c, e->as.cast.expr);
        e->as.cast.to = remap_ty(c, e->as.cast.to);
        break;
    case TT_SH_CONVERT:
        e->as.convert.expr = clone_expr(c, e->as.convert.expr);
        e->as.convert.inner = clone_expr(c, e->as.convert.inner);
        e->as.convert.inner2 = clone_expr(c, e->as.convert.inner2);
        e->as.convert.elems = clone_exprs(c, e->as.convert.elems, e->as.convert.elem_count);
        e->as.convert.confs = remap_confs(c, e->as.convert.confs, e->as.convert.conf_count);
        break;
    case TT_SH_OPEN: {
        uint32_t to;
        if (e->kind == TT_E_OPEN && find_open(c, e->as.open.opened_id, &to)) e->as.open.opened_id = to;
        e->as.open.value = clone_expr(c, e->as.open.value);
        e->as.open.body = clone_expr(c, e->as.open.body);
        break;
    }
    case TT_SH_BUILTIN:
        e->as.builtin.subs = remap_subs(c, e->as.builtin.subs, true);
        e->as.builtin.args = clone_exprs(c, e->as.builtin.args, e->as.builtin.arg_count);
        break;
    case TT_SH_DEFAULT_ARG: e->as.default_arg.subs = remap_subs(c, e->as.default_arg.subs, false); break;
    default: break;
    }
    return e;
}

static TtPat *clone_pat(DeferClone *c, const TtPat *src) {
    if (!src) return NULL;
    TtPat *p = ONE_NEW(c->f->cx->arena, TtPat);
    *p = *src;
    p->ty = remap_ty(c, p->ty);
    p->cast = remap_ty(c, p->cast);
    if (p->sub_count) {
        TtPat **subs = ONE_NEW_N(c->f->cx->arena, TtPat *, p->sub_count);
        for (uint32_t i = 0; i < p->sub_count; i++) subs[i] = clone_pat(c, src->subs[i]);
        p->subs = subs;
    }
    p->match = clone_expr(c, p->match);
    return p;
}

static const TtCond *clone_conds(DeferClone *c, const TtCond *conds, uint32_t count) {
    if (!conds || !count) return conds;
    TtCond *out = ONE_NEW_N(c->f->cx->arena, TtCond, count);
    for (uint32_t i = 0; i < count; i++) {
        out[i] = conds[i];
        out[i].expr = clone_expr(c, conds[i].expr);
        out[i].pat = clone_pat(c, conds[i].pat);
    }
    return out;
}

static const TtClause *clone_clauses(DeferClone *c, const TtClause *clauses, uint32_t count) {
    if (!clauses || !count) return clauses;
    TtClause *out = ONE_NEW_N(c->f->cx->arena, TtClause, count);
    for (uint32_t i = 0; i < count; i++) {
        out[i] = clauses[i];
        if (clauses[i].pat_count) {
            TtPat **pats = ONE_NEW_N(c->f->cx->arena, TtPat *, clauses[i].pat_count);
            for (uint32_t j = 0; j < clauses[i].pat_count; j++) pats[j] = clone_pat(c, clauses[i].pats[j]);
            out[i].pats = pats;
            if (clauses[i].wheres) out[i].wheres = clone_exprs(c, clauses[i].wheres, clauses[i].pat_count);
        }
        out[i].body = clone_stmts(c, clauses[i].body, clauses[i].body_count);
    }
    return out;
}

static TtStmt *find_stmt(const DeferClone *c, const TtStmt *from) {
    for (uint32_t i = 0; i < c->stmts.count; i++) {
        if (c->stmts.items[i].from == from) return c->stmts.items[i].to;
    }
    return NULL;
}

static TtStmt *clone_stmt(DeferClone *c, const TtStmt *src) {
    if (!src) return NULL;
    TtStmt *s = ONE_NEW(c->f->cx->arena, TtStmt);
    *s = *src;
    *ONE_PUSH(c->f->cx->arena, &c->stmts) = (StmtPair){src, s};
    switch (tt_stmt_shape(s->kind)) {
    case TT_SH_S_EXPR: s->as.expr = clone_expr(c, s->as.expr); break;
    case TT_SH_S_LET:
        s->as.let_var.pat = clone_pat(c, s->as.let_var.pat);
        s->as.let_var.init = clone_expr(c, s->as.let_var.init);
        break;
    case TT_SH_S_FUNC: break;    /* local functions are lowered once */
    case TT_SH_S_TARGET: {
        TtStmt *mapped = find_stmt(c, s->as.target);
        if (mapped) s->as.target = mapped;
        break;
    }
    case TT_SH_S_BLOCK: s->as.block.items = clone_stmts(c, s->as.block.items, s->as.block.count); break;
    case TT_SH_S_IF:
        s->as.if_.conds = clone_conds(c, s->as.if_.conds, s->as.if_.cond_count);
        s->as.if_.then_items = clone_stmts(c, s->as.if_.then_items, s->as.if_.then_count);
        s->as.if_.else_items = clone_stmts(c, s->as.if_.else_items, s->as.if_.else_count);
        break;
    case TT_SH_S_LOOP:
        s->as.loop.conds = clone_conds(c, s->as.loop.conds, s->as.loop.cond_count);
        s->as.loop.items = clone_stmts(c, s->as.loop.items, s->as.loop.count);
        break;
    case TT_SH_S_FOR:
        s->as.for_in.pat = clone_pat(c, s->as.for_in.pat);
        s->as.for_in.make_iterator = clone_expr(c, s->as.for_in.make_iterator);
        s->as.for_in.next = clone_expr(c, s->as.for_in.next);
        s->as.for_in.where = clone_expr(c, s->as.for_in.where);
        s->as.for_in.items = clone_stmts(c, s->as.for_in.items, s->as.for_in.count);
        break;
    case TT_SH_S_SWITCH:
        s->as.switch_.subject = clone_expr(c, s->as.switch_.subject);
        s->as.switch_.clauses = clone_clauses(c, s->as.switch_.clauses, s->as.switch_.clause_count);
        break;
    case TT_SH_S_DO:
        s->as.do_.items = clone_stmts(c, s->as.do_.items, s->as.do_.count);
        s->as.do_.catches = clone_clauses(c, s->as.do_.catches, s->as.do_.catch_count);
        s->as.do_.thrown = remap_ty(c, s->as.do_.thrown);
        break;
    default: break;
    }
    return s;
}

static const TtStmt *reopen_defer(LwFn *f, const TtStmt *s) {
    DeferClone c = {.map = {.leaf = map_opened, .mask = TY_HAS_OPENED}, .f = f};
    const TtVisit scan = {.ctx = &c, .expr = scan_open, .body = skip_body};
    tt_walk_stmt(&scan, s);
    if (!c.opens.count) return s;
    for (uint32_t i = 0; i < c.opens.count; i++) {
        if (f->cx->hole_count < f->func->opened_count) f->cx->hole_count = f->func->opened_count;
        c.opens.items[i].to = lw_new_opened(f);
    }
    TtStmt *copy = clone_stmt(&c, s);
    return c.failed ? NULL : copy;
}

/* Every way out gets a copy of the statements; copies after the first get fresh opened-existential ids. */
static void run_defer(LwFn *f, void *data, bool on_error) {
    (void)on_error;
    DeferEntry *entry = data;
    const TtStmt *s = entry->emitted ? reopen_defer(f, entry->stmt) : entry->stmt;
    entry->emitted = true;
    if (!s) return;
    SrcLoc outer = f->b.loc;
    if (lw_block(f, s->as.block.items, s->as.block.count, s->end)) f->b.loc = outer;
}

bool lw_stmt_defer(LwFn *f, const TtStmt *s) {
    if (s->end.line) *ONE_PUSH(f->cx->arena, &f->func->defers) = (IrSpan){s->loc, s->end};
    DeferEntry *entry = ONE_NEW(f->cx->arena, DeferEntry);
    *entry = (DeferEntry){.stmt = s, .emitted = false};
    lw_push_cleanup(f, run_defer, entry);
    return true;
}
