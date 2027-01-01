/*
 * lw_pack_closure.c: closures inside `repeat` that use an element of the loop around them.
 *
 * An element of a pack is opened in the function that has the loop, and the function of the closure cannot see it. So that
 * one gets more generic parameters, one for each element that is mentioned: `<each T, U>`, with what the signature says about
 * every element of T said about U. `each x` becomes a constant that the closure captures. The tree of the closure is
 * rewritten in place, since it is lowered only once.
 */
#include "lw.h"
#include "tt_priv.h"
#include "ty_table.h"

/* lw_pack.c */
bool lw_has_expansion(const Ty *t);
bool lw_is_open_element(const IrFunc *func, uint32_t id);
/* lw_closure.c: the closure as the function that makes it has to make it, and the arguments for its signature. *subs NULL: it
 * uses no element of a loop around it, and is given back as it is. NULL after a refusal. */
const TtBody *lw_closure_in_round(LwFn *f, const TtBody *c, const Substs **subs);

/* `each x` of the loop around: its placeholder outside, and the constant inside. */
typedef struct Value { const TtExpr *outside; const Dcl *inside; } Value;
typedef struct Renamed { const Dcl *from, *to; } Renamed;

typedef struct Round {
    TyMapper map;                /* first: `leaf` gets back from it */
    LwFn *f;
    const Dcl *owner;
    ONE_VEC(const Ty *) elements;    /* parameter number i of the new depth stands for elements[i] */
    ONE_VEC(uint32_t) closed;        /* numbers of elements that belong to loops of the closure itself */
    ONE_VEC(Value) values;
    ONE_VEC(Renamed) names;
    uint32_t depth;
    const GenSig *sig;           /* NULL while elements are only looked for */
    bool naming, failed;         /* naming: an element becomes its parameter */
} Round;

static bool stop(Round *r, OneWhy why, const char *what) {
    r->failed = true;
    return lw_refuse(r->f, why, ONE_CAP_PACKS, r->f->b.loc, "%s", what);
}

/* ---- Types ---- */

static bool is_of_loop_around(Round *r, uint32_t id) {
    for (uint32_t i = 0; i < r->elements.count; i++) if (r->elements.items[i]->as.pack_element.id == id) return true;
    for (uint32_t i = 0; i < r->closed.count; i++) if (r->closed.items[i] == id) return false;
    if (lw_is_open_element(r->f->func, id)) return true;
    *ONE_PUSH(r->f->cx->arena, &r->closed) = id;
    return false;
}

static const Ty *replaced(OneCx *cx, TyMapper *m, const Ty *t) {
    Round *r = (Round *)m;
    if (t->kind != TY_PACK_ELEMENT) return NULL;
    if (!is_of_loop_around(r, t->as.pack_element.id)) return t;
    uint32_t i = 0;
    while (i < r->elements.count && r->elements.items[i] != t) i++;
    if (i == r->elements.count) {
        if (r->sig) return ty_unknown(cx);
        *ONE_PUSH(cx->arena, &r->elements) = t;
    }
    return r->naming ? ty_param(cx, r->depth, i, false) : t;
}

static const Ty *mapped(Round *r, const Ty *t) {
    if (!t || !(t->flags & TY_HAS_PACK_ELEMENT)) return t;
    r->map.steps = 0;
    r->map.seen = (TyMap){0};
    const Ty *to = ty_map(r->f->cx, &r->map, t);
    if (r->sig) to = ty_reduce(r->f->cx, to, r->sig);
    if (!ty_known(to) && !r->failed) stop(r, ONE_WHY_UNKNOWN, "a type in a closure that uses an element of a parameter pack");
    return to;
}

static void type_at(Round *r, const Ty **at) { *at = mapped(r, *at); }

static void conf_at(Round *r, const Conf **at) {
    const Conf *c = *at;
    if (!c || r->failed || !(c->flags & TY_HAS_PACK_ELEMENT)) return;
    const Ty *type = mapped(r, c->type);
    if (r->sig && !r->failed && ty_conforms(r->f->cx, type, c->proto, r->sig, at) != TY_YES) {
        stop(r, ONE_WHY_UNKNOWN, "a conformance in a closure that uses an element of a parameter pack");
    }
}

static void confs_at(Round *r, const Conf *const **at, uint32_t count) {
    if (!*at || !count) return;
    const Conf **confs = ONE_NEW_N(r->f->cx->arena, const Conf *, count);
    for (uint32_t i = 0; i < count; i++) {
        confs[i] = (*at)[i];
        conf_at(r, &confs[i]);
    }
    *at = confs;
}

static void subs_at(Round *r, const Substs **at, bool plain) {
    OneCx *cx = r->f->cx;
    const Substs *s = *at;
    if (!s || r->failed) return;
    const uint32_t count = s->sig->param_count;
    uint32_t flags = 0;
    for (uint32_t i = 0; i < count; i++) flags |= s->types[i]->flags;
    if (!(flags & TY_HAS_PACK_ELEMENT)) return;
    const Ty **types = ONE_NEW_N(cx->arena, const Ty *, count);
    for (uint32_t i = 0; i < count; i++) types[i] = mapped(r, s->types[i]);
    if (!r->sig || r->failed) return;
    *at = plain ? ty_substs_plain(cx, types, count) : ty_substs(cx, s->sig, types, r->sig);
    if (!*at) stop(r, ONE_WHY_UNKNOWN, "the generic arguments in a closure that uses an element of a parameter pack");
}

/* ---- The tree ---- */

static const Dcl *new_name(Round *r, const Dcl *like, const Ty *type) {
    return dcl_add_fact(r->f->cx, like, type, r->sig, NULL, 0, NULL, (DclIso){.kind = DCL_ISO_NONE});
}

static void name_at(Round *r, const Dcl **at) {
    for (uint32_t i = 0; i < r->names.count; i++) if (r->names.items[i].from == *at) *at = r->names.items[i].to;
}

static void ref_at(Round *r, TtRef *ref) {
    if (r->sig) name_at(r, &ref->decl);
    subs_at(r, &ref->subs, false);
    conf_at(r, &ref->conf);
}

static void keypath_at(Round *r, const TtKeyPath **at) {
    OneCx *cx = r->f->cx;
    TtKeyPath *path = ONE_NEW(cx->arena, TtKeyPath);
    *path = **at;
    TtKeyPathPart *parts = ONE_NEW_N(cx->arena, TtKeyPathPart, path->part_count + 1);
    type_at(r, &path->root);
    type_at(r, &path->value);
    for (uint32_t i = 0; i < path->part_count; i++) {
        parts[i] = path->parts[i];
        ref_at(r, &parts[i].ref);
        type_at(r, &parts[i].type);
        confs_at(r, &parts[i].equatable, parts[i].arg_count);
        confs_at(r, &parts[i].hashable, parts[i].arg_count);
    }
    path->parts = parts;
    *at = path;
}

/* `each x`, whose operand the loop has made the placeholder of an element. */
static void value_at(Round *r, TtExpr *e) {
    uint32_t i = 0;
    while (i < r->values.count && r->values.items[i].outside->as.hole != e->as.unary->as.hole) i++;
    if (i == r->values.count) {
        const Dcl like = {.kind = DCL_PARAM, .flags = DCL_F_IMPLICIT | DCL_F_LET, .name = sv_from_cstr("each"),
                          .parent = r->owner, .loc = e->loc, .file = r->f->cx->file};
        *ONE_PUSH(r->f->cx->arena, &r->values) = (Value){e->as.unary, new_name(r, &like, e->ty)};
    }
    e->kind = TT_E_VAR;
    e->as.ref = (TtRef){.decl = r->values.items[i].inside};
}

static bool visit_expr(void *ctx, const TtExpr *node) {
    Round *r = ctx;
    TtExpr *e = (TtExpr *)(uintptr_t)node;
    if (r->failed) return false;
    type_at(r, &e->ty);
    switch (tt_expr_shape(e->kind)) {
    case TT_SH_LIT:
        conf_at(r, &e->as.lit.conf);
        ref_at(r, &e->as.lit.init);
        type_at(r, &e->as.lit.raw);
        break;
    case TT_SH_LIST:
        conf_at(r, &e->as.list.conf);
        ref_at(r, &e->as.list.init);
        break;
    case TT_SH_REF: ref_at(r, &e->as.ref); break;
    case TT_SH_CALL:
        ref_at(r, &e->as.call.callee);
        type_at(r, &e->as.call.func_type);
        type_at(r, &e->as.call.hop.to.actor);
        break;
    case TT_SH_LOAD: type_at(r, &e->as.load.hop.to.actor); break;
    case TT_SH_KEYPATH: keypath_at(r, &e->as.keypath); break;
    case TT_SH_CAST: type_at(r, &e->as.cast.to); break;
    case TT_SH_CONVERT: confs_at(r, &e->as.convert.confs, e->as.convert.conf_count); break;
    case TT_SH_BUILTIN: subs_at(r, &e->as.builtin.subs, true); break;
    case TT_SH_DEFAULT_ARG: subs_at(r, &e->as.default_arg.subs, false); break;
    case TT_SH_UNARY:
        if (e->kind != TT_E_PACK_EACH || e->as.unary->kind != TT_E_PLACEHOLDER) break;
        if (r->sig) value_at(r, e);
        return false;                                        /* the placeholder has the type outside */
    default: break;
    }
    return !r->failed;
}

static bool visit_stmt(void *ctx, const TtStmt *s) {
    Round *r = ctx;
    if (r->failed) return false;
    if (s->kind == TT_S_TYPE) return stop(r, ONE_WHY_TODO, "a type in a closure that uses an element of a parameter pack");
    if (s->kind == TT_S_DO) type_at(r, &((TtStmt *)(uintptr_t)s)->as.do_.thrown);
    return !r->failed;
}

static bool visit_pat(void *ctx, const TtPat *pat) {
    Round *r = ctx;
    TtPat *p = (TtPat *)(uintptr_t)pat;
    if (r->failed) return false;
    type_at(r, &p->ty);
    type_at(r, &p->cast);
    return !r->failed;
}

/* Everything of a closure but its statements. */
static bool visit_body(void *ctx, const TtBody *body) {
    Round *r = ctx;
    OneCx *cx = r->f->cx;
    TtBody *b = (TtBody *)(uintptr_t)body;
    if (r->failed) return false;
    if (b->decl) return stop(r, ONE_WHY_TODO, "a function in a closure that uses an element of a parameter pack");
    if (b->refused) return stop(r, ONE_WHY_UNSUPPORTED, "a part of a closure could not be built");
    type_at(r, &b->type);
    type_at(r, &b->iso.actor);
    const Dcl **params = ONE_NEW_N(cx->arena, const Dcl *, b->param_count + 1);
    for (uint32_t i = 0; i < b->param_count; i++) {
        const Ty *type = dcl_type(cx, b->params[i]), *to = mapped(r, type);
        params[i] = b->params[i];
        if (!r->sig || to == type || r->failed) continue;
        params[i] = new_name(r, b->params[i], to);
        *ONE_PUSH(cx->arena, &r->names) = (Renamed){b->params[i], params[i]};
    }
    b->params = params;
    TtCapture *captures = ONE_NEW_N(cx->arena, TtCapture, b->capture_count + 1);
    for (uint32_t i = 0; i < b->capture_count; i++) {
        captures[i] = b->captures[i];
        type_at(r, &captures[i].type);
        if (!r->sig) continue;
        name_at(r, &captures[i].var);
        name_at(r, &captures[i].inner);
    }
    b->captures = captures;
    if (r->sig) b->sig = r->sig;
    return !r->failed;
}

/* The values of its capture list are made outside. */
static void visit(Round *r, TtBody *b) {
    const TtVisit v = {.ctx = r, .expr = visit_expr, .stmt = visit_stmt, .pat = visit_pat, .body = visit_body};
    if (!visit_body(r, b)) return;
    for (uint32_t i = 0; i < b->stmt_count; i++) tt_walk_stmt(&v, b->stmts[i]);
}

/* ---- Captures ---- */

/* The variables that a body names itself, or that a closure in it captures. */
typedef struct Used { Round *r; ONE_VEC(const Dcl *) decls; } Used;

static bool is_used(const Used *u, const Dcl *d) {
    for (uint32_t i = 0; i < u->decls.count; i++) if (u->decls.items[i] == d) return true;
    return false;
}

static bool use_expr(void *ctx, const TtExpr *e) {
    Used *u = ctx;
    if (e->kind == TT_E_VAR && !is_used(u, e->as.ref.decl)) *ONE_PUSH(u->r->f->cx->arena, &u->decls) = e->as.ref.decl;
    return true;
}

static void set_captures(Round *r, TtBody *b, bool outermost);

static bool use_body(void *ctx, const TtBody *b) {
    Used *u = ctx;
    set_captures(u->r, (TtBody *)(uintptr_t)b, false);
    const TtVisit v = {.ctx = u, .expr = use_expr, .body = use_body};
    for (uint32_t i = 0; i < b->capture_count; i++) {
        const TtCapture *c = &b->captures[i];
        if (c->init) tt_walk_expr(&v, c->init);
        else if (c->var && !is_used(u, c->var)) *ONE_PUSH(u->r->f->cx->arena, &u->decls) = c->var;
    }
    return false;
}

/* The elements are captured now; a pack is only if it is still used as a whole. */
static void set_captures(Round *r, TtBody *b, bool outermost) {
    OneCx *cx = r->f->cx;
    Used used = {.r = r};
    const TtVisit v = {.ctx = &used, .expr = use_expr, .body = use_body};
    for (uint32_t i = 0; i < b->stmt_count; i++) tt_walk_stmt(&v, b->stmts[i]);
    TtCapture *list = ONE_NEW_N(cx->arena, TtCapture, b->capture_count + r->values.count + 1);
    uint32_t count = 0;
    for (uint32_t i = 0; i < b->capture_count; i++) {
        const TtCapture *c = &b->captures[i];
        const bool is_pack = c->kind == TT_CAP_VALUE && !c->init && (ty_is(c->type, TY_PACK_EXPANSION) || lw_has_expansion(c->type));
        if (!is_pack || is_used(&used, c->inner)) list[count++] = *c;
    }
    for (uint32_t i = 0; i < r->values.count; i++) {
        const Value *x = &r->values.items[i];
        if (!is_used(&used, x->inside)) continue;
        list[count++] = (TtCapture){.kind = TT_CAP_VALUE, .var = outermost ? NULL : x->inside, .inner = x->inside,
                                    .init = outermost ? (TtExpr *)(uintptr_t)x->outside : NULL,
                                    .type = dcl_type(cx, x->inside)};
    }
    b->captures = list;
    b->capture_count = count;
}

/* ---- The signature ---- */

static const Ty *root_of(const Ty *t) {
    while (ty_is(t, TY_ASSOC)) t = t->as.assoc.base;
    return t;
}

/* What the signature says about all elements of a pack holds for the opened one. If that mentions another pack, its element
 * of the same round becomes a parameter too. */
static bool make_sig(Round *r) {
    OneCx *cx = r->f->cx;
    const GenSig *sig = r->f->sig;
    TyMachine *env = ty_machine(sig);
    ONE_VEC(GenReq) reqs = {0};
    for (uint32_t i = 0; i < sig->req_count; i++) *ONE_PUSH(cx->arena, &reqs) = sig->reqs[i];
    r->naming = true;
    for (uint32_t e = 0; e < r->elements.count; e++) {
        const Ty *element = r->elements.items[e], *pack = element->as.pack_element.pack;
        for (uint32_t i = 0; i < sig->req_count; i++) {
            GenReq q = sig->reqs[i];
            if (q.kind == GEN_SAME_SHAPE || (root_of(q.subject) != pack && root_of(q.type) != pack)) continue;
            q.subject = mapped(r, ty_from_home(cx, element, q.subject, env));
            if (q.type) q.type = mapped(r, ty_from_home(cx, element, q.type, env));
            *ONE_PUSH(cx->arena, &reqs) = q;
        }
    }
    const uint32_t more = r->elements.count;
    uint32_t *counts = ONE_NEW_N(cx->arena, uint32_t, sig->depth_count + 1);
    for (uint32_t i = 0; i < sig->depth_count; i++) counts[i] = sig->depth_counts[i];
    counts[sig->depth_count] = more;
    GenParam *params = ONE_NEW_N(cx->arena, GenParam, sig->param_count + more);
    for (uint32_t i = 0; i < sig->param_count; i++) params[i] = sig->params[i];
    for (uint32_t i = 0; i < more; i++) {
        const Ty *pack = r->elements.items[i]->as.pack_element.pack;
        const uint32_t at = ty_param_index(sig, pack->as.param.depth, pack->as.param.index);
        if (at == UINT32_MAX) return stop(r, ONE_WHY_BUG, "an element of a parameter pack that is not in scope");
        params[sig->param_count + i] = sig->params[at];
        params[sig->param_count + i].is_pack = false;
    }
    if (r->failed) return false;
    r->sig = ty_sig(cx, counts, sig->depth_count + 1, params, reqs.items, reqs.count);
    return r->sig || stop(r, ONE_WHY_UNKNOWN, "the signature of a closure that uses an element of a parameter pack");
}

/* The parameters of the function around stay what they are; the new ones are the elements of this round. */
static const Substs *arguments(Round *r) {
    OneCx *cx = r->f->cx;
    const Substs *same = ty_substs_identity(cx, r->f->sig);
    const uint32_t count = r->f->sig->param_count;
    if (!same) return NULL;
    const Ty **types = ONE_NEW_N(cx->arena, const Ty *, r->sig->param_count);
    for (uint32_t i = 0; i < r->sig->param_count; i++) types[i] = i < count ? same->types[i] : r->elements.items[i - count];
    return ty_substs(cx, r->sig, types, r->f->sig);
}

static bool has_packs(const GenSig *sig) {
    for (uint32_t i = 0; sig && i < sig->param_count; i++) if (sig->params[i].is_pack) return true;
    return false;
}

const TtBody *lw_closure_in_round(LwFn *f, const TtBody *c, const Substs **subs) {
    *subs = NULL;
    if (!has_packs(f->sig) || c->decl || c->refused) return c;
    Round r = {.map = {.leaf = replaced, .mask = TY_HAS_PACK_ELEMENT}, .f = f, .depth = f->sig->depth_count};
    if (c->sig && c->sig->depth_count > r.depth) {
        stop(&r, ONE_WHY_TODO, "a closure that uses an element of a parameter pack, on more than one way");
        return NULL;
    }
    TtBody *body = ONE_NEW(f->cx->arena, TtBody);
    *body = *c;
    visit(&r, body);
    if (r.failed) return NULL;
    if (!r.elements.count) return c;
    for (const TtBody *b = c; b && !r.owner; b = b->outer) r.owner = b->decl;
    if (!r.owner) r.owner = dcl_this_module(f->cx);
    if (!make_sig(&r)) return NULL;
    *subs = arguments(&r);
    if (!*subs) stop(&r, ONE_WHY_UNKNOWN, "the generic arguments of a closure that uses an element of a parameter pack");
    if (!r.failed) visit(&r, body);
    if (r.failed) return NULL;
    set_captures(&r, body, true);
    TtBody *written = (TtBody *)(uintptr_t)c;
    written->sig = r.sig;                                    /* says that the tree is changed, see above */
    return body;
}
