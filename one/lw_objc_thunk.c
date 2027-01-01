/*
 * lw_objc_thunk.c: the functions that Objective-C calls for the methods, accessors and inits of Swift classes. They take
 * what C passes, call the Swift function and give back what C expects.
 *
 * Arguments are retained first: the caller of an Objective-C method promises nothing about them. An async method starts a
 * task that calls the Swift function and then the completion handler.
 */
#include "lw_foreign.h"
#include "lw_isolation.h"

#define ft_refuse(f, why, ...) lw_refuse(f, ONE_WHY_##why, ONE_CAP_OBJC_CLASSES, (f)->b.loc, __VA_ARGS__)

typedef struct Thunk {
    const Dcl *decl;
    LwForeignShape shape;
    TlFuncRef native;
    const IrSig *swift;          /* the signature of `native` */
} Thunk;

/* ---- The Swift function ---- */

static bool describe(LwFn *f, const Dcl *d, Thunk *t) {
    static const uint8_t entries[DCL_KIND_COUNT] = {[DCL_INIT] = TL_ENTRY_INIT, [DCL_DEINIT] = TL_ENTRY_DEALLOC};
    *t = (Thunk){.decl = d, .native = {.decl = d, .entry = (TlEntry)entries[d->kind]}};
    if (!lw_foreign_shape(f, (TlFuncRef){.decl = d, .entry = TL_ENTRY_OBJC, .foreign = true}, &t->shape)) return false;
    t->swift = tl_sig_of(f->cx, t->native);
    if (!t->swift) return ft_refuse(f, UNKNOWN, "the signature of a method is not known");
    if (t->shape.sig->generics != t->swift->generics) return ft_refuse(f, BUG, "the thunk of a method has other type parameters");
    uint32_t extra = (t->shape.error_at != UINT32_MAX) + (t->shape.handler_at != UINT32_MAX);
    uint32_t own = t->swift->param_count - (t->swift->caller_iso ? 1u : 0u);
    return own + extra == t->shape.sig->param_count || ft_refuse(f, BUG, "the thunk of a method has other parameters");
}

/* The arguments for the Swift function out of the parameters of the function being made. */
static bool swift_args(LwFn *f, const Thunk *t, LwVal **out) {
    uint32_t first = t->swift->caller_iso ? 1u : 0u, n = 0;
    LwVal *args = ONE_NEW_N(f->cx->arena, LwVal, t->swift->param_count + 1);
    for (uint32_t i = 0; i < t->shape.sig->param_count; i++) {
        if (i != t->shape.error_at && i != t->shape.handler_at) args[n++] = lw_taken_param(f, i);
    }
    for (uint32_t i = 0; i < n; i++) {
        const Ty *to = t->swift->params[first + i].ty;
        if (t->shape.is_c && args[i].v && args[i].v->ty == to) continue;
        args[i] = lw_from_objc(f, args[i], to);
        if (lw_failed(args[i], to)) return false;
    }
    *out = args;
    return true;
}

/* Lowered types are their own lowered types, so this can stand for the formal result. */
static const Ty *result_type(LwFn *f, const IrSig *sig) {
    if (sig->result_count == 1) return sig->results[0].ty;
    TyElem *elems = ONE_NEW_N(f->cx->arena, TyElem, sig->result_count + 1);
    for (uint32_t i = 0; i < sig->result_count; i++) elems[i] = (TyElem){.type = sig->results[i].ty};
    return ty_tuple(f->cx, elems, sig->result_count);
}

/* Goes on where the function returned. If it threw, `failed` has the error as its parameter. */
static bool call_swift(LwFn *f, const Thunk *t, LwJump *failed, LwVal *out) {
    IrFunc *func = lw_func(f, t->native);
    LwVal *args;
    if (!func || !swift_args(f, t, &args)) return false;
    const GenSig *generics = func->sig->generics;
    const LwCallee callee = {.func = irb_func_ref(&f->b, func), .sig = func->sig, .pattern = tl_exact(),
                             .subs = generics ? ty_substs_identity(f->cx, generics) : NULL};
    uint32_t count = func->sig->param_count - (func->sig->caller_iso ? 1u : 0u);
    bool throws = func->sig->error != NULL;
    if (throws) {
        const Ty *any_error = lw_any_error(f);
        if (!any_error) return false;
        irb_param(&f->b, failed->block, any_error, false, IR_OWNED);
        lw_push_error_target(f, failed, any_error);
    }
    bool ok = lw_apply(f, &callee, args, count, NULL, throws, result_type(f, func->sig), lw_want(LW_OWNED), out);
    if (throws) lw_pop_error_target(f);
    return ok;
}

/* ---- Isolation ---- */

/* Where a check reports from: the word of an accessor, and the body of a class that gets an init from nobody. */
static SrcLoc written_at(const Dcl *d) {
    if (d->kind == DCL_ACCESSOR && d->acc_ast && d->acc_ast->loc.line) return d->acc_ast->loc;
    const Dcl *cls = d->kind == DCL_INIT && !d->ast ? d->parent : NULL;
    return cls && cls->kind == DCL_CLASS && cls->ast && cls->ast->as.type_decl.open.line ? cls->ast->as.type_decl.open : d->loc;
}

/* Objective-C knows no actors. A method of a global actor that is awaited goes there before it touches its arguments; any
 * other one can only make sure that it was called there, which Swift 6 asks for. An actor's own methods are always
 * awaited and go there themselves. */
static bool enter_actor(LwFn *f, const Dcl *d) {
    const bool async = f->func->sig->async;
    if (d->kind == DCL_DEINIT || (!async && !one_has_6(f->cx->options, "DynamicActorIsolation"))) return true;
    const DclIso iso = dcl_isolation(f->cx, d);
    if (iso.kind == DCL_ISO_UNKNOWN) return ft_refuse(f, UNKNOWN, "the isolation of a method is not known");
    if (iso.kind != DCL_ISO_GLOBAL_ACTOR) return true;
    if (!async) return lw_check_executor(f, iso, NULL, written_at(d));
    const uint32_t mark = one_mark(f->cx);
    lw_hop(f, iso, NULL);
    return one_clean_since(f->cx, mark);
}

/* ---- Errors ---- */

/* The setter of what an autoreleasing pointer points to: its only property that can be set. */
static const Dcl *pointer_setter(LwFn *f) {
    const Dcl *pointer = dcl_known(f->cx, DCL_K_AUTORELEASING_POINTER);
    DclList members;
    if (pointer && dcl_members(f->cx, pointer, &members)) {
        for (uint32_t i = 0; i < members.count; i++) {
            const Dcl *d = members.items[i];
            const Dcl *set = d->kind == DCL_VAR ? dcl_accessor(f->cx, d, DCL_SET) : NULL;
            if (set) return set;
        }
    }
    ft_refuse(f, UNKNOWN, "it is not known how to give an error to Objective-C");
    return NULL;
}

static bool give_error(LwFn *f, LwVal pointer, LwVal error) {
    const Ty *slot = ty_optional(f->cx, lw_known_type(f, DCL_K_NSERROR));
    LwVal object = lw_error_to_nserror(f, lw_plain(lw_borrowed(f, error)));
    const Dcl *setter = pointer_setter(f);
    if (!object.v || !setter) return false;
    LwVal args[2] = {fr_some(f, slot, object), pointer}, nothing;
    return args[0].v && lw_call_decl(f, setter, ty_nominal_substs(f->cx, pointer.v->ty, f->sig), args, 2,
                                     lw_want(LW_ANY), &nothing);
}

/* The caller may pass no pointer: then nobody wants to know. */
static bool store_error(LwFn *f, LwVal maybe, LwVal error) {
    LwOpened o;
    LwJump after = lw_jump_here(f);
    if (!lw_open_optional(f, maybe, &o)) return false;
    LwScope scope = lw_scope(f);
    if (!give_error(f, lw_own(f, o.payload), error)) return false;
    lw_end_scope(f, scope);
    lw_go(f, &after, NULL, 0);
    irb_at(&f->b, o.none);
    lw_go(f, &after, NULL, 0);
    irb_at(&f->b, after.block);
    return true;
}

/* What the thunk gives when the Swift function returned nothing: that it did not fail, if it can. */
static LwVal success(LwFn *f, const Ty *type, bool ok) {
    if (ty_wrapped(f->cx, type)) return fr_none(f, type);
    const Ty *core = lw_core_type(f, type);
    if (!core) return lw_plain(NULL);
    return lw_plain(lw_wrap_core(f, type, irb_int(&f->b, core, ok ? -1 : 0)));
}

/* ---- A call that returns ---- */

static bool give_back(LwFn *f, const Thunk *t, LwVal v) {
    const IrSig *sig = t->shape.sig;
    if (!irb_reachable(&f->b) || !sig->result_count) return lw_return(f, lw_plain(NULL));
    const Ty *type = sig->results[0].ty;
    if (t->shape.is_c && t->swift->result_count && v.v && v.v->ty == type) return lw_return(f, v);
    v = t->swift->result_count ? lw_to_objc(f, v, type) : success(f, type, true);
    return !lw_failed(v, type) && lw_return(f, v);
}

/* Where an error of the Swift function goes. */
static LwJump way_out(LwFn *f, const Thunk *t) { return t->swift->error ? lw_jump_here(f) : (LwJump){0}; }

static bool sync_body(LwFn *f, const Thunk *t) {
    LwVal v = lw_plain(NULL);
    LwJump failed = way_out(f, t);
    LwScope scope = lw_scope(f);
    if (!enter_actor(f, t->decl) || !call_swift(f, t, &failed, &v) || !give_back(f, t, v)) return false;
    lw_end_scope(f, scope);
    if (!failed.used) return true;
    irb_at(&f->b, failed.block);
    if (t->shape.error_at == UINT32_MAX) return ft_refuse(f, BUG, "a method that throws has no place for its error");
    LwVal error = lw_own(f, failed.block->params.items[0]);
    if (!store_error(f, lw_param(f, t->shape.error_at), error)) return false;
    v = success(f, t->shape.sig->results[0].ty, false);
    return v.v && lw_return(f, v);
}

/* ---- A call that a completion handler ends ---- */

/* Part `i` of the result; the whole keeps it alive. */
static LwVal part_of(LwFn *f, LwVal whole, uint32_t i, uint32_t count) {
    if (count == 1 || !whole.v) return whole;
    return lw_plain(irb_elem(&f->b, lw_borrowed(f, whole), i));
}

static LwVal nothing_in(LwFn *f, const Ty *type) {
    if (ty_wrapped(f->cx, type)) return fr_none(f, type);
    return lw_plain(irb_builtin(&f->b, "zeroInitializer", NULL, type, NULL, 0));
}

/* Exactly one of result and error is there. */
static bool call_handler(LwFn *f, const Thunk *t, const LwVal *result, LwVal error) {
    LwVal block = lw_param(f, t->shape.handler_at);
    const IrSig *sig = block.v->ty->as.lfunc;
    uint32_t count = sig->param_count - (t->swift->error ? 1u : 0u);
    if (result && count != t->swift->result_count) return ft_refuse(f, BUG, "a completion handler takes other values");
    LwVal *args = ONE_NEW_N(f->cx->arena, LwVal, sig->param_count + 1);
    for (uint32_t i = 0; i < count; i++) {
        const Ty *to = sig->params[i].ty;
        args[i] = result ? lw_to_objc(f, part_of(f, *result, i, count), to) : nothing_in(f, to);
        if (lw_failed(args[i], to)) return false;
    }
    if (t->swift->error) {
        const Ty *to = sig->params[count].ty;
        args[count] = result ? fr_none(f, to) : fr_some(f, to, lw_error_to_nserror(f, error));
        if (lw_failed(args[count], to)) return false;
    }
    uint32_t mark = one_mark(f->cx);
    lw_apply_c(f, lw_borrowed(f, block), sig, NULL, args, sig->param_count);
    return one_clean_since(f->cx, mark);
}

static bool task_body(LwFn *f, const Thunk *t) {
    LwVal v = lw_plain(NULL);
    LwJump failed = way_out(f, t);
    LwScope scope = lw_scope(f);
    if (!enter_actor(f, t->decl) || !call_swift(f, t, &failed, &v)) return false;
    if (irb_reachable(&f->b) && !call_handler(f, t, &v, lw_plain(NULL))) return false;
    if (!lw_return(f, lw_plain(NULL))) return false;
    lw_end_scope(f, scope);
    if (!failed.used) return true;
    irb_at(&f->b, failed.block);
    return call_handler(f, t, NULL, lw_own(f, failed.block->params.items[0])) && lw_return(f, lw_plain(NULL));
}

/* The function that the task runs: `made` with everything that Objective-C passed behind it. */
static IrFunc *task_function(LwFn *f, const Thunk *t, const IrSig *made) {
    const IrSig *given = t->shape.sig;
    if (made->param_count || made->result_count || !made->async) {
        ft_refuse(f, UNKNOWN, "the library starts the task of a method in another way");
        return NULL;
    }
    IrSlotTy *params = ONE_NEW_N(f->cx->arena, IrSlotTy, given->param_count + 1);
    for (uint32_t i = 0; i < given->param_count; i++) {
        params[i] = given->params[i];
        if (params[i].conv == IR_IN_OWNED) params[i].conv = IR_IN_GUARANTEED;
    }
    IrSig sig = *made;
    sig.rep = IR_REP_THIN;
    sig.generics = given->generics;
    sig.params = params;
    sig.param_count = given->param_count;
    IrFunc *func = lw_helper(f, "task", ir_sig(f->cx, &sig));
    if (!func) return NULL;
    LwFn *inner = lw_begin(f->m, func, f->b.loc);
    bool ok = task_body(inner, t);
    return lw_end(inner) && ok ? func : NULL;
}

static bool async_body(LwFn *f, const Thunk *t) {
    const Dcl *run = dcl_known(f->cx, DCL_K_RUN_BRIDGED_ASYNC);
    const Ty *type = run ? dcl_type(f->cx, run) : NULL;
    if (!ty_is(type, TY_FUNC) || type->as.func.param_count != 1) {
        return ft_refuse(f, UNKNOWN, "the library function that starts the task of a method is not known");
    }
    const Ty *body = lw_type(f, type->as.func.params[0].type);
    if (!ty_is(body, TY_LFUNC)) return ft_refuse(f, UNKNOWN, "the library starts the task of a method in another way");
    IrFunc *func = task_function(f, t, body->as.lfunc);
    if (!func) return false;
    const uint32_t count = t->shape.sig->param_count;
    const Substs *subs = func->sig->generics ? ty_substs_identity(f->cx, func->sig->generics) : NULL;
    IrValue **held = ONE_NEW_N(f->cx->arena, IrValue *, count + 1);
    for (uint32_t i = 0; i < count; i++) held[i] = lw_forward(f, lw_taken_param(f, i));
    LwVal nothing, closure = lw_own(f, irb_partial_apply(&f->b, irb_func_ref(&f->b, func), subs, NULL, held, count,
                                                         body->as.lfunc, false));
    return lw_call_decl(f, run, NULL, &closure, 1, lw_want(LW_ANY), &nothing) && lw_return(f, lw_plain(NULL));
}

/* ---- The request ---- */

bool lw_make_objc_thunk(IrModule *m, RqItem *item) {
    const Dcl *d = item->key.decl;
    const IrSig *sig = tl_sig_of(m->cx, (TlFuncRef){.decl = d, .entry = TL_ENTRY_OBJC, .foreign = true});
    if (!sig) return one_refuse(m->cx, ONE_LOWER, ONE_WHY_UNKNOWN, ONE_CAP_OBJC_CLASSES, item->loc,
                                "the signature of a method for Objective-C is not known");
    IrFunc *func = ir_find_func(m, item->symbol);
    if (!func) func = ir_func(m, item->symbol, item->link.linkage, sig, d);
    func->is_thunk = true;
    LwFn *f = lw_begin(m, func, item->loc);
    Thunk t;
    bool ok = describe(f, d, &t) && (t.shape.handler_at != UINT32_MAX ? async_body(f, &t) : sync_body(f, &t));
    return lw_end(f) && ok;
}

bool lw_make_cdecl_thunk(IrModule *m, const Dcl *d) {
    OneCx *cx = m->cx;
    const TlFuncRef cref = {.decl = d, .entry = TL_ENTRY_SELF, .foreign = true};
    const TlFuncRef sref = {.decl = d, .entry = TL_ENTRY_SELF};
    const char *symbol = sym_func(cx, cref);
    const IrSig *csig = tl_sig_of(cx, cref);
    SymLink link;
    if (!symbol || !csig || !sym_link(cx, cref, &link))
        return one_refuse(cx, ONE_LOWER, ONE_WHY_UNKNOWN, ONE_CAP_C_INTEROP, d->loc,
                          "the signature of a @_cdecl function is not known");
    if (ir_find_func(m, symbol)) return true;
    IrFunc *func = ir_func(m, symbol, link.linkage, csig, d);
    if (!func) return false;
    func->is_thunk = true;
    func->file = d->file;
    LwFn *f = lw_begin(m, func, d->loc);
    const IrSig *ssig = tl_sig_of(cx, sref);
    if (!ssig || ssig->error || ssig->async || ssig->generics || ssig->param_count != csig->param_count) {
        lw_end(f);
        return one_refuse(cx, ONE_LOWER, ONE_WHY_UNKNOWN, ONE_CAP_C_INTEROP, d->loc,
                          "unsupported @_cdecl function signature");
    }
    Thunk t = {
        .decl = d,
        .shape = {.sig = csig, .self_at = UINT32_MAX, .error_at = UINT32_MAX, .handler_at = UINT32_MAX, .is_c = true},
        .native = sref,
        .swift = ssig,
    };
    bool ok = sync_body(f, &t);
    return lw_end(f) && ok;
}
