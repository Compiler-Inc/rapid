/*
 * lw_thunk_witness.c: the functions in a witness table. Each has the conventions of the requirement, in which Self and the
 * associated types are abstract, and calls what satisfies it.
 */
#include "dcl_sendable.h"
#include "lw_foreign.h"

/* Proposed for lw.h (REVIEW_BUILDERS.md, P18); these lines go when they are there. */
LwVal lw_to_lowered(LwFn *f, LwVal v, const Ty *to);
LwVal lw_look(LwFn *f, LwVal v);
bool lw_forward_call(LwFn *f, const LwCallee *callee, uint32_t own_tail, LwVal self);
bool lw_describe(LwFn *f, TtRef *ref, LwCallee *out);
bool lw_thunk_dispatch(LwFn *f, const Dcl *decl, TtDispatch *out);
bool lw_thunk_self(LwFn *f, const LwCallee *callee, LwVal given, LwVal *out);
LwFn *lw_begin_thunk(IrModule *m, const RqItem *item, TlFuncRef ref, const GenSig *generics);

/* lw_isolation.c (P23) has the real one, which takes over by itself. */
bool lw_check_executor(LwFn *f, DclIso iso, IrValue *actor, SrcLoc loc);
__attribute__((weak)) bool lw_check_executor(LwFn *f, DclIso iso, IrValue *actor, SrcLoc loc) {
    (void)iso, (void)actor;
    return lw_refuse(f, ONE_WHY_TODO, ONE_CAP_ISOLATION, loc, "a check that a function runs on its actor");
}

static bool unknown(LwFn *f, const char *what) {
    return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_BASE, f->b.loc, "%s", what);
}
static bool todo(LwFn *f, OneCap cap, const char *what) {
    return lw_refuse(f, ONE_WHY_TODO, cap, f->b.loc, "%s", what);
}

/* ---- What witness, override and method thunks share ---- */

/* `generics`: what the types in the body are written in, if the signature of the thunk is not generic itself. */
LwFn *lw_begin_thunk(IrModule *m, const RqItem *item, TlFuncRef ref, const GenSig *generics) {
    const IrSig *sig = tl_sig_of(m->cx, ref);
    if (!sig) {
        one_refuse(m->cx, ONE_LOWER, ONE_WHY_UNKNOWN, ONE_CAP_BASE, item->loc, "the signature of a thunk is not known");
        return NULL;
    }
    IrFunc *func = ir_func(m, item->symbol, item->link.linkage, sig, NULL);
    if (!func) return NULL;
    func->linkage = item->link.linkage;
    func->generics = sig->generics ? sig->generics : generics;
    func->loc = item->loc;
    func->entry = (uint8_t)ref.entry;
    func->is_thunk = true;
    return lw_begin(m, func, item->loc);
}

/* Whether a method of a class is found in the object. What an extension adds has no entry there. */
bool lw_thunk_dispatch(LwFn *f, const Dcl *decl, TtDispatch *out) {
    const Dcl *holder = decl->kind == DCL_ACCESSOR ? decl->parent->parent : decl->parent;
    const Dcl *type = dcl_nominal(f->cx, decl);
    *out = TT_DIRECT;
    if (!type || !holder) return true;
    if (type->kind == DCL_PROTOCOL && holder->kind == DCL_PROTOCOL) { *out = TT_WITNESS; return true; }
    if (type->kind != DCL_CLASS && type->kind != DCL_ACTOR) return true;
    if (dcl_reach(f->cx, decl) == DCL_OBJC || (decl->flags & DCL_F_DYNAMIC)) {
        return todo(f, ONE_CAP_OBJC_CALLS, "a thunk around a method that Objective-C finds");
    }
    if (holder->kind == DCL_EXTENSION || (type->flags & DCL_F_FINAL)) return true;
    const bool own_entry = decl->kind != DCL_INIT ? !(decl->flags & DCL_F_FINAL)
                         : !(decl->flags & DCL_F_CONVENIENCE) || (decl->flags & DCL_F_REQUIRED);
    if (own_entry) *out = TT_CLASS;
    return true;
}

/* Self as the callee takes it: the address itself where it may write to it or cannot know the size, else the value. */
bool lw_thunk_self(LwFn *f, const LwCallee *callee, LwVal given, LwVal *out) {
    const IrSig *sig = callee->subs ? ir_sig_subst(f->cx, callee->sig, callee->subs, f->sig) : callee->sig;
    if (!sig || !sig->param_count) return unknown(f, "the signature behind a thunk is not known");
    const IrSlotTy *slot = &sig->params[sig->param_count - 1];
    *out = given;
    if (slot->conv == IR_INDIRECT_INOUT) {
        if (given.v->is_addr && given.v->ty == slot->ty) return true;
        return todo(f, ONE_CAP_PROTOCOLS, "a mutating method on a self of another type");
    }
    if (given.v->ty != slot->ty || !ir_conv_is_addr(slot->conv)) {
        if (!ir_conv_is_addr(slot->conv) && given.v->is_addr && given.cleanup.index) {
            const TlClass cls = lw_class(f, given.v->ty);
            if (cls.known && !cls.address_only) {
                lw_cleanup_off(f, given.cleanup);
                IrValue *taken = irb_load(&f->b, given.v, IR_F_TAKE);
                given = cls.trivial ? lw_plain(taken) : lw_own(f, taken);
            }
        }
        *out = lw_to_lowered(f, lw_look(f, given), slot->ty);
    }
    return out->v != NULL;
}

/* ---- The witness in terms of the thunk ---- */

/* The default of a protocol runs for whatever subclass is there. The thunk has a parameter for it in front of all others,
 * so those move one depth down. */
static const Substs *for_any_subclass(LwFn *f, const DclWitness *w) {
    const GenSig *all = f->sig, *from = w->sig;
    const Substs *moved = NULL;
    if (!all || !w->subs || !w->subs->sig) return NULL;
    if (from) {
        const Ty **params = ONE_NEW_N(f->cx->arena, const Ty *, from->param_count + 1);
        uint32_t p = 0;
        for (uint32_t depth = 0; depth < from->depth_count; depth++) {
            for (uint32_t i = 0; i < from->depth_counts[depth]; i++, p++) {
                params[p] = ty_param(f->cx, depth + 1, i, from->params[p].is_pack);
            }
        }
        moved = ty_substs(f->cx, from, params, all);
        if (!moved) return NULL;
    }
    const uint32_t count = w->subs->sig->param_count;
    const Ty **types = ONE_NEW_N(f->cx->arena, const Ty *, count + 1);
    types[0] = ty_param(f->cx, 0, 0, false);
    for (uint32_t i = 1; i < count; i++) {
        types[i] = moved ? ty_subst(f->cx, w->subs->types[i], moved, all) : w->subs->types[i];
    }
    return ty_substs(f->cx, w->subs->sig, types, all);
}

static bool substitutions(LwFn *f, const DclConf *conf, const DclWitness *w, const Substs **out) {
    /* Only a thunk with an extra Self parameter can substitute a subclass;
     * also respect signatures that bind default witnesses to the class itself. */
    bool any_subclass = w->is_default && conf->type->kind == DCL_CLASS && !(conf->type->flags & DCL_F_FINAL) &&
                        f->sig && f->sig->param_count > (w->sig ? w->sig->param_count : 0u);
    if (any_subclass && f->func->sig->param_count) {
        const Ty *self = f->func->sig->params[f->func->sig->param_count - 1].ty;
        if (ty_is(self, TY_METATYPE)) self = self->as.inner;
        if (ty_decl(self) == conf->type) any_subclass = false;
    }
    *out = any_subclass ? for_any_subclass(f, w) : w->subs;
    if (any_subclass && !*out) return unknown(f, "a default implementation cannot be given its subclass");
    return true;
}

/* ---- Isolation ---- */

static bool same_actor(DclIso a, DclIso b) { return a.kind == b.kind && a.actor == b.actor; }

/* In Swift 6, a stored non-static `let` of Sendable type on an actor or global-actor type can be read synchronously
 * from any isolation domain without hopping or checking an executor. */
static bool is_sendable_let_getter(OneCx *cx, const Dcl *decl, DclIso iso) {
    if (decl->kind != DCL_ACCESSOR || decl->acc != DCL_GET || !decl->parent) return false;
    if (iso.kind != DCL_ISO_GLOBAL_ACTOR && iso.kind != DCL_ISO_SELF) return false;
    const Dcl *var = decl->parent;
    if (var->kind != DCL_VAR || !(var->flags & DCL_F_LET) || (var->flags & DCL_F_STATIC)) return false;
    DclStorage st;
    if (!dcl_storage(cx, var, &st) || !st.stored || st.observed) return false;
    const Ty *ty = dcl_type(cx, var);
    const GenSig *sig = NULL;
    if (!ty || !ty_known(ty) || !dcl_sig(cx, var, &sig)) return false;
    return dcl_sendable(cx, ty, sig).answer == TY_YES;
}

/* An async callee goes to its actor itself. For another one an async thunk goes there first, also if the requirement belongs
 * to the same actor; whoever called the thunk goes back. An isolated conformance is only used on its actor. A synchronous
 * thunk cannot go anywhere: `@preconcurrency` lets it check from language mode 6 on, or with that feature. Before that it is
 * only a warning, and the witness of a global actor is called where the thunk is (measured). */
static bool enter_actor(LwFn *f, const DclConf *conf, const Dcl *requirement, const Dcl *decl, bool async, IrValue *self) {
    const DclIso iso = dcl_isolation(f->cx, decl), from = dcl_isolation(f->cx, requirement);
    if (iso.kind == DCL_ISO_UNKNOWN || from.kind == DCL_ISO_UNKNOWN || conf->iso.kind == DCL_ISO_UNKNOWN) {
        return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_ISOLATION, f->b.loc, "the isolation of a witness is not known");
    }
    if (async || iso.kind == DCL_ISO_NONE || iso.kind == DCL_ISO_CALLER || same_actor(iso, conf->iso)) return true;
    if (iso.kind != DCL_ISO_GLOBAL_ACTOR && iso.kind != DCL_ISO_SELF) {
        return todo(f, ONE_CAP_ISOLATION, "a witness that belongs to the actor in one of its parameters");
    }
    IrValue *actor = iso.kind == DCL_ISO_SELF ? self : NULL;
    if (f->func->sig->async) { lw_hop(f, iso, actor); return true; }
    if (same_actor(iso, from)) return true;
    if (is_sendable_let_getter(f->cx, decl, iso)) return true;
    const OneOptions *o = f->cx->options;
    const bool checks = conf->preconcurrency && one_has_6(o, "DynamicActorIsolation");
    if ((iso.kind == DCL_ISO_GLOBAL_ACTOR || conf->preconcurrency) && o->language_mode < 6 && !checks) return true;
    if (iso.maybe) return unknown(f, "whether an initial value needs the actor is not known");
    if (checks) return lw_check_executor(f, iso, actor, f->b.loc);
    return todo(f, ONE_CAP_ISOLATION, "a witness of an actor behind a requirement that does not go there");
}

/* ---- The maker ---- */

/* True when a witness is dispatched through the Objective-C runtime (not pure-Swift `dynamic`). */
static bool is_objc_witness(OneCx *cx, const Dcl *decl) {
    const Dcl *entity = decl->kind == DCL_ACCESSOR ? decl->parent : decl;
    const Dcl *type = dcl_nominal(cx, decl);
    if (!type || (type->kind != DCL_CLASS && type->kind != DCL_ACTOR)) return false;
    if (dcl_reach(cx, decl) != DCL_OBJC && !(decl->flags & DCL_F_DYNAMIC)) return false;
    return ((decl->flags | entity->flags) & DCL_F_OBJC) != 0 || dcl_foreign(cx, entity) != NULL;
}

static const Ty *objc_result_type(OneCx *cx, const DclConf *conf, const Dcl *decl, const Substs *subs, const GenSig *in) {
    const Ty *res = NULL;
    if (decl->kind == DCL_INIT) {
        res = dcl_self_type(cx, conf->type);
        if (res && (decl->flags & (DCL_F_FAILABLE | DCL_F_IUO))) res = ty_optional(cx, res);
    } else if (decl->kind == DCL_ACCESSOR) {
        if (decl->acc == DCL_SET || decl->acc == DCL_MODIFY) return ty_void(cx);
        res = dcl_type(cx, decl->parent);
    } else {
        const Ty *fn = dcl_type(cx, decl);
        res = ty_is(fn, TY_FUNC) ? fn->as.func.result : NULL;
    }
    return res && subs ? ty_subst(cx, res, subs, in) : res;
}

static bool yield_objc_value(LwFn *f, LwVal value) {
    const IrSig *own = f->func->sig;
    if (own->yield_count != 1 || own->yields[0].conv == IR_INDIRECT_INOUT) {
        return todo(f, ONE_CAP_OBJC_CALLS, "a coroutine witness around an Objective-C method");
    }
    LwVal lowered = lw_to_lowered(f, value, own->yields[0].ty);
    if (!lowered.v) return false;
    IrValue *y;
    if (!ir_conv_is_addr(own->yields[0].conv)) {
        y = lw_borrowed(f, lowered);
    } else if (lowered.v->is_addr) {
        y = lowered.v;
    } else {
        IrValue *memory = lw_temp(f, own->yields[0].ty);
        lw_put(f, lowered, memory);
        y = lw_own(f, memory).v;
    }
    IrBlock *resume = irb_block(&f->b), *unwind = irb_block(&f->b);
    IrSucc succs[2] = {{resume, 1, 0}, {unwind, 1, 0}};
    irb_inst(&f->b, IR_YIELD_OP, &y, 1, &(IrAttrs){.succs = succs, .succ_count = 2}, NULL, 0);
    for (uint32_t i = 0; i < 2; i++) {
        irb_at(&f->b, succs[i].block);
        lw_leave_to(f, 0, i == 1);
        if (i) irb_inst(&f->b, IR_UNWIND_OP, NULL, 0, NULL, NULL, 0);
        else irb_return_all(&f->b, NULL, 0);
    }
    return true;
}

static bool call_objc_witness(LwFn *f, const DclConf *conf, const Dcl *requirement, const DclWitness *w) {
    const IrSig *own = f->func->sig;
    const Dcl *decl = w->decl;
    const uint32_t count = own->param_count;
    if (own->async || own->result_count > 1) {
        return todo(f, ONE_CAP_OBJC_CALLS, "an async or multi-result witness around an Objective-C method");
    }
    if (!count) return unknown(f, "the self of a requirement is missing");
    TtRef ref = {.decl = decl, .allocating = decl->kind == DCL_INIT, .dispatch = TT_OBJC};
    if (!substitutions(f, conf, w, &ref.subs)) return false;
    const Ty *result = objc_result_type(f->cx, conf, decl, ref.subs, f->sig);
    if (!result) return unknown(f, "the result type of an Objective-C witness is not known");
    const Ty *fn_type = dcl_type(f->cx, decl);
    const bool can_throw = decl->kind != DCL_ACCESSOR && ty_is(fn_type, TY_FUNC) && fn_type->as.func.thrown != NULL;
    if (own->coro != IR_CORO_NONE && (own->coro != IR_CORO_YIELD_ONCE || can_throw)) {
        return todo(f, ONE_CAP_OBJC_CALLS, "a coroutine witness around an Objective-C method");
    }
    LwVal *args = ONE_NEW_N(f->cx->arena, LwVal, count + 1u), made;
    for (uint32_t i = 0; i < count; i++) args[i] = lw_look(f, lw_param(f, i));
    const bool has_self = dcl_nominal(f->cx, decl) != NULL;
    if (!enter_actor(f, conf, requirement, decl, false, has_self ? args[count - 1].v : NULL)) return false;
    const LwForeignCall call = {.ref = &ref, .can_throw = can_throw, .result = result};
    if (!lw_apply_foreign(f, &call, args, count, lw_want(LW_OWNED), &made)) return false;
    if (!irb_reachable(&f->b)) return true;
    if (own->coro == IR_CORO_YIELD_ONCE) return yield_objc_value(f, made);
    if (own->result_count == 1 && !ty_is_void(result)) {
        made = lw_to_lowered(f, made, own->results[0].ty);
        if (!made.v) return false;
    } else if (own->result_count == 0) {
        made = lw_plain(NULL);
    }
    return lw_return(f, made);
}

static bool is_payloadless_case(OneCx *cx, const Dcl *decl) {
    const DclParam *params = NULL;
    uint32_t count = 0;
    return decl->kind == DCL_CASE && dcl_params(cx, decl, &params, &count) && count == 0;
}

static bool call_case_witness(LwFn *f, const DclConf *conf, const Dcl *requirement, const DclWitness *w) {
    const IrSig *own = f->func->sig;
    const Dcl *decl = w->decl;
    if (own->async || (own->coro == IR_CORO_NONE && own->result_count != 1) ||
        (own->coro == IR_CORO_YIELD_ONCE && own->yield_count != 1) ||
        (own->coro != IR_CORO_NONE && own->coro != IR_CORO_YIELD_ONCE)) {
        return todo(f, ONE_CAP_PROTOCOLS, "a witness thunk for an enum case");
    }
    const Ty *enum_ty = own->coro == IR_CORO_YIELD_ONCE ? own->yields[0].ty : own->results[0].ty;
    if (!enum_ty || ty_decl(enum_ty) != dcl_nominal(f->cx, decl)) {
        return unknown(f, "the enum type of a witness thunk is not known");
    }
    const TlClass held = lw_class(f, enum_ty);
    if (!held.known) return unknown(f, "it is not known how an enum is held");
    if (!enter_actor(f, conf, requirement, decl, false, NULL)) return false;
    LwVal made;
    if (held.address_only) {
        IrValue *memory = lw_temp(f, enum_ty);
        const IrAttrs at = {.decl = decl};
        irb_inst(&f->b, IR_INJECT_ENUM_ADDR_OP, &memory, 1, &at, NULL, 0);
        made = lw_own(f, memory);
    } else {
        made = lw_own(f, irb_enum(&f->b, enum_ty, decl, NULL));
    }
    return own->coro == IR_CORO_YIELD_ONCE ? yield_objc_value(f, made) : lw_return(f, made);
}

static bool call_witness(LwFn *f, const DclConf *conf, const Dcl *requirement, const DclWitness *w) {
    if (is_payloadless_case(f->cx, w->decl)) return call_case_witness(f, conf, requirement, w);
    if (is_objc_witness(f->cx, w->decl)) return call_objc_witness(f, conf, requirement, w);
    TtRef ref = {.decl = w->decl, .allocating = w->decl->kind == DCL_INIT};
    LwCallee callee;
    if (!substitutions(f, conf, w, &ref.subs) || !lw_thunk_dispatch(f, w->decl, &ref.dispatch)) return false;
    if (ref.dispatch == TT_WITNESS) return todo(f, ONE_CAP_PROTOCOLS, "a requirement that is met by another one");
    if (!lw_describe(f, &ref, &callee)) return false;
    LwVal self = lw_plain(NULL);
    const uint32_t count = f->func->sig->param_count;
    /* A function outside of types meets an operator: it has no self. */
    const bool has_self = dcl_nominal(f->cx, w->decl) != NULL;
    if (requirement->kind == DCL_FUNC) f->given = tl_of_decl(f->cx, requirement);
    if (!count) return unknown(f, "the self of a requirement is missing");
    if (has_self && !lw_thunk_self(f, &callee, lw_param(f, count - 1), &self)) return false;
    return enter_actor(f, conf, requirement, w->decl, callee.sig->async, self.v) && lw_callee(f, &ref, self.v, &callee) &&
           lw_forward_call(f, &callee, 1, self);
}

static bool call_objc_modify_witness(LwFn *f, const DclConf *conf, const Dcl *requirement, const DclWitness *prop,
                                     const Dcl *getter, const Dcl *setter) {
    const IrSig *own = f->func->sig;
    const uint32_t count = own->param_count;
    if (own->async || own->coro != IR_CORO_YIELD_ONCE || own->yield_count != 1 ||
        own->yields[0].conv != IR_INDIRECT_INOUT) {
        return todo(f, ONE_CAP_OBJC_CALLS, "a coroutine witness around an Objective-C method");
    }
    if (!count) return unknown(f, "the self of a requirement is missing");
    const Substs *subs = NULL;
    if (!substitutions(f, conf, prop, &subs)) return false;
    const Ty *value_ty = objc_result_type(f->cx, conf, getter, subs, f->sig);
    if (!value_ty) return unknown(f, "the result type of an Objective-C witness is not known");
    LwVal *args = ONE_NEW_N(f->cx->arena, LwVal, count), made;
    for (uint32_t i = 0; i < count; i++) args[i] = lw_look(f, lw_param(f, i));
    if (!enter_actor(f, conf, requirement, getter, false, args[count - 1].v) ||
        !enter_actor(f, conf, requirement, setter, false, args[count - 1].v)) {
        return false;
    }
    TtRef get_ref = {.decl = getter, .dispatch = TT_OBJC, .subs = subs};
    const LwForeignCall get_call = {.ref = &get_ref, .can_throw = false, .result = value_ty};
    if (!lw_apply_foreign(f, &get_call, args, count, lw_want(LW_OWNED), &made)) return false;
    if (!irb_reachable(&f->b)) return true;
    const Ty *yield_ty = own->yields[0].ty;
    const TlClass held = lw_class(f, yield_ty);
    if (!held.known) return unknown(f, "it is not known how a yielded value is held");
    made = lw_to_lowered(f, made, yield_ty);
    if (!made.v) return false;
    IrValue *temp = lw_temp(f, yield_ty);
    lw_put(f, made, temp);
    IrBlock *resume = irb_block(&f->b), *unwind = irb_block(&f->b);
    IrSucc succs[2] = {{resume, 1, 0}, {unwind, 1, 0}};
    irb_inst(&f->b, IR_YIELD_OP, &temp, 1, &(IrAttrs){.succs = succs, .succ_count = 2}, NULL, 0);
    for (uint32_t i = 0; i < 2; i++) {
        irb_at(&f->b, succs[i].block);
        LwScope inner = lw_scope(f);
        LwVal updated;
        if (held.address_only) {
            updated = lw_own(f, temp);
        } else {
            IrValue *taken = irb_load(&f->b, temp, IR_F_TAKE);
            updated = held.trivial ? lw_plain(taken) : lw_own(f, taken);
        }
        LwVal *set_args = ONE_NEW_N(f->cx->arena, LwVal, count + 1u), ignored;
        set_args[0] = updated;
        for (uint32_t j = 0; j < count; j++) set_args[j + 1] = args[j];
        TtRef set_ref = {.decl = setter, .dispatch = TT_OBJC, .subs = subs};
        const LwForeignCall set_call = {.ref = &set_ref, .can_throw = false, .result = ty_void(f->cx)};
        if (!lw_apply_foreign(f, &set_call, set_args, count + 1u, lw_want(LW_BORROWED), &ignored)) return false;
        lw_end_scope(f, inner);
        lw_leave_to(f, 0, i == 1);
        if (i) irb_inst(&f->b, IR_UNWIND_OP, NULL, 0, NULL, NULL, 0);
        else irb_return_all(&f->b, NULL, 0);
    }
    return true;
}

/* An async table slot holds a function pointer record with a context size. Forward through the
 * normal async call path so the callee gets that context and the caller resumes on return or throw. */
bool lw_make_async_dispatch(IrModule *m, RqItem *item) {
    const Dcl *d = item->key.decl;
    TlEntry entry = d->kind != DCL_INIT ? TL_ENTRY_SELF : item->key.allocating ? TL_ENTRY_ALLOC : TL_ENTRY_INIT;
    LwFn *f = lw_begin_thunk(m, item, (TlFuncRef){.decl = d, .entry = entry}, NULL);
    if (!f) return false;
    if (f->b.block) {
        const IrSig *sig = f->func->sig;
        TtRef ref = {.decl = d, .allocating = item->key.allocating,
                     .dispatch = sig->rep == IR_REP_WITNESS ? TT_WITNESS : TT_CLASS,
                     .subs = f->sig ? ty_substs_identity(f->cx, f->sig) : NULL};
        if (ref.dispatch == TT_WITNESS &&
            ty_conforms(f->cx, ty_param(f->cx, 0, 0, false), sig->witness_proto, f->sig, &ref.conf) != TY_YES) {
            unknown(f, "the conformance of Self to its own protocol is not known");
        } else {
            LwCallee callee;
            LwVal self = lw_param(f, sig->param_count - 1);
            if (lw_callee(f, &ref, self.v, &callee)) lw_forward_call(f, &callee, 1, self);
        }
    }
    return lw_end(f);
}

bool lw_make_witness_thunk(IrModule *m, RqItem *item) {
    const DclConf *conf = item->key.stated;
    const Dcl *requirement = item->key.decl;
    DclWitness w = {0};
    const bool known = conf ? dcl_witness(m->cx, conf, requirement, &w) : dcl_default_witness(m->cx, requirement, &w);
    if (!known && conf && requirement->kind == DCL_ACCESSOR && requirement->acc == DCL_MODIFY) {
        DclWitness prop = {0};
        if (dcl_witness(m->cx, conf, requirement->parent, &prop) && prop.decl) {
            const Dcl *getter = dcl_accessor(m->cx, prop.decl, DCL_GET);
            const Dcl *setter = dcl_accessor(m->cx, prop.decl, DCL_SET);
            const GenSig *type_sig = NULL;
            const IrSig *sig = NULL;
            if (getter && setter && is_objc_witness(m->cx, getter) && is_objc_witness(m->cx, setter) &&
                dcl_sig(m->cx, conf->type, &type_sig) && !type_sig) {
                const IrSig *req_sig = tl_sig_of(m->cx, (TlFuncRef){.decl = requirement, .entry = TL_ENTRY_SELF});
                const Ty *self_ty = dcl_self_type(m->cx, conf->type);
                const Substs *subs = req_sig && req_sig->coro == IR_CORO_YIELD_ONCE && req_sig->generics &&
                                             req_sig->generics->param_count == 1 && self_ty
                                         ? ty_substs(m->cx, req_sig->generics, &self_ty, NULL)
                                         : NULL;
                if (subs) sig = ir_sig_subst(m->cx, req_sig, subs, NULL);
            }
            if (sig) {
                IrFunc *func = ir_func(m, item->symbol, item->link.linkage, sig, NULL);
                if (!func) return false;
                func->linkage = item->link.linkage;
                func->generics = sig->generics ? sig->generics : prop.sig;
                func->loc = item->loc;
                func->entry = (uint8_t)TL_ENTRY_WITNESS;
                func->is_thunk = true;
                func->is_transparent = true;
                LwFn *f = lw_begin(m, func, item->loc);
                if (!f) return false;
                if (f->b.block) call_objc_modify_witness(f, conf, requirement, &prop, getter, setter);
                return lw_end(f);
            }
        }
    }
    SrcLoc late;
    if (!known && conf && dcl_late_witness(m->cx, conf, requirement, &late)) {
        return one_refuse(m->cx, ONE_LOWER, ONE_WHY_SOURCE, ONE_CAP_PROTOCOLS, late.line ? late : item->loc, "%s",
                          dcl_why(m->cx, requirement));
    }
    if (!known || !w.decl) {
        const char *why = known ? "it is left out" : dcl_why(m->cx, requirement);
        return one_refuse(m->cx, ONE_LOWER, ONE_WHY_UNKNOWN, ONE_CAP_PROTOCOLS, item->loc,
                          "what satisfies a requirement is not known: %s", why ? why : "no conformance");
    }
    /* A default is called with the original requirement's generic Self and witness table. */
    TlFuncRef ref = {.decl = requirement, .conf = conf, .entry = conf ? TL_ENTRY_WITNESS : TL_ENTRY_SELF};
    DclConf abstract = {0};
    if (!conf) {
        const Dcl *proto = dcl_nominal(m->cx, requirement);
        abstract = (DclConf){.type = proto, .proto = proto, .where = proto, .sig = w.sig};
        conf = &abstract;
    }
    LwFn *f = lw_begin_thunk(m, item, ref, w.sig);
    if (!f) return false;
    f->func->is_transparent = true;
    if (f->b.block) call_witness(f, conf, requirement, &w);
    return lw_end(f);
}
