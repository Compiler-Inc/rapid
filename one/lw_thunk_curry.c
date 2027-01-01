/*
 * lw_thunk_curry.c: a method used as a value, `T.method`: a function that takes the object and gives the method bound to
 * it. Self is the last parameter of a method, just where a closure has its captures, so that is a partial_apply. An init
 * needs no object: its thunk takes the arguments and calls it.
 */
#include "lw_foreign.h"

#include <string.h>

/* Proposed for lw.h (REVIEW_BUILDERS.md, P18); these lines go when they are there. */
LwVal lw_partial(LwFn *f, const LwCallee *callee, IrValue *isolation, const LwVal *captures, uint32_t count,
                 const Ty *to);
bool lw_forward_call(LwFn *f, const LwCallee *callee, uint32_t own_tail, LwVal self);
bool lw_describe(LwFn *f, TtRef *ref, LwCallee *out);
bool lw_thunk_dispatch(LwFn *f, const Dcl *decl, TtDispatch *out);
bool lw_thunk_self(LwFn *f, const LwCallee *callee, LwVal given, LwVal *out);
LwFn *lw_begin_thunk(IrModule *m, const RqItem *item, TlFuncRef ref, const GenSig *generics);

static bool unknown(LwFn *f, const char *what) {
    return lw_refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_CLOSURES, f->b.loc, "%s", what);
}

/* A requirement as a value belongs to the Self of the protocol. */
static bool own_conformance(LwFn *f, const Dcl *decl, const Conf **out) {
    return ty_conforms(f->cx, ty_param(f->cx, 0, 0, false), dcl_nominal(f->cx, decl), f->sig, out) == TY_YES ||
           unknown(f, "the conformance of Self to its own protocol is not known");
}

/* The type is that of the declaration; all parameters are arguments of the init. */
static bool call_init(LwFn *f, const TtRef *ref, LwCallee *callee) {
    const Ty *self = dcl_self_type(f->cx, ref->decl->parent);
    const IrSig *sig = callee->subs ? ir_sig_subst(f->cx, callee->sig, callee->subs, f->sig) : callee->sig;
    if (!ty_known(self) || !sig || !sig->param_count) return unknown(f, "the signature of an init is not known");
    IrValue *type = lw_metatype(f, ty_metatype(f->cx, self), sig->params[sig->param_count - 1u].ty);
    return type && lw_callee(f, ref, type, callee) && lw_forward_call(f, callee, 0, lw_plain(type));
}

/* An init of a header: the thunk is where Swift's values become those of Objective-C. */
static bool call_header_init(LwFn *f, const TtRef *ref) {
    const IrSig *own = f->func->sig;
    const DclParam *params;
    uint32_t count;
    const Ty *self = dcl_self_type(f->cx, ref->decl->parent), *type = dcl_type(f->cx, ref->decl);
    if (!ty_known(self) || !ty_is(type, TY_FUNC) || !dcl_params(f->cx, ref->decl, &params, &count)) {
        return unknown(f, "the signature of an init is not known");
    }
    if (count != own->param_count || own->generics || type->as.func.async) {
        return lw_refuse(f, ONE_WHY_TODO, ONE_CAP_OBJC_CALLS, f->b.loc, "a generic or async init of a header as a value");
    }
    LwVal *args = ONE_NEW_N(f->cx->arena, LwVal, count + 1u), made;
    for (uint32_t i = 0; i < count; i++) args[i] = lw_param(f, i);
    const bool may_fail = (ref->decl->flags & (DCL_F_FAILABLE | DCL_F_IUO)) != 0;
    const LwForeignCall call = {.ref = ref, .can_throw = type->as.func.thrown != NULL,
                                .result = may_fail ? ty_optional(f->cx, self) : self};
    return lw_apply_foreign(f, &call, args, count, lw_want(LW_OWNED), &made) && lw_return(f, made);
}

static bool bind_method(LwFn *f, const Dcl *decl, const GenSig *generics) {
    const IrSig *own = f->func->sig;
    TtRef ref = {.decl = decl, .subs = generics ? ty_substs_identity(f->cx, generics) : NULL};
    LwCallee callee;
    LwVal self;
    ref.allocating = decl->kind == DCL_INIT;
    if (ref.allocating && lw_is_foreign_ref(f, &ref)) return call_header_init(f, &ref);
    if (decl->flags & DCL_F_MUTATING) return unknown(f, "a mutating method as a value has no object to change");
    if (!lw_thunk_dispatch(f, decl, &ref.dispatch)) return false;
    if (ref.allocating && ref.dispatch == TT_CLASS) ref.dispatch = TT_DIRECT;   /* for the class itself, no subclass */
    if (ref.dispatch == TT_WITNESS && !own_conformance(f, decl, &ref.conf)) return false;
    if (!lw_describe(f, &ref, &callee)) return false;
    if (decl->kind == DCL_INIT) return call_init(f, &ref, &callee);
    if (!lw_thunk_self(f, &callee, lw_param(f, own->param_count - 1), &self)) return false;
    if (!lw_callee(f, &ref, self.v, &callee)) return false;
    if (own->param_count != 1 || own->result_count != 1) return unknown(f, "the signature of a method value is not known");
    if (callee.sig->foreign || callee.sig->rep == IR_REP_C || callee.sig->rep == IR_REP_OBJC_METHOD) {
        return lw_refuse(f, ONE_WHY_TODO, ONE_CAP_OBJC_CALLS, f->b.loc, "a C or Objective-C method as a value");
    }
    LwVal bound = lw_partial(f, &callee, NULL, &self, 1, own->results[0].ty);
    if (!bound.v) return false;
    IrValue *result = lw_forward(f, bound);
    lw_leave_to(f, 0, false);
    irb_return_all(&f->b, &result, 1);
    return true;
}

/* Protocols that permit ~Copyable or ~Escapable Self still curry with a Copyable, Escapable Self. */
static const GenSig *copyable_curry_sig(OneCx *cx, const Dcl *decl, const GenSig *sig) {
    if (!sig || !sig->param_count || (!sig->params[0].not_copyable && !sig->params[0].not_escapable)) return sig;
    const Dcl *owner = dcl_nominal(cx, decl);
    if (!owner || owner->kind != DCL_PROTOCOL) return sig;
    GenParam *params = ONE_NEW_N(cx->arena, GenParam, sig->param_count);
    memcpy(params, sig->params, sig->param_count * sizeof *params);
    params[0].not_copyable = false;
    params[0].not_escapable = false;
    GenReq *reqs = sig->req_count ? ONE_NEW_N(cx->arena, GenReq, sig->req_count) : NULL;
    uint32_t req_count = 0;
    for (uint32_t i = 0; i < sig->req_count; i++) {
        const GenReq *r = &sig->reqs[i];
        if (r->kind == GEN_INVERSE && ty_is(r->subject, TY_PARAM) &&
            !r->subject->as.param.depth && !r->subject->as.param.index &&
            (dcl_is_known(cx, r->proto, DCL_K_COPYABLE) || dcl_is_known(cx, r->proto, DCL_K_ESCAPABLE))) continue;
        reqs[req_count++] = *r;
    }
    const GenSig *out = ty_sig(cx, sig->depth_counts, sig->depth_count, params, reqs, req_count);
    return out ? out : sig;
}

bool lw_make_curry_thunk(IrModule *m, RqItem *item) {
    const Dcl *decl = item->key.decl;
    const GenSig *generics = NULL;
    const bool known = dcl_sig(m->cx, decl, &generics);
    const GenSig *body_sig = known && decl->kind != DCL_INIT ? copyable_curry_sig(m->cx, decl, generics) : generics;
    LwFn *f = lw_begin_thunk(m, item, (TlFuncRef){.decl = decl, .entry = TL_ENTRY_CURRY}, body_sig);
    if (!f) return false;
    if (body_sig && body_sig != generics) {
        f->func->generics = body_sig;
        f->sig = body_sig;
    }
    if (!known || !f->func->sig->param_count) unknown(f, "the signature of a method is not known");
    else if (f->b.block) bind_method(f, decl, generics);
    return lw_end(f);
}
