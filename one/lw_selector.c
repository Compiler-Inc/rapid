/*
 * lw_selector.c: selectors, and members that an object may lack: optional requirements, and what is asked of an AnyObject.
 */
#include "lw_foreign.h"

/* rec_objc_name.c has the real one; to go when query_stubs.c has this line (REVIEW_BUILDERS.md, P24). */
__attribute__((weak)) const char *objc_selector(OneCx *cx, const Dcl *func) {
    (void)cx;
    (void)func;
    return NULL;
}

bool lw_expr_selector(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const char *text = objc_selector(f->cx, e->as.ref.decl);
    if (!text) return fr_refuse(f, UNKNOWN, "the selector of a method is not known");
    IrValue *name = lw_one(f, IR_OBJC_SELECTOR_OP, NULL, 0, (IrAttrs){.text = sv_from_cstr(text)});
    IrValue *selector = lw_wrap_core(f, lw_type(f, e->ty), name);
    if (!selector) return false;
    *out = lw_finish(f, lw_plain(selector), want);
    return true;
}

/* ---- Members that may be missing ---- */

typedef struct Member {
    const TtRef *ref;            /* with types that a function of its own can use */
    const Ty *type;              /* formal, without the Optional */
} Member;

static bool is_bare_any_object(const Ty *t) {
    return ty_is(t, TY_EXIST) && t->as.exist.any_object && !t->as.exist.proto_count && !t->as.exist.superclass;
}

/* Self as another function can have it: an opened protocol value is closed again. */
static bool close_self(LwFn *f, LwVal *self, const TtRef *ref, TtRef *out) {
    *out = *ref;
    out->base = NULL;
    const Ty *type = self->v->ty;
    if (!ty_is(type, TY_OPENED)) {
        if (is_bare_any_object(type)) out->subs = NULL;
        return true;
    }
    const Ty *exist = type->as.opened.exist;
    if (is_bare_any_object(exist)) {
        IrValue *object = lw_forward(f, *self);
        *self = lw_own(f, lw_one(f, IR_INIT_EXISTENTIAL_REF_OP, &object, 1, (IrAttrs){.ty = exist}));
        out->subs = NULL;
        return true;
    }
    if (!ref->subs || ref->subs->sig->conf_count != 1)
        return fr_refuse(f, TODO, "a generic requirement that may be missing");
    const Conf *of_exist = NULL;
    const Dcl *proto = dcl_nominal(f->cx, ref->decl);
    if (ty_conforms(f->cx, exist, proto, f->sig, &of_exist) != TY_YES) {
        return fr_refuse(f, UNKNOWN, "a protocol of Objective-C does not conform to itself");
    }
    IrValue *object = lw_forward(f, *self);
    *self = lw_own(f, lw_one(f, IR_INIT_EXISTENTIAL_REF_OP, &object, 1,
                             (IrAttrs){.ty = exist, .confs = ref->subs->confs, .conf_count = 1}));
    out->subs = ty_substs_with(f->cx, ref->subs->sig, &exist, &of_exist);
    return true;
}

/* The method with the object behind its parameters. That the object has it was found out when this closure was made. */
static bool method_body(LwFn *f, const Member *m, uint32_t count) {
    LwVal *args = ONE_NEW_N(f->cx->arena, LwVal, count + 1);
    for (uint32_t i = 0; i <= count; i++) args[i] = lw_param(f, i);
    const Ty *result = m->type->as.func.result;
    const LwForeignCall call = {.ref = m->ref, .can_throw = m->type->as.func.thrown != NULL, .result = result};
    LwVal v;
    return lw_apply_foreign(f, &call, args, count + 1, lw_want(LW_OWNED), &v) && lw_return(f, v);
}

static LwVal bind_method(LwFn *f, const Member *m, LwVal self) {
    const Ty *type = lw_type(f, m->type);
    const IrSig *made = type->as.lfunc;
    IrSlotTy *params = ONE_NEW_N(f->cx->arena, IrSlotTy, made->param_count + 1);
    for (uint32_t i = 0; i < made->param_count; i++) params[i] = made->params[i];
    bool trivial = lw_class(f, self.v->ty).trivial;
    params[made->param_count] = (IrSlotTy){.ty = self.v->ty, .conv = trivial ? IR_IN_TRIVIAL : IR_IN_GUARANTEED};
    IrSig sig = *made;
    sig.rep = IR_REP_THIN;
    sig.params = params;
    sig.param_count++;
    if (ty_is_dependent(type) || ty_is_dependent(self.v->ty)) {
        fr_refuse(f, TODO, "an optional method as a value in a generic function");
        return lw_plain(NULL);
    }
    IrFunc *func = lw_helper(f, "method", ir_sig(f->cx, &sig));
    if (!func) return lw_plain(NULL);
    LwFn *inner = lw_begin(f->m, func, f->b.loc);
    bool ok = method_body(inner, m, made->param_count);
    if (!lw_end(inner) || !ok) return lw_plain(NULL);
    IrValue *held = lw_forward(f, self);
    return lw_own(f, irb_partial_apply(&f->b, irb_func_ref(&f->b, func), NULL, NULL, &held, 1, made, false));
}

/* A C function, or a method with its object or class. */
bool lw_foreign_value(LwFn *f, const TtRef *ref, LwVal self, const Ty *formal, LwWant want, LwVal *out) {
    if (!ty_is(formal, TY_FUNC)) return fr_refuse(f, BUG, "a function as a value that has no function type");
    const TlFuncRef entry = lw_foreign_entry(f, ref);
    LwForeignShape shape;
    if (!lw_foreign_shape(f, entry, &shape)) return false;
    if (shape.self_at == UINT32_MAX) {
        IrFunc *func = lw_func(f, entry);
        if (!func) return false;
        *out = lw_function_as(f, lw_plain(irb_func_ref(&f->b, func)), lw_type(f, formal));
    } else {
        TtRef closed;
        if (!self.v) return fr_refuse(f, TODO, "a method of Objective-C as a value without an object");
        LwVal kept = lw_copy(f, self);
        if (!close_self(f, &kept, ref, &closed)) return false;
        const Member m = {.ref = &closed, .type = formal};
        *out = bind_method(f, &m, kept);
    }
    if (!out->v) return false;
    *out = lw_finish(f, *out, want);
    return true;
}

/* Asks the object; the builder goes on where it has the member. */
static bool ask(LwFn *f, const TtRef *ref, LwVal self, IrBlock **missing) {
    LwForeignShape shape;
    const char *selector = objc_selector(f->cx, ref->decl);
    if (!selector) return fr_refuse(f, UNKNOWN, "the selector of a method is not known");
    if (!lw_foreign_shape(f, lw_foreign_entry(f, ref), &shape)) return false;
    /* Probe the class object. The bound method still captures the Swift metatype. */
    if (ty_is(self.v->ty, TY_EXIST_META) && is_bare_any_object(self.v->ty->as.inner)) {
        const Ty *to = ty_metatype_as(f->cx, self.v->ty, TY_META_OBJC);
        self = lw_to_objc(f, self, to);
        if (!self.v) return false;
    }
    IrValue *object = lw_borrowed(f, self);
    IrSucc next[2] = {{.block = irb_block(&f->b), .first = 1}, {.block = irb_block(&f->b), .first = 1}};
    irb_param(&f->b, next[0].block, ty_lfunc(f->cx, shape.sig), false, IR_NONE);
    const IrAttrs at = {.decl = ref->decl, .sig = shape.sig, .text = sv_from_cstr(selector),
                        .succs = next, .succ_count = 2};
    irb_inst(&f->b, IR_DYNAMIC_METHOD_BR_OP, &object, 1, &at, NULL, 0);
    irb_at(&f->b, next[0].block);
    *missing = next[1].block;
    return true;
}

bool lw_optional_member(LwFn *f, const TtRef *ref, LwVal self, const Ty *formal, LwWant want, LwVal *out) {
    const Ty *whole = lw_type(f, formal), *inside = ty_wrapped(f->cx, formal);
    if (!inside || !self.v) return fr_refuse(f, BUG, "a member that may be missing is not Optional");
    if (!irb_reachable(&f->b)) { *out = lw_finish(f, lw_undef(f, whole), want); return true; }
    const bool is_method = ref->decl->kind != DCL_ACCESSOR;
    IrValue *memory = lw_temp(f, whole);
    IrBlock *missing, *after = irb_block(&f->b);
    if (!ask(f, ref, self, &missing)) return false;

    LwScope scope = lw_scope(f);
    LwVal v;
    if (is_method) {
        TtRef closed;
        LwVal kept = lw_copy(f, self);
        if (!close_self(f, &kept, ref, &closed)) return false;
        const Member m = {.ref = &closed, .type = inside};
        v = bind_method(f, &m, kept);
    } else {
        const LwForeignCall get = {.ref = ref, .result = inside};
        /* Bridging a getter's receiver can consume it. Keep its cleanup live on both branches. */
        LwVal borrowed = lw_plain(self.v);
        if (!lw_apply_foreign(f, &get, &borrowed, 1, lw_want(LW_OWNED), &v)) return false;
    }
    if (!v.v) return false;
    v = fr_some(f, whole, v);
    if (!v.v) return false;
    lw_put(f, v, memory);
    lw_end_scope(f, scope);
    irb_br(&f->b, after, NULL, 0);

    irb_at(&f->b, missing);
    scope = lw_scope(f);
    v = fr_none(f, whole);
    if (!v.v) return false;
    lw_put(f, v, memory);
    lw_end_scope(f, scope);
    irb_br(&f->b, after, NULL, 0);
    irb_at(&f->b, after);
    v = lw_own(f, lw_class(f, whole).address_only ? memory : irb_load(&f->b, memory, IR_F_TAKE));
    *out = lw_finish(f, v, want);
    return true;
}
