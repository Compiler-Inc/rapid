/*
 * tb_hop.c: where a call or a read runs, and what may happen on the way. The checker decides whether a hop is needed;
 * here it gets the value of the actor.
 *
 * The actor is an expression that the call uses too (its self or an argument). It must be evaluated once: a LET around
 * the call holds it, unless repeating it can neither do anything nor give something else.
 */
#include "tb.h"

/* A `let`, a parameter that is a value, or something a LET holds already. */
static bool is_repeatable(const TtExpr *e) {
    switch (e->kind) {
        case TT_E_PLACEHOLDER: return !e->lvalue;
        case TT_E_VAR: return !e->lvalue && !e->as.ref.base;
        case TT_E_CURRENT_ISO: return true;
        case TT_E_CONVERT:
            return (e->as.convert.how == TT_C_UPCAST || e->as.convert.how == TT_C_WRAP ||
                    e->as.convert.how == TT_C_ERASE) && is_repeatable(e->as.convert.expr);
        default: return false;
    }
}

static TtExpr *repeat(TbFn *f, const TtExpr *e) {
    TtExpr *copy = tt_expr(f->cx, e->kind, e->ty, e->loc);
    *copy = *e;
    if (e->kind == TT_E_CONVERT) copy->as.convert.expr = repeat(f, e->as.convert.expr);
    return copy;
}

/* The actor of one use, taken from the slot where the use holds it. */
typedef struct Actor {
    TtExpr *value;          /* for TtHop.actor */
    TtExpr *let, *inner;    /* the LETs that go around the use, the body of the inner one still open; NULL: none is needed */
} Actor;

/* What stands in the slot is evaluated here, and the slot gets its value. */
static void hold_in_let(TbFn *f, TtExpr **slot, Actor *a) {
    TtExpr *e = *slot, *let = tt_expr(f->cx, TT_E_LET, NULL, e->loc);
    if (is_repeatable(e)) return;
    let->as.open.value = e;
    let->as.open.hole = tt_new_hole(f->cx);
    *slot = tt_expr(f->cx, TT_E_PLACEHOLDER, e->ty, e->loc);
    (*slot)->as.hole = let->as.open.hole;
    if (a->inner) a->inner->as.open.body = let;
    else a->let = let;
    a->inner = let;
}

static TtExpr *close_let(Actor a, TtExpr *use) {
    if (!a.let) return use;
    a.inner->as.open.body = use;
    for (TtExpr *let = a.let;; let = let->as.open.body) {
        let->ty = use->ty;
        if (let == a.inner) return a.let;
    }
}

static TtRef *ref_of(TtExpr *e) {
    switch (e->kind) {
        case TT_E_VAR:
        case TT_E_MEMBER: return &e->as.ref;
        case TT_E_CALL:
        case TT_E_SUBSCRIPT: return &e->as.call.callee;
        default: return NULL;
    }
}

/* Something that a call evaluates before its actor. A variable that is lent does nothing yet. */
static bool hold_before(TbFn *f, TtExpr **slot, Actor *a) {
    const TtExpr *e = *slot;
    if (e->kind == TT_E_INOUT) {
        const TtExpr *place = e->as.unary;
        if (place->kind == TT_E_VAR && !place->as.ref.base) return true;
    } else if (!e->lvalue && e->kind != TT_E_CLOSURE && !(ty_is(e->ty, TY_FUNC) && !e->ty->as.func.escaping)) {
        hold_in_let(f, slot, a);
        return true;
    }
    return tb_refuse(f, UNSUPPORTED, ISOLATION, e->loc, "the actor of a call is evaluated after a place or a closure");
}

/* The argument for the isolated parameter. Pulling it out of the call must not change the order of evaluation: what comes
 * before it is pulled out as well, unless it can be repeated. */
static TtExpr **isolated_argument(TbFn *f, TtExpr *call, uint32_t param, Actor *a) {
    const TtCall *c = &call->as.call;
    if (param < c->arg_count && c->args[param].kind == TT_ARG_VALUE) {
        TtArg *arg = (TtArg *)(uintptr_t)&c->args[param];   /* built by us a moment ago */
        if (is_repeatable(arg->expr)) return &arg->expr;
        if (c->callee.base && !hold_before(f, &call->as.call.callee.base, a)) return NULL;
        if (c->value && !hold_before(f, &call->as.call.value, a)) return NULL;
        for (uint32_t i = 0; i < c->arg_count; ++i) {
            uint32_t at = c->order ? c->order[i] : i;
            if (at == param) return &arg->expr;
            TtArg *before = (TtArg *)(uintptr_t)&c->args[at];
            if (before->kind == TT_ARG_PACK) break;
            const bool is_list = before->kind == TT_ARG_VARIADIC;                         /* its parts are the arguments */
            TtExpr **slots = is_list ? (TtExpr **)(uintptr_t)before->expr->as.list.items : &before->expr;
            for (uint32_t j = 0, n = is_list ? before->expr->as.list.count : 1; j < n; ++j)
                if (!hold_before(f, &slots[j], a)) return NULL;
        }
    }
    tb_refuse(f, UNSUPPORTED, ISOLATION, call->loc, "the actor of a call is an argument that is evaluated after a pack");
    return NULL;
}

static bool ask(TbFn *f, const AstExpr *use, TqHop *hop) {
    *hop = (TqHop){0};
    while (use && tb_is_self_member(tb_core(use))) use = tb_core(use)->as.member.base;     /* read where x is */
    if (use && tb_core(use)->kind == EXPR_CAST) return true;     /* `x as T` is a value, and x was read where it stands */
    if (!use || f->tq->hop(f->tq->ctx, use, hop)) {
        if (!hop->needed || hop->to.kind != DCL_ISO_UNKNOWN) return true;
    }
    tb_refuse(f, UNKNOWN, ISOLATION, use->loc, "it is not decided where a call or a read runs: %s",
              f->tq->why(f->tq->ctx));
    return false;
}

/* Fills *hop for `use`, whose self or argument may be replaced by a placeholder. */
static bool fill_hop(TbFn *f, const TqHop *asked, TtExpr *use, TtHop *hop, Actor *actor) {
    *actor = (Actor){0};
    hop->needed = asked->needed;
    if (!asked->needed) return true;
    hop->to = asked->to;
    if (asked->to.kind != DCL_ISO_SELF && asked->to.kind != DCL_ISO_PARAM) return true;
    TtExpr **slot = NULL;
    if (asked->to.kind == DCL_ISO_PARAM) {
        bool has_args = use->kind == TT_E_CALL || use->kind == TT_E_SUBSCRIPT;
        slot = has_args ? isolated_argument(f, use, asked->to.param, actor) : NULL;
        if (has_args && !slot) return false;
    } else {
        TtRef *ref = ref_of(use);
        slot = ref && ref->base ? &ref->base : NULL;
    }
    if (!slot || (*slot)->lvalue) {
        return tb_refuse(f, BUG, ISOLATION, use->loc, "a use on another actor does not say which one");
    }
    hold_in_let(f, slot, actor);
    hop->actor = actor->value = repeat(f, *slot);
    return true;
}

/* Is the getter behind this place itself async? The answer of the checker also covers hops. */
static bool is_async_read(TbFn *f, TtExpr *place, const TqHop *hop) {
    if (!hop->suspends) return false;
    if (!hop->needed) return true;
    const TtRef *ref = ref_of(place);
    if (!ref || !ref->decl || (ref->decl->kind != DCL_VAR && ref->decl->kind != DCL_SUBSCRIPT)) return false;
    const Dcl *getter = dcl_accessor(f->cx, ref->decl, DCL_GET);
    return getter && (getter->flags & DCL_F_ASYNC);
}

TtExpr *tb_load(TbFn *f, const AstExpr *ast, TtExpr *place) {
    if (!place) return NULL;
    bool is_storage = place->kind == TT_E_VAR || place->kind == TT_E_MEMBER || place->kind == TT_E_SUBSCRIPT;
    if (!place->lvalue && !is_storage) return place;
    TqHop asked;
    if (!ask(f, is_storage ? ast : NULL, &asked)) return NULL;
    if (!place->lvalue && !asked.needed && !asked.suspends && !asked.can_throw) return place;
    TtExpr *load = tt_expr(f->cx, TT_E_LOAD, place->ty, place->loc);
    Actor actor;
    if (!fill_hop(f, &asked, place, &load->as.load.hop, &actor)) return NULL;
    load->as.load.place = place;
    load->as.load.can_throw = asked.can_throw;
    load->as.load.is_async = is_async_read(f, place, &asked);
    return close_let(actor, load);
}

TtExpr *tb_border(TbFn *f, const AstExpr *ast, TtExpr *place) {
    if (!place || (place->kind != TT_E_VAR && place->kind != TT_E_MEMBER && place->kind != TT_E_SUBSCRIPT)) return place;
    TqHop asked;
    if (!ask(f, ast, &asked)) return NULL;
    return asked.needed || asked.suspends || asked.can_throw ? tb_load(f, ast, place) : place;
}

TtExpr *tb_hop_call(TbFn *f, const AstExpr *use, TtExpr *call) {
    if (!call) return NULL;
    TqHop asked;
    Actor actor;
    if (!ask(f, use, &asked) || !fill_hop(f, &asked, call, &call->as.call.hop, &actor)) return NULL;
    return close_let(actor, call);
}
