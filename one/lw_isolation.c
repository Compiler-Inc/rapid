/*
 * lw_isolation.c: which actor a function runs on, the way to the actor of a callee and back, and `#isolation`.
 *
 * An async function enters its isolation at its start and holds the actor until its end. After every call of an async
 * function, and after every synchronous one on another actor, it goes back there, because nobody promises to come back
 * to the executor of the caller. Most of these hops do nothing; removing them is the work of the optimizer.
 * Synchronous functions never hop, and thunks (functions without a body in the tree) leave it to those around them.
 */
#include "lw_isolation.h"
#include "lw_place.h"
#include "lw_whole.h"

static bool refuse(LwFn *f, OneWhy why, OneCap cap, const char *what) {
    return lw_refuse(f, why, cap, f->b.loc, "%s", what);
}

static IrValue *one(LwFn *f, IrOp op, IrValue *operand, IrAttrs at) {
    return irb_inst(&f->b, op, &operand, 1, &at, NULL, 0)->results[0];
}

/* ---- Optional<any Actor> ---- */

static const Ty *any_actor(LwFn *f) {
    const Dcl *actor = dcl_known(f->cx, DCL_K_ACTOR);
    const Ty *any = actor ? ty_exist(f->cx, &actor, 1, NULL, true, NULL, 0) : NULL;
    if (any && ty_known(any)) return any;
    refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_ISOLATION, "the protocol Actor is not known");
    return NULL;
}

static const Dcl *optional_case(LwFn *f, const char *name) {
    const Dcl *optional = dcl_known(f->cx, DCL_K_OPTIONAL);
    DclList cases;
    if (optional && dcl_cases(f->cx, optional, &cases)) {
        for (uint32_t i = 0; i < cases.count; i++) if (sv_eq_cstr(cases.items[i]->name, name)) return cases.items[i];
    }
    refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_OPTIONALS, "the cases of Optional are not known");
    return NULL;
}

static IrValue *no_actor(LwFn *f) {
    const Ty *any = any_actor(f);
    const Dcl *none = any ? optional_case(f, "none") : NULL;
    return none ? irb_enum(&f->b, lw_type(f, ty_optional(f->cx, any)), none, NULL) : NULL;
}

/* An actor, an `any Actor` or an Optional of that, as an Optional<any Actor>. */
static bool as_optional_actor(LwFn *f, LwVal actor, LwVal *out) {
    const Ty *any = any_actor(f);
    if (!any || !actor.v) return any && refuse(f, ONE_WHY_BUG, ONE_CAP_ISOLATION, "an actor without a value");
    if (actor.v->is_addr) return refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_ISOLATION, "an actor that is held in memory");
    const Ty *lowered = lw_type(f, any), *optional = lw_type(f, ty_optional(f->cx, any));
    *out = actor;
    if (actor.v->ty == optional) return true;
    const Dcl *some = optional_case(f, "some");
    if (!some) return false;
    IrValue *v = actor.v;
    if (v->ty != lowered) {
        const Conf *conf = NULL;
        if (ty_is(v->ty, TY_EXIST)) {
            return refuse(f, ONE_WHY_TODO, ONE_CAP_ISOLATION, "an actor behind another protocol");
        }
        if (ty_conforms(f->cx, v->ty, dcl_known(f->cx, DCL_K_ACTOR), f->sig, &conf) != TY_YES) {
            return refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_ISOLATION, "an isolation that is no actor");
        }
        v = lw_forward(f, actor);
        v = one(f, IR_INIT_EXISTENTIAL_REF_OP, v, (IrAttrs){.ty = any, .confs = &conf, .conf_count = 1});
    } else {
        v = lw_forward(f, actor);
    }
    *out = lw_own(f, irb_enum(&f->b, optional, some, v));
    return true;
}

/* ---- Actors ---- */

/* The actor behind a global actor: its static property with the name of the requirement `GlobalActor.shared`. */
static const Dcl *shared_property(LwFn *f, const Ty *global_actor) {
    const Dcl *required = dcl_known(f->cx, DCL_K_GLOBAL_ACTOR_SHARED), *type = ty_decl(global_actor), *found = NULL;
    DclList named;
    if (!required || !type || !dcl_lookup(f->cx, type, required->name, &named)) return NULL;
    for (uint32_t i = 0; i < named.count; i++) {
        const Dcl *d = named.items[i];
        if (d->kind != DCL_VAR || !(d->flags & DCL_F_STATIC)) continue;
        if (found) return NULL;
        found = d;
    }
    return found;
}

/* `A.shared`, read as if the source said so: it may be a `let` or a getter, of this module or another. */
static bool shared_actor(LwFn *f, const Ty *global_actor, LwVal *out) {
    const Dcl *shared = shared_property(f, global_actor);
    const Ty *type = shared ? dcl_type(f->cx, shared) : NULL;
    if (!type || !ty_known(type)) {
        return refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_ISOLATION, "the actor behind a global actor is not known");
    }
    if (ty_is_dependent(type)) {
        return refuse(f, ONE_WHY_TODO, ONE_CAP_ISOLATION, "a global actor with generic parameters");
    }
    TtExpr *member = tt_expr(f->cx, TT_E_MEMBER, type, f->b.loc);
    member->as.ref.decl = shared;
    member->as.ref.base = tt_expr(f->cx, TT_E_TYPE, ty_metatype(f->cx, global_actor), f->b.loc);
    return lw_expr(f, member, lw_want(LW_OWNED), out);
}

/* A value that stays valid until the scope ends. */
static IrValue *hold(LwFn *f, LwVal owned) {
    if (!owned.v || owned.v->is_addr) {
        refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_ISOLATION, "an actor that is held in memory");
        return NULL;
    }
    if (owned.v->own != IR_OWNED) return owned.v;
    IrValue *borrow = irb_borrow(&f->b, owned.v);
    lw_push_end_borrow(f, borrow);
    return borrow;
}

static void hop(LwFn *f, IrValue *executor) {
    if (executor) irb_inst(&f->b, IR_HOP_TO_EXECUTOR_OP, &executor, 1, NULL, NULL, 0);
}

/* ---- The executor of this function ---- */

/* The parameter or capture whose actor the function runs on, or UINT32_MAX. */
static uint32_t isolated_param(const IrSig *sig) {
    for (uint32_t i = sig->param_count; i-- > 0;) if (sig->params[i].isolated) return i;
    return UINT32_MAX;
}

/* Before all of self is set, such an init runs nowhere; afterwards on self. */
static bool is_actor_init(LwFn *f) {
    const Dcl *d = f->body ? f->body->decl : NULL;
    return d && d->kind == DCL_INIT && f->body->iso.kind == DCL_ISO_SELF;
}

/* Where an async init of an actor is right now. The initialization pass replaces the builtin by nil or self. */
static bool actor_init_isolation(LwFn *f, bool for_hop, LwVal *out) {
    const Dcl *decl = dcl_self_param(f->cx, f->body->decl);
    const LwVar *self = decl ? lw_var(f, decl) : NULL;
    /* A delegating initializer holds the eventual object in an uninitialized address. The
     * initialization pass knows when it can load that address, including on the error edge. */
    IrValue *v = self ? (self->value ? self->value : self->addr) : NULL;
    const char *name = v && v->is_addr ? "flowSensitiveSelfIsolationAddr" : "flowSensitiveSelfIsolation";
    if (!v || ir_find_builtin(sv_from_cstr(name)) == IR_BI_NONE) {
        return refuse(f, ONE_WHY_TODO, ONE_CAP_ACTORS, "an async init of an actor that calls async functions");
    }
    /* A hop can take the actor directly. Only a first-class isolation value requires the existential. */
    const Ty *payload = for_hop ? v->ty : any_actor(f);
    if (!payload) return false;
    const Substs *subs = ty_substs_plain(f->cx, &v->ty, 1);
    *out = lw_own(f, irb_builtin(&f->b, name, subs, lw_type(f, ty_optional(f->cx, payload)), &v, 1));
    return true;
}

static IrValue *executor_to_enter(LwFn *f) {
    const IrSig *sig = f->func->sig;
    if (is_actor_init(f)) return no_actor(f);
    uint32_t at = isolated_param(sig);
    if (at != UINT32_MAX) {
        LwVal given = lw_param(f, at), strong;
        if (given.v && ty_is(given.v->ty, TY_REF)) return place_strong(f, given, &strong) ? hold(f, strong) : NULL;
        bool as_it_is = sig->caller_iso || at == ir_sig_self(sig);
        return as_it_is ? given.v : hold(f, lw_copy(f, given));
    }
    LwVal actor;
    switch (f->body->iso.kind) {
    case DCL_ISO_NONE: return no_actor(f);
    case DCL_ISO_GLOBAL_ACTOR: return shared_actor(f, f->body->iso.actor, &actor) ? hold(f, actor) : NULL;
    default: break;
    }
    refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_ISOLATION, "the actor that a function runs on is not known");
    return NULL;
}

/* The first call is the one at the start of the function: it enters the isolation. */
void lw_hop_back(LwFn *f) {
    if (!f->func->sig->async || !f->body || !irb_reachable(&f->b)) return;
    IrValue *executor = f->entry_executor;
    if (!executor) {
        /* Binding packs can finish in a loop exit. The first hop still dominates
         * the body, but need not be in the first block. */
        f->entry_executor = executor_to_enter(f);
        hop(f, f->entry_executor);
        return;
    }
    if (!is_actor_init(f)) { hop(f, executor); return; }
    LwScope scope = lw_scope(f);
    LwVal now;
    if (!actor_init_isolation(f, true, &now)) return;
    hop(f, now.v);
    lw_end_scope(f, scope);
}

/* ---- To the callee ---- */

IrValue *lw_actor_of(LwFn *f, DclIso to, IrValue *actor) {
    LwVal shared;
    switch (to.kind) {
    case DCL_ISO_NONE: return no_actor(f);
    case DCL_ISO_GLOBAL_ACTOR: return shared_actor(f, to.actor, &shared) ? hold(f, shared) : NULL;
    case DCL_ISO_SELF: case DCL_ISO_PARAM: case DCL_ISO_ERASED:
        if (!actor || actor->is_addr) break;
        return to.kind == DCL_ISO_ERASED ? one(f, IR_FUNC_ISOLATION_OP, actor, (IrAttrs){0}) : actor;
    case DCL_ISO_CALLER: case DCL_ISO_UNKNOWN: break;
    }
    refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_ISOLATION, "the actor that a call has to run on is not known");
    return NULL;
}

void lw_hop(LwFn *f, DclIso to, IrValue *actor) {
    if (!irb_reachable(&f->b)) return;
    if (!f->func->sig->async) {
        refuse(f, ONE_WHY_BUG, ONE_CAP_ISOLATION, "a synchronous function cannot change its actor");
        return;
    }
    const bool enters = is_actor_init(f) && to.kind == DCL_ISO_NONE;            /* lw_init.c starts one this way */
    if (f->body && !enters && !f->entry_executor) {
        refuse(f, ONE_WHY_BUG, ONE_CAP_ISOLATION, "a hop in a function that has not entered its isolation");
        return;
    }
    LwVal shared;
    if (to.kind != DCL_ISO_GLOBAL_ACTOR) {
        IrValue *target = lw_actor_of(f, to, actor);
        if (enters && !f->entry_executor) f->entry_executor = target;
        hop(f, target);
        return;
    }
    if (!shared_actor(f, to.actor, &shared) || !shared.v) return;
    IrValue *borrow = irb_borrow(&f->b, shared.v);
    hop(f, borrow);
    irb_end_borrow(&f->b, borrow);
}

/* ---- The isolation as a value ---- */

/* `#isolation`: owned, or nil. */
static bool isolation_here(LwFn *f, LwVal *out) {
    const IrSig *sig = f->func->sig;
    if (is_actor_init(f)) {
        if (sig->async) return actor_init_isolation(f, false, out);
        return refuse(f, ONE_WHY_TODO, ONE_CAP_ACTORS, "the isolation of an init of an actor");
    }
    uint32_t at = isolated_param(sig);
    if (sig->caller_iso) {
        const Ty *any = any_actor(f);
        if (!any) return false;
        IrValue *v = irb_cast(&f->b, IR_VALUE_CAST_OP, lw_param(f, at).v, lw_type(f, ty_optional(f->cx, any)));
        *out = lw_copy(f, lw_plain(v));
        return true;
    }
    if (at != UINT32_MAX) return as_optional_actor(f, lw_copy(f, lw_param(f, at)), out);
    LwVal actor;
    switch (f->body ? f->body->iso.kind : DCL_ISO_UNKNOWN) {
    case DCL_ISO_NONE:
        *out = lw_plain(no_actor(f));
        return out->v != NULL;
    case DCL_ISO_GLOBAL_ACTOR: return shared_actor(f, f->body->iso.actor, &actor) && as_optional_actor(f, actor, out);
    default: return refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_ISOLATION, "the isolation of a function is not known");
    }
}

/* What a nonisolated(nonsending) function gets from this one: the actor in the form of the parameter, borrowed. */
static bool caller_argument(LwFn *f, const Ty *type, LwVal *out) {
    if (f->func->sig->caller_iso) { *out = lw_param(f, 0); return true; }
    LwVal actor;
    if (!f->body) {
        actor = lw_plain(no_actor(f));
    } else if (is_actor_init(f)) {
        if (!actor_init_isolation(f, false, &actor)) return false;
    } else {
        IrValue *executor = f->entry_executor;
        if (!executor) return refuse(f, ONE_WHY_BUG, ONE_CAP_ISOLATION, "a call before the isolation is entered");
        const Ty *any = any_actor(f);
        if (!any) return false;
        actor = lw_plain(executor);
        const bool fits = executor->ty == lw_type(f, ty_optional(f->cx, any));
        if (!fits && !as_optional_actor(f, lw_copy(f, actor), &actor)) return false;
    }
    IrValue *held = actor.v ? hold(f, actor) : NULL;
    if (!held) return false;
    *out = lw_plain(irb_cast(&f->b, IR_VALUE_CAST_OP, held, type));
    return true;
}

bool lw_expr_current_iso(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    if (ty_is(e->ty, TY_BUILTIN)) return caller_argument(f, e->ty, out);
    if (!isolation_here(f, out)) return false;
    if (out->v->ty != lw_type(f, e->ty)) {
        return refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_ISOLATION, "#isolation as another type");
    }
    *out = lw_finish(f, *out, want);
    return true;
}

/* extractFunctionIsolation: the actor inside an @isolated(any) function value. */
bool lw_builtin_FUNC_ISOLATION(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    LwVal func;
    if (e->as.builtin.arg_count != 1) {
        return refuse(f, ONE_WHY_BUG, ONE_CAP_ISOLATION, "extractFunctionIsolation takes one function");
    }
    if (!lw_expr(f, e->as.builtin.args[0], lw_want(LW_BORROWED), &func)) return false;
    IrValue *held = hold(f, func);
    if (!held) return false;
    *out = lw_finish(f, lw_copy(f, lw_plain(one(f, IR_FUNC_ISOLATION_OP, held, (IrAttrs){0}))), want);
    return true;
}

/* ---- Checks at run time ---- */

/* "Module/file.swift", as #fileID. */
static StrView file_id(LwFn *f, uint32_t file) {
    const char *path = file < f->cx->module->file_count ? f->cx->module->files[file].path : "";
    const char *slash = strrchr(path, '/');
    return sv_from_cstr(one_printf(f->cx->arena, "%s/%s", f->cx->options->module_name, slash ? slash + 1 : path));
}

static bool check_on(LwFn *f, IrValue *on, SrcLoc loc) {
    const Dcl *check = dcl_known(f->cx, DCL_K_CHECK_EXECUTOR);
    if (!check) return refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_ISOLATION, "the check of the executor is not known");
    if (!on) return false;                                   /* has said why */
    const Ty *word = ty_builtin(f->cx, "Word"), *bit = ty_builtin(f->cx, "Int1");
    StrView name = file_id(f, f->cx->file);
    bool is_ascii = true;
    for (size_t i = 0; i < name.len; i++) is_ascii &= (unsigned char)name.ptr[i] < 0x80;
    IrValue *executor = one(f, IR_EXTRACT_EXECUTOR_OP, on, (IrAttrs){0});
    LwVal args[5] = {
        lw_plain(irb_string(&f->b, name, IR_STR_UTF8)), lw_plain(irb_int(&f->b, word, (int64_t)name.len)),
        lw_plain(irb_int(&f->b, bit, is_ascii ? -1 : 0)), lw_plain(irb_int(&f->b, word, (int64_t)loc.line)),
        lw_plain(executor),
    };
    LwVal nothing;
    return lw_call_decl(f, check, NULL, args, 5, lw_want(LW_IGNORE), &nothing);
}

bool lw_check_executor(LwFn *f, DclIso iso, IrValue *actor, SrcLoc loc) {
    return check_on(f, lw_actor_of(f, iso, actor), loc);
}

bool lw_check_own_executor(LwFn *f, SrcLoc loc) {
    return check_on(f, executor_to_enter(f), loc);
}

/* ---- The executor of an actor ---- */

/* The property `unownedExecutor` that an actor without one of its own gets. */
bool lw_is_default_executor(OneCx *cx, const Dcl *var) {
    const Dcl *actor = var->kind == DCL_VAR ? var->parent : NULL;
    if (!actor || actor->kind != DCL_ACTOR || !(actor->flags & DCL_F_DEFAULT_ACTOR) || var->ast) return false;
    const Ty *type = dcl_type(cx, var);
    return ty_known(type) && ty_decl(type) == dcl_known(cx, DCL_K_UNOWNED_EXECUTOR);
}

/* The init of UnownedSerialExecutor that takes the machine's form of an executor. */
static const Dcl *init_of_executor(OneCx *cx) {
    const Dcl *type = dcl_known(cx, DCL_K_UNOWNED_EXECUTOR), *found = NULL;
    const Ty *machine = ty_builtin(cx, "Executor");
    DclList inits;
    if (!type || !dcl_lookup(cx, type, sv_from_cstr("init"), &inits)) return NULL;
    for (uint32_t i = 0; i < inits.count; i++) {
        const DclParam *params;
        uint32_t count;
        const Dcl *d = inits.items[i];
        if (d->kind != DCL_INIT || !dcl_params(cx, d, &params, &count) || count != 1) continue;
        if (params[0].type != machine || params[0].label.len) continue;
        if (found) return NULL;
        found = d;
    }
    return found;
}

static void return_executor(LwFn *f, const Dcl *init) {
    IrFunc *make = lw_func(f, (TlFuncRef){.decl = init});
    if (!make || make->sig->param_count != 2) return;
    IrValue *self = lw_param(f, 0).v;
    const Substs *subs = ty_substs_plain(f->cx, &self->ty, 1);
    LwVal args[2], result;
    args[0] = lw_plain(irb_builtin(&f->b, "buildDefaultActorExecutorRef", subs, make->sig->params[0].ty, &self, 1));
    args[1] = lw_plain(irb_metatype(&f->b, make->sig->params[1].ty));
    if (lw_call_decl(f, init, NULL, args, 2, lw_want(LW_OWNED), &result)) lw_return(f, result);
}

bool lw_default_executor(IrModule *m, const Dcl *var) {
    OneCx *cx = m->cx;
    const Dcl *getter = dcl_accessor(cx, var, DCL_GET), *init = init_of_executor(cx);
    const GenSig *generics;
    if (!getter || !init || !dcl_sig(cx, getter, &generics)) {
        return one_refuse(cx, ONE_LOWER, ONE_WHY_UNKNOWN, ONE_CAP_ACTORS, var->loc,
                          "the executor of an actor is not known");
    }
    LwFn *f = wf_open(m, (TlFuncRef){.decl = getter}, generics, var->loc, var->loc);
    if (!f) return false;
    if (f->b.block) return_executor(f, init);
    return lw_end(f);
}
