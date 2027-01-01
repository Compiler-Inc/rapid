/* race_tree.c: data races that a function body shows before it is lowered: what @Sendable closures and local functions
 * take with them. See race.h. */
#include "race.h"

#include "ir_pass.h"
#include "tt_priv.h"

typedef enum Role { USED = 0, PASSED, ASSIGNED } Role;       /* what an expression is to the one around it */
typedef struct Placed { const TtExpr *expr; Role role; SrcLoc loc; } Placed;

/* Bodies in bodies are numbered from 1 by how deep they are. */
typedef struct Level {
    const TtBody *body;
    uint32_t shared;               /* the innermost body around, or this one, that several may run at a time; 0: none */
    bool is_excused;               /* a closure given to a function from before concurrency */
    bool in_excused;               /* that, or a closure in such a one, without a function between */
} Level;

typedef struct Walk {
    OneCx *cx;
    ONE_VEC(Level) levels;         /* from the outermost body to the one that is being walked */
    IrMap depth_of;                /* a variable or a function of a body -> the number of that body */
    IrMap told;                    /* functions of a body that are reported already */
    const TtExpr *last;            /* the reference reported last: reading and writing is one mention */
    const TtExpr *child;           /* the closure of an `async let` */
    const TtBody *running;         /* its body */
    IrMap children;                /* the bodies of every `async let`: one task runs each, once */
    const TtBody *body;            /* the one that is being walked */
    IrMap ids;                     /* a `let` that is a function, without a type of its own -> `inits` */
    ONE_VEC(const TtExpr *) inits;
    ONE_VEC(Placed) placed;        /* arguments and right sides that were announced and not reached yet, the next one last */
    const TtExpr *to_async;        /* a function that becomes an async one right away */
    IrMap excused;                 /* bodies of closures, and conversions, given to a function from before concurrency */
    const TtExpr *converted;       /* what a conversion of its elements or of its content applies to */
    bool ok;
} Walk;

/* ---- Where a closure uses a variable first ---- */

typedef struct Find {
    const Dcl *a, *b;              /* the variable, and its name inside */
    SrcLoc loc;                    /* line 0: not yet */
} Find;

static bool find_expr(void *ctx, const TtExpr *e) {
    Find *f = ctx;
    if (f->loc.line) return false;
    if (e->kind == TT_E_VAR && e->as.ref.decl && (e->as.ref.decl == f->a || e->as.ref.decl == f->b) && e->loc.line) f->loc = e->loc;
    return true;
}

SrcLoc race_first_use(const TtBody *body, const TtCapture *c) {
    Find f = {.a = c->var, .b = c->inner};
    const TtVisit v = {.ctx = &f, .expr = find_expr};
    for (uint32_t i = 0; i < body->stmt_count && !f.loc.line; i++) tt_walk_stmt(&v, body->stmts[i]);
    return f.loc.line ? f.loc : body->loc;
}

/* ---- Functions as values ---- */

/* The value behind changes that are not of its own. */
static const TtExpr *source_of(const Walk *w, const TtExpr *e) {
    for (;;) {
        if (e->kind == TT_E_PLACEHOLDER) {
            if (!w->converted) return e;
            e = w->converted;
        } else if (e->kind == TT_E_CONVERT) e = e->as.convert.expr;
        else if (e->kind == TT_E_LOAD) e = e->as.load.place;
        else return e;
    }
}

static bool is_sendable_let(const Walk *w, const Dcl *var);

/* `@Sendable func g()` in a body. */
static bool is_sendable_function(const Walk *w, const Dcl *d) {
    const Ty *t = dcl_type(w->cx, d);
    return ty_is(t, TY_FUNC) && t->as.func.sendable;
}

/* A function with a name is Sendable if what it is bound to is; a local one only if it says so. The type of a `let`
 * without a type of its own is that of the function too, but the checker does not say @Sendable there. */
static DclSendable value_function(const Walk *w, const TtExpr *e) {
    const DclSendable yes = {TY_YES, NULL}, no = {TY_NO, e->ty};
    for (e = source_of(w, e); e->kind == TT_E_OPT_BIND || e->kind == TT_E_FORCE;) e = source_of(w, e->as.unary);   /* `a.f?` */
    if (e->kind == TT_E_TERNARY) {
        const DclSendable first = value_function(w, e->as.ternary.yes);
        return first.answer == TY_YES ? value_function(w, e->as.ternary.no) : first;
    }
    if (ty_is(e->ty, TY_FUNC) && (e->ty->as.func.sendable || e->ty->as.func.iso == TY_ISO_GLOBAL_ACTOR)) return yes;
    const Dcl *d = e->kind == TT_E_FUNC || e->kind == TT_E_VAR ? e->as.ref.decl : NULL;
    if (e->kind == TT_E_VAR) return is_sendable_let(w, d) ? yes : no;
    if (e->kind != TT_E_FUNC || !d || dcl_is_local(d)) return no;
    const TtExpr *base = e->as.ref.base;
    if (!base || ty_is(base->ty, TY_METATYPE) || dcl_isolation(w->cx, d).kind == DCL_ISO_GLOBAL_ACTOR) return yes;
    if (dcl_isolation(w->cx, d).kind == DCL_ISO_SELF && !(d->flags & DCL_F_ASYNC)) return no;
    return dcl_sendable(w->cx, base->ty, w->body ? w->body->sig : NULL);
}

static bool is_sendable_let(const Walk *w, const Dcl *var) {
    const uint32_t id = var ? id_map_get(&w->ids, var) : ID_MAP_NONE;
    return id != ID_MAP_NONE && value_function(w, w->inits.items[id]).answer == TY_YES;
}

/* `let f = g`, for later. */
static void note_let(Walk *w, const TtPat *pat, const TtExpr *init) {
    if (!pat || pat->kind != TT_P_VAR || !init || !ty_is(init->ty, TY_FUNC) || init->ty->as.func.sendable) return;
    const Dcl *d = pat->decl;
    if (!d || !(d->flags & DCL_F_LET) || !d->ast || d->ast->as.var_decl.bindings[d->sub].type) return;
    id_map_put(&w->ids, d, w->inits.count);
    *ONE_PUSH(w->ids.arena, &w->inits) = init;
}

/* ---- Captures ---- */

/* An argument of a function from before concurrency (dcl_predates_concurrency): only a warning. Not so for one in a
 * collection or behind `as`, nor for an autoclosure (measured). */
static void excuse(Walk *w, const TtExpr *arg) {
    if (!arg || (arg->kind == TT_E_CONVERT && arg->as.convert.is_explicit)) return;
    id_map_put(&w->excused, arg, 1);
    if (arg->kind == TT_E_CONVERT) excuse(w, arg->as.convert.expr);
    if (arg->kind == TT_E_TERNARY) { excuse(w, arg->as.ternary.yes); excuse(w, arg->as.ternary.no); }
    if (arg->kind == TT_E_CLOSURE && !arg->as.closure->autoclosure) id_map_put(&w->excused, arg->as.closure, 1);
}

static bool is_excused(const Walk *w, const void *e) { return id_map_get(&w->excused, e) != ID_MAP_NONE; }

/* Whoever names a variable or function stands in the closure itself; for what a closure takes along those around count too. */
static bool mention_is_excused(const Walk *w) { return w->levels.count && w->levels.items[w->levels.count - 1].is_excused; }
static bool in_excused(const Walk *w, const TtBody *body) {
    return is_excused(w, body) || (!body->decl && w->levels.count && w->levels.items[w->levels.count - 1].in_excused);
}

/* The capture of the body around that holds the same variable; NULL if that body, or none, declares it. */
static const TtCapture *same_outside(const TtBody *around, const TtCapture *c) {
    for (uint32_t i = 0; i < around->capture_count; i++) {
        const TtCapture *o = &around->captures[i];
        if (c->var && (o->inner == c->var || o->var == c->var)) return o;
    }
    return NULL;
}

/* Does one of the bodies around take the variable along although several may run it at a time? That of an `async let` is
 * @Sendable too, but only one task runs it. */
static bool is_shared_outside(const Walk *w, const TtBody *body, const TtCapture *c) {
    for (const TtBody *around = body->outer; around; around = around->outer) {
        c = same_outside(around, c);
        if (!c) return false;
        if (id_map_get(&w->children, around) != ID_MAP_NONE) continue;
        if (ty_is(around->type, TY_FUNC) && around->type->as.func.sendable) return around->iso.kind != DCL_ISO_GLOBAL_ACTOR;
    }
    return false;
}

/* Several may run a @Sendable body at a time, so everything it takes along has to be fit for that. A body of a global
 * actor runs on that actor only: what goes there is the matter of ir_region.h. */
static void check_captures(Walk *w, const TtBody *body) {
    if (!race_counts(w->cx, RACE_non_sendable_capture) || in_excused(w, body)) return;
    if (!ty_is(body->type, TY_FUNC) || body->iso.kind == DCL_ISO_GLOBAL_ACTOR) return;
    const bool is_sendable = body->type->as.func.sendable;
    const RaceId id = !is_sendable ? RACE_non_sendable_isolated_capture
                    : body->autoclosure ? RACE_implicit_non_sendable_capture : RACE_non_sendable_capture;
    for (uint32_t i = 0; i < body->capture_count; i++) {
        const TtCapture *c = &body->captures[i];
        if (c->kind == TT_CAP_METATYPE || c->is_actor || (c->var && dcl_is_unsafe(c->var))) continue;
        if (!is_sendable && (body->autoclosure || !is_shared_outside(w, body, c))) continue;
        if (is_sendable && c->kind == TT_CAP_ADDRESS && c->var && c->var->kind == DCL_PARAM)
            w->ok = race_error(w->cx, ONE_TREE, RACE_concurrent_access_of_inout_param, race_first_use(body, c)) && w->ok;
        const DclSendable s = is_sendable_let(w, c->var) ? (DclSendable){TY_YES, NULL} : dcl_sendable(w->cx, c->type, body->sig);
        if (s.answer != TY_YES) w->ok = race_type(w->cx, ONE_TREE, id, race_first_use(body, c), s) && w->ok;
    }
}

/* A closure or function that several may run at a time, wherever that is. One of a global actor runs on that actor only,
 * and one that is only given away (`sending`) runs once: both are the matter of ir_region.h. */
static bool is_shared(const TtBody *body) {
    return ty_is(body->type, TY_FUNC) && body->type->as.func.sendable && body->iso.kind != DCL_ISO_GLOBAL_ACTOR;
}

/* The number of the body that declares `d`, if one that several may run is between that one and here. */
static uint32_t shared_from(const Walk *w, const Dcl *d) {
    const uint32_t from = d ? id_map_get(&w->depth_of, d) : ID_MAP_NONE;
    return from != ID_MAP_NONE && w->levels.count && w->levels.items[w->levels.count - 1].shared > from ? from : 0;
}

/* Every mention of a variable that may change, by code that may run while others use it (measured: reading counts, and so
 * does a variable that nobody changes any more). */
static void check_variable(Walk *w, const TtExpr *e) {
    const Dcl *d = e->as.ref.decl;
    if (!race_counts(w->cx, RACE_concurrent_access_of_local_capture) || mention_is_excused(w) || !shared_from(w, d)) return;
    /* In code of a global actor the variable goes to that actor: ir_region.c says whether it may (measured). */
    if (w->body && w->body->iso.kind == DCL_ISO_GLOBAL_ACTOR) return;
    DclStorage s;
    if ((d->flags & DCL_F_LET) || dcl_is_unsafe(d)) return;
    if (d->kind == DCL_VAR && dcl_storage(w->cx, d, &s) && !s.settable) return;  /* only computed; what can be set counts (measured) */
    if (w->last && w->last->as.ref.decl == d && w->last->loc.line == e->loc.line && w->last->loc.col == e->loc.col) return;
    w->last = e;
    w->ok = race_error(w->cx, ONE_TREE, RACE_concurrent_access_of_local_capture, e->loc) && w->ok;
}

/* A local function that is not marked @Sendable counts as a value that is not, whatever it takes with it. */
static void check_function(Walk *w, const TtExpr *e) {
    const Dcl *d = e->as.ref.decl;
    const uint32_t from = d ? shared_from(w, d) : 0;
    if (!from || !race_counts(w->cx, RACE_non_sendable_capture) || mention_is_excused(w) || is_sendable_function(w, d)) return;
    if (id_map_get(&w->told, d) == ID_MAP_NONE) {
        id_map_put(&w->told, d, 1);
        w->ok = race_error(w->cx, ONE_TREE, RACE_local_function_executed_concurrently, d->loc) && w->ok;
    }
    bool is_inside = false, said[3] = {false, false, false};
    static const RaceId ids[3] = {RACE_non_sendable_capture, RACE_implicit_non_sendable_capture, RACE_non_sendable_isolated_capture};
    for (uint32_t i = from; i < w->levels.count; i++) {
        const TtBody *body = w->levels.items[i].body;
        const bool shared = w->levels.items[i].shared == i + 1;
        const uint32_t which = shared ? body->autoclosure : 2;
        if (shared || (is_inside && !body->autoclosure)) {
            if (!said[which]) w->ok = race_error(w->cx, ONE_TREE, ids[which], e->loc) && w->ok;
            said[which] = true;
        }
        is_inside |= shared;
    }
}

/* ---- Conversions of functions ---- */

static bool same_actor(const TyFunc *f, const DclIso *iso) {
    return iso->kind == DCL_ISO_GLOBAL_ACTOR && iso->actor == f->global_actor;
}

/* Whoever calls the new function runs elsewhere than the old one: what goes in and comes out changes hands. */
static void check_exchange(Walk *w, const TyFunc *from, const TtExpr *source) {
    const GenSig *sig = w->body ? w->body->sig : NULL;
    for (uint32_t i = 0; i < from->param_count; i++) {
        if (from->params[i].sending) continue;
        const DclSendable s = dcl_sendable(w->cx, from->params[i].type, sig);
        if (s.answer == TY_YES) continue;
        w->ok = race_type(w->cx, ONE_TREE, RACE_invalid_function_conversion_with_non_sendable, source->loc, s) && w->ok;
        return;
    }
    if (from->sending_result) return;
    const DclSendable s = dcl_sendable(w->cx, from->result, sig);
    if (s.answer != TY_YES)
        w->ok = race_type(w->cx, ONE_TREE, RACE_invalid_function_conversion_with_non_sendable, source->loc, s) && w->ok;
}

static bool is_keypath_closure(const TtExpr *e) {
    if (e->kind == TT_E_TERNARY) return is_keypath_closure(e->as.ternary.yes) && is_keypath_closure(e->as.ternary.no);
    if (e->kind == TT_E_CONVERT) return is_keypath_closure(e->as.convert.expr);
    return e->kind == TT_E_CLOSURE && e->as.closure->autoclosure && e->as.closure->capture_count == 1 &&
           e->as.closure->captures[0].init && e->as.closure->captures[0].init->kind == TT_E_KEYPATH;
}

static bool has_sending_mismatch(const TyFunc *from, const TyFunc *to) {
    if (!from->sending_result && to->sending_result) return true;
    const bool apart = to->param_count == 1 && from->param_count != 1 && ty_is(to->params[0].type, TY_TUPLE);
    if (!apart && from->param_count != to->param_count) return false;
    for (uint32_t i = 0; i < from->param_count; i++) {
        if (from->params[i].sending && !to->params[apart ? 0 : i].sending) return true;
    }
    return false;
}

static void check_conversion(Walk *w, const TtExpr *e, Role role, SrcLoc assigned) {
    const TtExpr *source = source_of(w, e->as.convert.expr);
    if (!ty_is(e->as.convert.expr->ty, TY_FUNC) || !ty_is(e->ty, TY_FUNC)) return;
    const TyFunc *from = &e->as.convert.expr->ty->as.func, *to = &e->ty->as.func;
    if (!is_keypath_closure(source) && has_sending_mismatch(from, to)) {
        w->ok = race_error(w->cx, ONE_TREE, RACE_sending_function_wrong_sending, source->loc) && w->ok;
    }
    if (source->kind == TT_E_CLOSURE) return;
    if (from->iso == TY_ISO_GLOBAL_ACTOR) {
        if (to->iso == TY_ISO_GLOBAL_ACTOR && to->global_actor != from->global_actor) {
            w->ok = race_error(w->cx, ONE_TREE, RACE_cannot_convert_global_actor_contextual, source->loc) && w->ok;
            return;
        }
        if (to->iso == TY_ISO_NONE || to->iso == TY_ISO_CALLER) {
            const Ty *actor = role == PASSED ? e->as.convert.argument_actor : NULL;
            if (to->async) check_exchange(w, from, source);
            else if (!e->as.convert.preserves_actor && (!actor || actor != from->global_actor) && (to->sendable || !w->body || !same_actor(from, &w->body->iso)))
                w->ok = race_error(w->cx, ONE_TREE, RACE_converting_func_loses_global_actor, source->loc) && w->ok;
            return;
        }
    }
    if (!to->sendable || from->sendable || is_excused(w, e)) return;
    const DclSendable s = value_function(w, source);
    if (s.answer == TY_YES) return;
    const bool is_param = source->kind == TT_E_VAR && source->as.ref.decl && source->as.ref.decl->kind == DCL_PARAM;
    const RaceId id = !is_param ? RACE_converting_noattrfunc_to_type : role == PASSED ? RACE_passing_noattrfunc_to_attrfunc
                    : role == ASSIGNED ? RACE_assigning_noattrfunc_to_attrfunc : RACE_general_noattrfunc_to_attr;
    const SrcLoc loc = is_param && role == ASSIGNED ? assigned : source->loc;
    if (s.answer == TY_NO) w->ok = race_error(w->cx, ONE_TREE, id, loc) && w->ok;
    else w->ok = race_type(w->cx, ONE_TREE, id, loc, s) && w->ok;
}

/* The actor that the code runs on, by its name. */
static bool is_own_actor(const TtBody *body, const TtExpr *e) {
    while (e->kind == TT_E_CONVERT || e->kind == TT_E_LOAD) e = e->kind == TT_E_CONVERT ? e->as.convert.expr : e->as.load.place;
    const Dcl *d = e->kind == TT_E_VAR ? e->as.ref.decl : NULL;
    if (!body || !d || d->kind != DCL_PARAM) return false;
    return (body->iso.kind == DCL_ISO_SELF && d->sub == UINT32_MAX) || (body->iso.kind == DCL_ISO_PARAM && d->sub == body->iso.param);
}

/* `a.f` without a call, where f belongs to the actor a and this code does not. An async function finds its way itself. */
static void check_partial(Walk *w, const TtExpr *e, bool becomes_async) {
    const Dcl *d = e->as.ref.decl;
    const TtExpr *base = e->as.ref.base;
    if (!d || !base || (d->flags & DCL_F_ASYNC) || becomes_async || ty_is(base->ty, TY_METATYPE)) return;
    if (dcl_isolation(w->cx, d).kind != DCL_ISO_SELF) return;
    if (is_own_actor(w->body, base)) return;
    w->ok = race_error(w->cx, ONE_TREE, RACE_actor_isolated_partial_apply, e->loc) && w->ok;
}

/* An init outside of the actor that a property of its object belongs to uses that property like any other, since nobody else
 * has the object yet; but then the value goes from one to the other (measured: for reading too, and not in a deinit). */
static void check_init_state(Walk *w, const TtExpr *e) {
    const Dcl *d = e->as.ref.decl, *init = w->body ? w->body->decl : NULL;
    const TtExpr *base = e->as.ref.base;
    if (!d || !base || !e->as.ref.direct_storage || !init || init->kind != DCL_INIT || !race_counts(w->cx, RACE_actor_isolated_non_self_reference)) return;
    while (base->kind == TT_E_CONVERT || base->kind == TT_E_LOAD) base = base->kind == TT_E_CONVERT ? base->as.convert.expr : base->as.load.place;
    if (base->kind != TT_E_VAR || !base->as.ref.decl || base->as.ref.decl->kind != DCL_PARAM || base->as.ref.decl->sub != UINT32_MAX) return;
    const DclIso iso = dcl_isolation(w->cx, d);
    if (iso.kind != DCL_ISO_GLOBAL_ACTOR || tt_iso_same(iso, w->body->iso)) return;
    if (w->last && w->last->as.ref.decl == d && w->last->loc.line == e->loc.line && w->last->loc.col == e->loc.col) return;
    const DclSendable s = dcl_sendable(w->cx, e->ty, w->body->sig);
    if (s.answer == TY_YES) return;
    w->last = e;
    const SrcLoc at = e->loc;
    if (s.answer == TY_NO) w->ok = race_error(w->cx, ONE_TREE, RACE_actor_isolated_non_self_reference, at) && w->ok;
    else w->ok = race_type(w->cx, ONE_TREE, RACE_actor_isolated_non_self_reference, at, s) && w->ok;
}

static void announce(Walk *w, const TtExpr *e, Role role, SrcLoc loc) {
    if (e && e->kind == TT_E_CONVERT) *ONE_PUSH(w->ids.arena, &w->placed) = (Placed){e, role, loc};
}

static bool visit_expr(void *ctx, const TtExpr *e) {
    Walk *w = ctx;
    switch (e->kind) {
    case TT_E_CALL: case TT_E_CASE: case TT_E_SUBSCRIPT:
        if (e->kind == TT_E_CALL) check_function(w, e);
        /* What is called right away is given to nobody, whatever type it gets for that. */
        for (const TtExpr *f = e->kind == TT_E_CALL ? e->as.call.value : NULL; f && f->kind == TT_E_CONVERT; f = f->as.convert.expr)
            id_map_put(&w->excused, f, 1);
        for (uint32_t i = 0; i < e->as.call.arg_count && dcl_predates_concurrency(w->cx, e->as.call.callee.decl); i++)
            if (e->as.call.args[i].kind == TT_ARG_VALUE) excuse(w, e->as.call.args[i].expr);
        for (uint32_t i = e->as.call.arg_count; i > 0; i--)
            if (e->as.call.args[i - 1].kind == TT_ARG_VALUE) announce(w, e->as.call.args[i - 1].expr, PASSED, e->loc);
        break;
    case TT_E_ASSIGN: announce(w, e->as.binary.rhs, ASSIGNED, e->loc); break;
    case TT_E_VAR: check_variable(w, e); break;
    case TT_E_MEMBER: check_init_state(w, e); break;
    case TT_E_FUNC:
        check_partial(w, e, w->to_async == e);
        check_function(w, e);
        break;
    case TT_E_CONVERT: {
        Placed at = {e, USED, e->loc};
        for (uint32_t i = w->placed.count; i > 0; i--) {
            if (w->placed.items[i - 1].expr != e) continue;
            at = w->placed.items[i - 1];
            w->placed.count = i - 1;
            break;
        }
        if (e->as.convert.how == TT_C_FUNC) {
            if (ty_is(e->ty, TY_FUNC) && e->ty->as.func.async) w->to_async = source_of(w, e);
            check_conversion(w, e, at.role, at.loc);
        } else if (e->as.convert.inner) w->converted = source_of(w, e->as.convert.expr);
        break;
    }
    default: break;
    }
    return true;
}

/* ---- The walk ---- */

static void leave_body(void *ctx, const TtBody *body) {
    Walk *w = ctx;
    w->body = body->outer;
    w->levels.count--;
}

typedef struct Mentions { const Dcl *var; uint32_t all, read; } Mentions;

static bool count_mention(void *ctx, const TtExpr *e) {
    Mentions *m = ctx;
    const TtExpr *place = e->kind == TT_E_LOAD ? e->as.load.place : NULL;
    if (place && place->kind == TT_E_VAR && place->as.ref.decl == m->var) m->read++;
    if (e->kind == TT_E_VAR && e->lvalue && e->as.ref.decl == m->var) m->all++;
    return true;
}

bool race_is_kept(const TtBody *body, const Dcl *var) {
    for (; body; body = body->outer) {
        for (uint32_t i = 0; i < body->capture_count; i++) {
            const TtCapture *c = &body->captures[i];
            if (!c->init || c->inner != var || c->kind != TT_CAP_WEAK) continue;
            Mentions m = {.var = var};
            const TtVisit v = {.ctx = &m, .expr = count_mention};
            for (uint32_t s = 0; s < body->stmt_count; s++) tt_walk_stmt(&v, body->stmts[s]);
            return m.all == m.read;
        }
    }
    return false;
}

/* Functions of a body may be used in front of where they are written. */
static bool note_function(void *ctx, const TtStmt *s) {
    Walk *w = ctx;
    const Dcl *func = s->kind == TT_S_FUNC ? s->as.func->decl : NULL;
    if (func && func->kind == DCL_ACCESSOR && func->parent && func->parent->kind == DCL_VAR) id_map_put(&w->depth_of, func->parent, w->levels.count);
    if (s->kind == TT_S_FUNC && s->as.func->decl) id_map_put(&w->depth_of, s->as.func->decl, w->levels.count);
    return true;
}

static bool stay_out(void *ctx, const TtBody *body) { (void)ctx; (void)body; return false; }

static void start_body(void *ctx, const TtBody *body) {
    Walk *w = ctx;
    const bool is_child = w->running == body;
    const uint32_t around = w->levels.count ? w->levels.items[w->levels.count - 1].shared : 0;
    const uint32_t depth = w->levels.count + 1u;
    const bool excused = is_excused(w, body), inside = in_excused(w, body);
    *ONE_PUSH(w->ids.arena, &w->levels) = (Level){body, !is_child && is_shared(body) ? depth : around, excused, inside};
    const TtVisit v = {.ctx = w, .stmt = note_function, .body = stay_out};
    for (uint32_t i = 0; i < body->stmt_count; i++) tt_walk_stmt(&v, body->stmts[i]);
    /* `[weak x]` makes a variable of the body: a concurrent closure in there may not even read it (measured). */
    for (uint32_t i = 0; i < body->capture_count; i++)
        if (body->captures[i].init && body->captures[i].kind == TT_CAP_WEAK) id_map_put(&w->depth_of, body->captures[i].inner, w->levels.count);
}

static bool visit_body(void *ctx, const TtBody *body) {
    Walk *w = ctx;
    w->body = body;
    const bool is_child = w->child && w->child->as.closure == body;
    w->child = NULL;
    if (is_child) {
        w->running = body;
        id_map_put(&w->children, body, 1);
    }
    /* An `async let` may take what nobody else uses until its end: ir_region.h. */
    if (body->outer && !is_child) check_captures(w, body);
    if (body->decl && dcl_is_local(body->decl)) w->ok = race_local(w->cx, body->decl) && w->ok;
    return true;
}

static bool visit_pat(void *ctx, const TtPat *p) {
    Walk *w = ctx;
    if (p->kind == TT_P_VAR && p->decl) id_map_put(&w->depth_of, p->decl, w->levels.count);
    if (p->kind == TT_P_VAR && p->decl && p->decl->ast && (p->decl->ast->mods & MOD_NONISOLATED))
        w->ok = race_local(w->cx, p->decl) && w->ok;
    return true;
}

static bool visit_stmt(void *ctx, const TtStmt *s) {
    const TtExpr *init = s->kind == TT_S_ASYNC_LET ? s->as.let_var.init : NULL;
    if (init && init->kind == TT_E_CLOSURE) ((Walk *)ctx)->child = init;
    if (s->kind == TT_S_LET_VAR) note_let(ctx, s->as.let_var.pat, s->as.let_var.init);
    return true;
}

bool race_bodies(OneCx *cx, const TtFile *file) {
    Walk w = {.cx = cx, .ids = {.arena = cx->scratch}, .depth_of = {.arena = cx->scratch},
              .told = {.arena = cx->scratch}, .excused = {.arena = cx->scratch}, .children = {.arena = cx->scratch}, .ok = true};
    const TtVisit v = {.ctx = &w, .expr = visit_expr, .stmt = visit_stmt, .pat = visit_pat, .body = visit_body,
                       .start = start_body, .leave = leave_body};
    for (uint32_t i = 0; i < file->bodies.count; i++) if (!file->bodies.items[i]->refused) tt_walk_body(&v, file->bodies.items[i]);
    for (uint32_t i = 0; i < file->globals.count; i++) if (file->globals.items[i].init) tt_walk_body(&v, file->globals.items[i].init);
    if (file->main && !file->main->refused) tt_walk_body(&v, file->main);
    return w.ok;
}
