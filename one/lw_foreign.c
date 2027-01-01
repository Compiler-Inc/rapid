/*
 * lw_foreign.c: calls of C functions, Objective-C methods and blocks.
 *
 * Such a call is made in the types that C has. Arguments are evaluated and bridged one after the other, the method is
 * looked up when they are all there, and temporaries live until the call is over. `throws` stands for a pointer to an
 * NSError and a result that says whether to look at it, `async` for a block that gets the result.
 */
#include "ir_region.h"
#include "cbody.h"
#include "lw_foreign.h"
#include "lw_place.h"

#if defined(__has_include)
#if __has_include("sdk_image.h")
#include "sdk_image.h"
#define LW_HAS_SDK_IMAGE 1
#endif
#endif

#define NOWHERE UINT32_MAX

bool lw_library_literal(LwFn *f, TtExprKind kind, StrView text, DclKnown type, LwWant want, LwVal *out);

/* ---- What is called ---- */

static bool is_c(DclReach r) { return r == DCL_C || r == DCL_INLINE_C; }

bool lw_is_c_function(LwFn *f, const Dcl *d) {
#ifdef LW_HAS_SDK_IMAGE
    const struct SdkForeign *s = dcl_foreign(f->cx, d->kind == DCL_ACCESSOR ? d->parent : d);
    return s && s->kind == SDK_FOREIGN_FUNCTION;
#else
    (void)f;
    (void)d;
    return false;
#endif
}

bool lw_is_foreign_ref(LwFn *f, const TtRef *ref) {
    if (ref->dispatch == TT_OBJC || ref->dispatch == TT_OBJC_SUPER) return true;
    if (!ref->decl || ref->dispatch != TT_DIRECT) return false;
    DclReach reach = dcl_reach(f->cx, ref->decl);
    if (ref->decl->kind == DCL_INIT) {                       /* the inits of C structs are written by the importer */
        const Dcl *type = dcl_nominal(f->cx, ref->decl);
        if (is_c(reach)) return lw_is_c_function(f, ref->decl);
        return reach == DCL_OBJC && type && type->kind == DCL_CLASS;
    }
    return is_c(reach) || reach == DCL_OBJC;
}

bool lw_is_foreign_call(LwFn *f, const TtCall *c) {
    if (!c->value) return lw_is_foreign_ref(f, &c->callee);
    const Ty *t = c->value->ty;
    return ty_is(t, TY_FUNC) && (t->as.func.rep == TY_REP_BLOCK || t->as.func.rep == TY_REP_C);
}

/* A Swift function that Objective-C calls is the thunk; what a header declares has only one form. */
TlFuncRef lw_foreign_entry(LwFn *f, const TtRef *ref) {
    const Dcl *d = ref->decl, *entity = d->kind == DCL_ACCESSOR ? d->parent : d;
    TlFuncRef r = {.decl = d, .foreign = true};
    if (d->kind == DCL_INIT) r.entry = TL_ENTRY_INIT;
    else if (!dcl_foreign(f->cx, entity)) r.entry = TL_ENTRY_OBJC;
    return r;
}

/* ---- What a header says, and where the parameters are that Swift does not see ---- */

typedef struct Header {
    bool known;
    bool error_nonnull, error_zero, error_nonzero;
    const char *encoding;                                    /* the result comes first; NULL: not known */
} Header;

static Header read_header(LwFn *f, const Dcl *d) {
    Header h = {0};
#ifdef LW_HAS_SDK_IMAGE
    const struct SdkForeign *s = dcl_foreign(f->cx, d->kind == DCL_ACCESSOR ? d->parent : d);
    if (!s) return h;
    h = (Header){
        .known = true,
        .error_nonnull = (s->flags & SDK_FOREIGN_ERROR_NONNULL) != 0,
        .error_zero = (s->flags & SDK_FOREIGN_ERROR_ZERO) != 0,
        .error_nonzero = (s->flags & SDK_FOREIGN_ERROR_NONZERO) != 0,
        .encoding = s->encoding,
    };
#else
    (void)f;
    (void)d;
#endif
    return h;
}

static bool is_block(LwFn *f, const Ty *t) {
    const Ty *inner = ty_wrapped(f->cx, t) ? ty_wrapped(f->cx, t) : t;
    return ty_is(inner, TY_LFUNC) && inner->as.lfunc->rep == IR_REP_BLOCK;
}

bool lw_foreign_shape(LwFn *f, TlFuncRef func, LwForeignShape *out) {
    *out = (LwForeignShape){tl_sig_of(f->cx, func), NOWHERE, NOWHERE, NOWHERE, false};
    if (!out->sig) {
        const char *why = dcl_why(f->cx, func.decl);
        return fr_refuse(f, UNKNOWN, "%s", why && *why ? why : "the C signature of a function is not known");
    }
    bool async, throws;
    if (func.decl->kind == DCL_ACCESSOR) {
        async = (func.decl->flags & DCL_F_ASYNC) != 0;
        throws = (func.decl->flags & DCL_F_THROWS) != 0 && !async;
    } else {
        const Ty *type = dcl_type(f->cx, func.decl);
        async = ty_is(type, TY_FUNC) && type->as.func.async;
        throws = ty_is(type, TY_FUNC) && type->as.func.thrown && !async;
    }
    out->self_at = ir_sig_self(out->sig);
    if (lw_is_c_function(f, func.decl)) {
        out->is_c = true;
        return tl_c_self(f->cx, func.decl, &out->self_at) || fr_refuse(f, UNKNOWN, "%s", dcl_why(f->cx, func.decl));
    }
    uint32_t count = out->sig->param_count - (out->self_at == NOWHERE ? 0u : 1u);
    if ((async || throws) && !objc_added_place(f->cx, func.decl, async ? &out->handler_at : &out->error_at)) {
        return fr_refuse(f, UNKNOWN, "the place of an added parameter is not known");
    }
    if (async && (out->handler_at >= count || !is_block(f, out->sig->params[out->handler_at].ty))) {
        return fr_refuse(f, BUG, "the completion handler is not where the header says");
    }
    if (throws && (out->error_at >= count || out->sig->params[out->error_at].ty != lw_error_pointer(f))) {
        return fr_refuse(f, BUG, "the error pointer is not where the header says");
    }
    return true;
}

/* ---- Apply ---- */

/* The result points into self, which is alive during the call. From here on the pool keeps it. A class always lives. */
static void lend_until_pool(LwFn *f, const IrSig *sig, IrValue *const *args) {
    const uint32_t at = ir_sig_self(sig);
    if (at == NOWHERE || ty_is(args[at]->ty, TY_METATYPE)) return;
    (void)irb_inst(&f->b, IR_RETAIN_VALUE_OP, &args[at], 1, &(IrAttrs){0}, NULL, 0);
    (void)irb_inst(&f->b, IR_AUTORELEASE_OP, &args[at], 1, &(IrAttrs){0}, NULL, 0);
}

LwVal lw_apply_c(LwFn *f, IrValue *func, const IrSig *sig, const Substs *subs, LwVal *args, uint32_t count) {
    if (count != sig->param_count || sig->result_count > 1) {
        fr_refuse(f, BUG, "a call of C with the wrong number of arguments or results");
        return lw_plain(NULL);
    }
    IrValue **all = ONE_NEW_N(f->cx->arena, IrValue *, count + 1);
    all[0] = func;
    for (uint32_t i = 0; i < count; i++) {
        if (lw_failed(args[i], sig->params[i].ty)) {
            fr_refuse(f, BUG, "an argument of a call of C has another type than its parameter");
            return lw_plain(NULL);
        }
        all[i + 1] = sig->params[i].conv == IR_IN_OWNED ? lw_forward(f, args[i]) : lw_borrowed(f, args[i]);
    }
    IrValue *result = lw_one(f, IR_APPLY_OP, all, count + 1, (IrAttrs){.subs = subs});
    if (!result || !sig->result_count) return lw_plain(NULL);
    switch (sig->results[0].conv) {
    case IR_OUT_OWNED: case IR_OUT_AUTORELEASED: return lw_own(f, result);
    case IR_OUT_UNOWNED: return lw_own(f, irb_copy(&f->b, result));
    case IR_OUT_INNER_POINTER: lend_until_pool(f, sig, all + 1); return lw_plain(result);
    default: return lw_plain(result);
    }
}

/* ---- One call ---- */

typedef struct Call {
    LwFn *f;
    const TtRef *ref;            /* NULL: a function value */
    LwForeignShape shape;
    const IrSig *sig;            /* with the types of this call */
    const Substs *subs;
    LwVal *args;                 /* one per parameter of the signature */
    IrValue *func;               /* a function value */
    IrValue *receiver;           /* where the method is looked up; NULL: self */
    IrValue *lent;               /* a borrow that ends when the method has been looked up */
    const TtHop *hop;
    bool can_throw;
    const Ty *formal;            /* the result */
} Call;

/* Which parameter of C the formal one has. */
static uint32_t slot_of(const LwForeignShape *s, uint32_t formal) {
    if (s->is_c) return s->self_at <= formal ? formal + 1u : formal;       /* self counts as given and has no formal one */
    uint32_t first = s->error_at < s->handler_at ? s->error_at : s->handler_at;
    uint32_t second = s->error_at < s->handler_at ? s->handler_at : s->error_at;
    if (first <= formal) formal++;
    return second <= formal ? formal + 1u : formal;
}

static uint32_t formal_count(const Call *c) {
    const LwForeignShape *s = &c->shape;
    return c->sig->param_count - (s->error_at != NOWHERE) - (s->handler_at != NOWHERE) - (s->self_at != NOWHERE);
}

static bool is_bare_any_object(const Ty *t) {
    if (ty_is(t, TY_OPENED)) t = t->as.opened.exist;
    return ty_is(t, TY_EXIST) && t->as.exist.any_object && !t->as.exist.proto_count && !t->as.exist.superclass;
}

static bool any_object_sig(Call *c) {
    const TtRef *ref = c->ref;
    const IrSig *orig = c->shape.sig;
    if (!ref || ref->dispatch != TT_OBJC || (ref->base && !is_bare_any_object(ref->base->ty)) ||
        !dcl_may_lack(c->f->cx, ref->decl, ref->base ? ref->base->ty : NULL, c->f->sig) ||
        !orig->generics || orig->generics->param_count != 1 || c->shape.self_at == NOWHERE)
        return false;
    for (uint32_t i = 0; i < orig->param_count; i++)
        if (i != c->shape.self_at && ty_is_dependent(orig->params[i].ty)) return false;
    for (uint32_t i = 0; i < orig->result_count; i++)
        if (ty_is_dependent(orig->results[i].ty)) return false;
    const Ty *self_ty = ty_is(orig->params[c->shape.self_at].ty, TY_METATYPE)
        ? ty_metatype_as(c->f->cx, ty_metatype(c->f->cx, lw_any_object(c->f)), TY_META_OBJC)
        : lw_any_object(c->f);
    IrSlotTy *params = ONE_NEW_N(c->f->cx->arena, IrSlotTy, orig->param_count);
    for (uint32_t i = 0; i < orig->param_count; i++) params[i] = orig->params[i];
    params[c->shape.self_at].ty = self_ty;
    IrSig copy = *orig;
    copy.generics = NULL;
    copy.params = params;
    c->shape.sig = c->sig = ir_sig(c->f->cx, &copy);
    c->subs = NULL;
    return c->sig != NULL;
}

static bool start(Call *c, const Substs *subs) {
    LwFn *f = c->f;
    c->subs = c->shape.sig->generics ? subs : NULL;
    if (c->shape.sig->generics && !subs && !any_object_sig(c))
        return fr_refuse(f, BUG, "a generic function of a header without its types");
    if (!c->sig)
        c->sig = c->subs ? ir_sig_subst(f->cx, c->shape.sig, c->subs, f->sig) : c->shape.sig;
    if (!c->sig) return fr_refuse(f, UNKNOWN, "the C signature of a call is not known");
    c->args = ONE_NEW_N(f->cx->arena, LwVal, c->sig->param_count + 1);
    return true;
}

static bool set_arg(Call *c, uint32_t slot, LwVal v) {
    const Ty *to = c->sig->params[slot].ty;
    c->args[slot] = lw_to_objc(c->f, v, to);
    return !lw_failed(c->args[slot], to);
}

static bool look_up(Call *c) {
    LwFn *f = c->f;
    const TtRef *ref = c->ref;
    if (!ref) return true;
    const TlFuncRef entry = lw_foreign_entry(f, ref);
    if (c->shape.self_at == NOWHERE || c->shape.is_c) {
        IrFunc *func = lw_func(f, entry);
        if (func) c->func = irb_func_ref(&f->b, func);
        return func != NULL;
    }
    /* Not marked for Objective-C: `dynamic` alone means that a function of Swift can be replaced while the program runs. */
    const Dcl *entity = ref->decl->kind == DCL_ACCESSOR ? ref->decl->parent : ref->decl;
    if (!((ref->decl->flags | entity->flags) & DCL_F_OBJC) && !dcl_foreign(f->cx, entity)) {
        return fr_refuse(f, TODO, "a dynamic member that Objective-C does not know");
    }
    IrValue *self = c->receiver ? c->receiver : lw_borrowed(f, c->args[c->shape.self_at]);
    const char *selector = objc_selector(f->cx, ref->decl);
    const IrAttrs at = {.decl = ref->decl, .sig = c->shape.sig, .text = selector ? sv_from_cstr(selector) : sv_empty()};
    if (!selector) return fr_refuse(f, UNKNOWN, "the selector of a method is not known");
    c->func = lw_one(f, ref->dispatch == TT_OBJC_SUPER ? IR_OBJC_SUPER_METHOD_OP : IR_OBJC_METHOD_OP, &self, 1, at);
    if (c->lent) irb_end_borrow(&f->b, c->lent);
    return true;
}

static bool hop_there(Call *c) {
    if (!c->hop || !c->hop->needed) return true;
    LwVal actor = lw_plain(NULL);
    if (c->hop->actor && !lw_expr(c->f, c->hop->actor, lw_want(LW_BORROWED), &actor)) return false;
    lw_hop(c->f, c->hop->to, actor.v);
    return true;
}

static void hop_home(const Call *c) { if (c->hop && c->hop->needed) lw_hop_back(c->f); }

static LwVal apply(Call *c) {
    if (c->hop && c->hop->needed) ir_race_call(c->f->func, (IrRaceCall){.callee = c->func, .to = c->hop->to, .leaves = true});
    return lw_apply_c(c->f, c->func, c->sig, c->subs, c->args, c->sig->param_count);
}

/* The result in Swift's types, abstracted and put where it is wanted. */
static bool deliver(Call *c, LwVal v, LwWant want, LwVal *out) {
    LwFn *f = c->f;
    *out = lw_plain(NULL);
    if (ty_is_never(f->cx, c->formal)) {
        if (irb_reachable(&f->b)) irb_unreachable(&f->b);
        return true;
    }
    if (ty_is_void(c->formal)) return true;
    const Ty *exact = lw_type(f, c->formal), *wanted = lw_lowered(f, c->formal, want.pattern);
    v = lw_from_objc(f, v, exact);
    if (lw_failed(v, exact)) return false;
    if (wanted != exact) v = lw_reabstract(f, v, c->formal, tl_exact(), want.pattern);
    if (lw_failed(v, wanted)) return false;
    *out = lw_finish(f, v, want);
    return true;
}

static bool simple(Call *c, LwWant want, LwVal *out) {
    if (!hop_there(c) || !look_up(c)) return false;
    uint32_t mark = one_mark(c->f->cx);
    LwVal v = apply(c);
    if (!one_clean_since(c->f->cx, mark)) return false;
    hop_home(c);
    return deliver(c, v, want, out);
}

/* ---- Errors ---- */

/* The number inside a BOOL or bool, however many structs are around it. */
static IrValue *truth(LwFn *f, IrValue *v) {
    const Ty *int1 = ty_builtin(f->cx, "Int1");
    while (v->ty != int1) {
        DclList fields;
        const Dcl *d = ty_decl(v->ty);
        if (!d || d->kind != DCL_STRUCT || !dcl_fields(f->cx, d, &fields) || fields.count != 1) {
            fr_refuse(f, UNKNOWN, "a result that should say whether a call failed is no BOOL");
            return NULL;
        }
        v = irb_field(&f->b, v, fields.items[0]);
    }
    return v;
}

void lw_throw_nserror(LwFn *f, IrValue *memory) {
    LwScope scope = lw_scope(f);
    LwVal error = lw_nserror_to_error(f, lw_own(f, irb_load(&f->b, memory, IR_F_COPY)));
    const Ty *any_error = lw_any_error(f);
    if (error.v && any_error) lw_throw_new(f, error, any_error);
    lw_end_scope(f, scope);
}

/* The integer inside a scalar, enum, or raw-value wrapper struct, as a Builtin.IntN. */
static IrValue *scalar_int(LwFn *f, IrValue *v) {
    while (!ty_is(v->ty, TY_BUILTIN)) {
        DclList fields;
        const Dcl *d = ty_decl(v->ty);
        if (!d || d->kind != DCL_STRUCT || !dcl_fields(f->cx, d, &fields) || fields.count != 1) {
            fr_refuse(f, UNKNOWN, "a result that should say whether a call failed is no integer");
            return NULL;
        }
        v = irb_field(&f->b, v, fields.items[0]);
    }
    return v;
}

static bool is_int_enc(char c) {
    return c == 'C' || c == 's' || c == 'S' || c == 'i' || c == 'I' || c == 'l' || c == 'L' || c == 'q' || c == 'Q';
}

/* What tells of an error: false, true, zero, nonzero, nil, or non-nil *outError. */
typedef enum Sign { SIGN_FALSE, SIGN_TRUE, SIGN_ZERO, SIGN_NONZERO, SIGN_NIL, SIGN_ERROR, SIGN_UNKNOWN } Sign;

static Sign sign_of_error(const Call *c) {
    LwFn *f = c->f;
    const Header h = read_header(f, c->ref->decl);
    const char *types = h.known ? h.encoding : "B";          /* what is written in Swift gives a BOOL */
    const char result = types ? types[strspn(types, "rnNoORVAj")] : '\0';
    if (h.error_nonnull) return SIGN_ERROR;
    if (h.error_zero) {
        if (result == 'B' || result == 'c') return SIGN_FALSE;
        if (is_int_enc(result)) return SIGN_ZERO;
        if (result == '@' || result == '#' || result == '^' || result == '*') return SIGN_NIL;
        return SIGN_UNKNOWN;
    }
    if (h.error_nonzero) {
        if (result == 'B' || result == 'c') return SIGN_TRUE;
        if (is_int_enc(result)) return SIGN_NONZERO;
        return SIGN_UNKNOWN;
    }
    if (ty_is_void(c->formal)) return result == 'B' || result == 'c' ? SIGN_FALSE : SIGN_UNKNOWN;
    if (ty_wrapped(f->cx, c->formal)) return SIGN_ERROR;
    return ty_wrapped(f->cx, c->sig->results[0].ty) ? SIGN_NIL : SIGN_UNKNOWN;
}

/* Goes on where the call succeeded, with its result in *v. */
static bool part_errors(Call *c, Sign sign, IrValue *memory, LwVal *v) {
    LwFn *f = c->f;
    IrBlock *failed, *fine;
    IrValue *result = NULL;
    if (sign == SIGN_FALSE || sign == SIGN_TRUE) {
        IrValue *flag = truth(f, v->v);
        if (!flag) return false;
        fine = irb_block(&f->b);
        failed = irb_block(&f->b);
        irb_cond_br(&f->b, flag, sign == SIGN_FALSE ? fine : failed, sign == SIGN_FALSE ? failed : fine);
    } else if (sign == SIGN_ZERO || sign == SIGN_NONZERO) {
        IrValue *raw = scalar_int(f, v->v);
        if (!raw) return false;
        StrView bname = raw->ty->as.builtin;
        if (!sv_starts_with_cstr(bname, "Int")) {
            return fr_refuse(f, UNKNOWN, "a result that should say whether a call failed is no integer");
        }
        IrValue *zero = irb_int(&f->b, raw->ty, 0);
        IrValue *pair[2] = {raw, zero};
        IrValue *is_zero = irb_builtin(&f->b, one_printf(f->cx->arena, "cmp_eq_%.*s", (int)bname.len, bname.ptr),
                                       NULL, ty_builtin(f->cx, "Int1"), pair, 2);
        if (!is_zero) return false;
        result = lw_forward(f, *v);
        fine = irb_block(&f->b);
        failed = irb_block(&f->b);
        irb_cond_br(&f->b, is_zero, sign == SIGN_ZERO ? failed : fine, sign == SIGN_ZERO ? fine : failed);
    } else {
        LwOpened o;
        LwVal looked_at = sign == SIGN_NIL ? *v : lw_own(f, irb_load(&f->b, memory, IR_F_COPY));
        if (sign == SIGN_ERROR) result = lw_forward(f, *v);
        if (!lw_open_optional(f, looked_at, &o)) return false;
        if (sign == SIGN_NIL) result = o.payload;
        else irb_destroy(&f->b, o.payload);
        failed = sign == SIGN_NIL ? o.none : f->b.block;
        fine = sign == SIGN_NIL ? f->b.block : o.none;
    }
    irb_at(&f->b, failed);
    if ((sign == SIGN_ERROR || sign == SIGN_ZERO || sign == SIGN_NONZERO) && result) irb_destroy(&f->b, result);
    lw_throw_nserror(f, memory);
    irb_at(&f->b, fine);
    *v = result ? lw_own(f, result) : lw_plain(NULL);
    return true;
}

static bool throwing(Call *c, LwWant want, LwVal *out) {
    LwFn *f = c->f;
    Sign sign = sign_of_error(c);
    if (sign == SIGN_UNKNOWN) return fr_refuse(f, UNKNOWN, "it is not known how a method says that it failed");
    if (!c->can_throw) return fr_refuse(f, BUG, "a method that can fail is called as if it could not");
    const Ty *pointer = c->sig->params[c->shape.error_at].ty, *error = lw_known_type(f, DCL_K_NSERROR);
    if (!error) return false;
    error = ty_optional(f->cx, error);
    IrValue *memory = lw_temp(f, error);
    lw_put(f, fr_none(f, error), memory);
    lw_push_destroy_addr(f, memory);
    if (!hop_there(c) || !look_up(c)) return false;

    LwScope scope = lw_scope(f);
    uint32_t mark = one_mark(f->cx);
    LwVal address = lw_autoreleasing_pointer(f, memory, ty_wrapped(f->cx, pointer));
    c->args[c->shape.error_at] = fr_some(f, pointer, address);
    LwVal v = apply(c);
    if (!one_clean_since(f->cx, mark)) return false;
    IrValue *result = v.v ? lw_forward(f, v) : NULL;
    lw_end_scope(f, scope);                                  /* the variable now has the error */
    hop_home(c);
    if (!irb_reachable(&f->b)) return deliver(c, lw_undef(f, c->sig->results[0].ty), want, out);
    v = lw_own(f, result);
    return part_errors(c, sign, memory, &v) && deliver(c, v, want, out);
}

/* ---- Completion handlers ---- */

typedef struct Handler {
    const Ty *result, *lowered;  /* of the call */
    const IrSig *block;
    const Ty *continuation;      /* UnsafeContinuation<result, any Error or Never> */
    bool throws, err_first;
    bool flag_bool, flag_true;   /* completion block has a BOOL throw flag */
    uint32_t flag_at;            /* 0-based index of the BOOL flag in h->block->params */
} Handler;

static uint32_t handler_err_idx(const Handler *h) {
    return h->err_first ? 0u : h->block->param_count - 1u;
}

/* The parts of the result that the handler gets as parameters of their own. */
static uint32_t part_count(const Ty *t) { return ty_is(t, TY_TUPLE) ? t->as.tuple.count : 1u; }

static LwVal handler_result(LwFn *f, const Handler *h) {
    const uint32_t err_idx = h->throws ? handler_err_idx(h) : NOWHERE;
    const uint32_t flag_idx = h->flag_bool ? h->flag_at : NOWHERE;
    uint32_t *val_slots = ONE_NEW_N(f->cx->arena, uint32_t, h->block->param_count + 1u);
    uint32_t count = 0;
    for (uint32_t i = 0; i < h->block->param_count; i++) {
        if (i == err_idx || i == flag_idx) continue;
        val_slots[count++] = i + 1u; /* +1 skips block storage at param 0 */
    }
    if (ty_is_void(h->lowered)) {
        if (count != 0) {
            fr_refuse(f, BUG, "a completion handler gets another number of values than the call gives");
        }
        return lw_plain(NULL);
    }
    if (part_count(h->lowered) != count) {
        fr_refuse(f, BUG, "a completion handler gets another number of values than the call gives");
        return lw_plain(NULL);
    }
    if (!ty_is(h->lowered, TY_TUPLE)) return lw_from_objc(f, lw_taken_param(f, val_slots[0]), h->lowered);
    IrValue *whole = lw_temp(f, h->lowered);
    for (uint32_t i = 0; i < count; i++) {
        const Ty *part = h->lowered->as.tuple.elems[i].type;
        LwVal v = lw_from_objc(f, lw_taken_param(f, val_slots[i]), part);
        if (lw_failed(v, part)) return lw_plain(NULL);
        lw_put(f, v, irb_elem(&f->b, whole, i));
    }
    return lw_own(f, whole);
}

static bool resume(LwFn *f, DclKnown how, const Handler *h, IrValue *continuation, LwVal with) {
    const Dcl *func = dcl_known(f->cx, how);
    LwVal args[2] = {lw_plain(continuation), with}, nothing;
    return lw_call_decl(f, func, ty_substs_plain(f->cx, &h->result, 1), args, 2, lw_want(LW_IGNORE), &nothing);
}

/* The body of the block: hands the result or the error to the task that waits. */
static bool handler_body(LwFn *f, const Handler *h) {
    IrValue *storage = lw_param(f, 0).v;
    IrValue *place = irb_cast(&f->b, IR_PROJECT_BLOCK_STORAGE_OP, storage, h->continuation);
    IrValue *continuation = irb_load(&f->b, place, IR_F_COPY);
    LwJump done = lw_jump_here(f);
    if (h->throws) {
        const uint32_t err_slot = handler_err_idx(h) + 1u;
        LwOpened o;
        if (!lw_open_optional(f, lw_taken_param(f, err_slot), &o)) return false;
        LwScope scope = lw_scope(f);
        LwVal error = lw_nserror_to_error(f, lw_own(f, o.payload));
        if (!error.v || !resume(f, DCL_K_RESUME_UNSAFE_ERROR, h, continuation, error)) return false;
        lw_end_scope(f, scope);
        lw_go(f, &done, NULL, 0);
        irb_at(&f->b, o.none);
        if (h->flag_bool) {
            const Ty *bool_ty = lw_known_type(f, DCL_K_BOOL);
            const Ty *ns_err = lw_known_type(f, DCL_K_NSERROR);
            if (!bool_ty || !ns_err) return false;
            LwVal bval = lw_from_objc(f, lw_taken_param(f, h->flag_at + 1u), bool_ty);
            IrValue *flag = bval.v ? truth(f, bval.v) : NULL;
            if (!flag) return false;
            IrBlock *failed = irb_block(&f->b), *fine = irb_block(&f->b);
            irb_cond_br(&f->b, flag, h->flag_true ? failed : fine, h->flag_true ? fine : failed);
            irb_at(&f->b, failed);
            LwScope fscope = lw_scope(f);
            LwVal error = lw_nserror_to_error(f, fr_none(f, ty_optional(f->cx, ns_err)));
            if (!error.v || !resume(f, DCL_K_RESUME_UNSAFE_ERROR, h, continuation, error)) return false;
            lw_end_scope(f, fscope);
            lw_go(f, &done, NULL, 0);
            irb_at(&f->b, fine);
        }
    }
    LwScope scope = lw_scope(f);
    uint32_t mark = one_mark(f->cx);
    LwVal value = handler_result(f, h);
    if (!one_clean_since(f->cx, mark)) return false;
    if (!resume(f, h->throws ? DCL_K_RESUME_UNSAFE_THROWING : DCL_K_RESUME_UNSAFE, h, continuation, value)) return false;
    lw_end_scope(f, scope);
    lw_go(f, &done, NULL, 0);
    irb_at(&f->b, done.block);
    return lw_return(f, lw_plain(NULL));
}

static IrFunc *handler_function(LwFn *f, const Handler *h) {
    const IrSig *sig = lw_invoke_sig(f->cx, ty_block_storage(f->cx, h->continuation), h->block);
    IrFunc *func = lw_helper(f, "handler", sig);
    if (!func) return NULL;
    LwFn *inner = lw_begin(f->m, func, f->b.loc);
    bool ok = handler_body(inner, h);
    return lw_end(inner) && ok ? func : NULL;
}

static bool describe_handler(const Call *c, Handler *h) {
    LwFn *f = c->f;
    const Ty *type = c->sig->params[c->shape.handler_at].ty;
    if (ty_wrapped(f->cx, type)) type = ty_wrapped(f->cx, type);
    const Ty *result = c->formal, *failure = c->can_throw ? lw_any_error(f) : lw_known_type(f, DCL_K_NEVER);
    if (!failure) return false;
    *h = (Handler){.result = result, .lowered = lw_type(f, result), .block = type->as.lfunc, .throws = c->can_throw};
#ifdef LW_HAS_SDK_IMAGE
    if (c->ref && c->ref->decl) {
        const Dcl *entity = c->ref->decl->kind == DCL_ACCESSOR ? c->ref->decl->parent : c->ref->decl;
        const struct SdkForeign *sf = dcl_foreign(f->cx, entity);
        if (sf && (sf->flags & SDK_FOREIGN_HANDLER_UNSUPPORTED)) {
            return fr_refuse(f, TODO, "an async completion handler error convention is not supported");
        }
        if (sf && sf->encoding && *sf->encoding && sf->encoding[strspn(sf->encoding, "rnNoORVAj")] != 'v') {
            return fr_refuse(f, TODO, "an async method with a non-void Objective-C return type is not supported");
        }
        if (sf && (sf->flags & SDK_FOREIGN_HANDLER_ERR_FIRST)) h->err_first = true;
        if (c->can_throw && sf && (sf->flags & SDK_FOREIGN_HANDLER_FLAG_BOOL) &&
            ((sf->flags & SDK_FOREIGN_HANDLER_FLAG_NARG) || ty_is_void(h->lowered))) {
            h->flag_bool = true;
            h->flag_true = (sf->flags & SDK_FOREIGN_HANDLER_FLAG_TRUE) != 0;
            h->flag_at = !(sf->flags & SDK_FOREIGN_ERROR_PARAM) ? sf->error_param : 0u;
            const uint32_t err_idx = handler_err_idx(h);
            if (h->flag_at >= h->block->param_count || h->flag_at == err_idx) {
                return fr_refuse(f, BUG, "the completion handler flag parameter index is out of range");
            }
        }
    }
#endif
    h->continuation = lw_known_generic(f, DCL_K_UNSAFE_CONTINUATION, (const Ty *[]){result, failure}, 2);
    if (!h->continuation) return false;
    if (tl_lower(f->cx, result, tl_opaque()) != h->lowered) {
        return fr_refuse(f, TODO, "a completion handler that gets a function");
    }
    if (ty_is_dependent(result) || ty_is_dependent(type)) {
        return fr_refuse(f, TODO, "a completion handler whose types depend on a generic function");
    }
    return true;
}

static bool waiting(Call *c, LwWant want, LwVal *out) {
    LwFn *f = c->f;
    Handler h;
    if (!describe_handler(c, &h) || !hop_there(c) || !look_up(c)) return false;
    IrFunc *invoke = handler_function(f, &h);
    if (!invoke) return false;
    IrValue *memory = lw_temp(f, h.lowered);
    const uint32_t throws = h.throws ? IR_F_THROWS : 0u;
    IrValue *raw = lw_one(f, IR_GET_CONTINUATION_OP, &memory, 1, (IrAttrs){.ty = h.result, .flags = throws});
    LwScope scope = lw_scope(f);
    uint32_t mark = one_mark(f->cx);
    LwVal continuation = lw_plain(irb_struct(&f->b, h.continuation, &raw, 1));
    LwVal block = lw_plain(lw_stack_block(f, continuation, h.block, invoke));
    const Ty *slot = c->sig->params[c->shape.handler_at].ty;
    if (block.v && block.v->ty != slot) block = fr_some(f, slot, block);
    c->args[c->shape.handler_at] = block;
    apply(c);
    if (!one_clean_since(f->cx, mark)) return false;
    lw_end_scope(f, scope);

    bool reachable = irb_reachable(&f->b);
    IrSucc next[2] = {{.block = irb_block(&f->b), .first = 1}, {.first = 1}};
    IrValue *error = NULL;
    if (h.throws) {
        next[1].block = irb_block(&f->b);
        error = irb_param(&f->b, next[1].block, lw_any_error(f), false, IR_OWNED);
    }
    irb_inst(&f->b, IR_AWAIT_CONTINUATION_OP, &raw, 1,
             &(IrAttrs){.succs = next, .succ_count = h.throws ? 2 : 1, .flags = throws}, NULL, 0);
    if (h.throws && reachable) {
        irb_at(&f->b, next[1].block);
        scope = lw_scope(f);
        lw_hop_back(f);
        lw_throw_new(f, lw_own(f, error), error->ty);
        lw_end_scope(f, scope);
    }
    irb_at(&f->b, reachable ? next[0].block : NULL);
    lw_hop_back(f);
    if (ty_is_void(c->formal)) { *out = lw_plain(NULL); return true; }
    bool stays = lw_class(f, h.lowered).address_only;
    LwVal v = lw_own(f, stays ? memory : irb_load(&f->b, memory, IR_F_TAKE));
    if (tl_lower(f->cx, c->formal, want.pattern) != h.lowered) return fr_refuse(f, TODO, "an awaited function");
    *out = lw_finish(f, v, want);
    return true;
}

static bool finish(Call *c, LwWant want, LwVal *out) {
    if (c->shape.handler_at != NOWHERE) return waiting(c, want, out);
    if (c->shape.error_at != NOWHERE) return throwing(c, want, out);
    return simple(c, want, out);
}

/* ---- Receivers ---- */

/* The object that an init fills: of the class that `metatype` has at run time. */
static LwVal allocate(LwFn *f, IrValue *metatype) {
    const Ty *cls = metatype->ty->as.inner;
    return lw_own(f, lw_one(f, IR_ALLOC_REF_DYNAMIC_OP, &metatype, 1, (IrAttrs){.ty = cls, .flags = IR_F_OBJC}));
}

static LwVal class_object(LwFn *f, LwVal metatype, const Ty *cls) {
    const Ty *to = ty_metatype_as(f->cx, ty_metatype(f->cx, metatype.v ? metatype.v->ty->as.inner : cls), TY_META_OBJC);
    return metatype.v ? lw_to_objc(f, metatype, to) : lw_plain(irb_metatype(&f->b, to));
}

/* `base`: self as Swift has it, a metatype for an init that allocates. Empty if the tree did not mention one. */
static bool set_receiver(Call *c, LwVal base) {
    LwFn *f = c->f;
    uint32_t at = c->shape.self_at;
    if (at == NOWHERE) {
        return !base.v || ty_is(base.v->ty, TY_METATYPE) ||
               fr_refuse(f, TODO, "a C function that is imported as a method");
    }
    const Ty *slot = c->sig->params[at].ty;
    bool is_meta_base = base.v && (ty_is(base.v->ty, TY_METATYPE) || ty_is(base.v->ty, TY_EXIST_META));
    bool is_init = c->ref->decl->kind == DCL_INIT && !ty_is(slot, TY_METATYPE);
    if (is_init && c->ref->allocating) {
        LwVal cls = class_object(f, base, slot);
        return cls.v && set_arg(c, at, allocate(f, cls.v));
    }
    /* A selector found through AnyClass names a declaring class but receives the actual class object. */
    bool dynamic_class = ty_is(slot, TY_METATYPE) && slot->meta == TY_META_OBJC && base.v &&
                         ty_is(base.v->ty, TY_EXIST_META) && is_bare_any_object(base.v->ty->as.inner) &&
                         c->ref->dispatch == TT_OBJC && dcl_may_lack(f->cx, c->ref->decl, base.v->ty, f->sig);
    if (dynamic_class || (is_meta_base && !ty_is(slot, TY_METATYPE) && !ty_is(slot, TY_EXIST_META))) {
        LwVal cls = class_object(f, base, slot);
        if (!cls.v) return false;
        IrValue *as_obj = irb_cast(&f->b, IR_UNCHECKED_BITCAST_OP, lw_borrowed(f, cls), slot);
        c->args[at] = lw_plain(as_obj);
        return as_obj != NULL;
    }
    if (base.v) return set_arg(c, at, base);
    if (!ty_is(slot, TY_METATYPE)) return fr_refuse(f, BUG, "a method is called on nothing");
    c->args[at] = lw_plain(irb_metatype(&f->b, slot));
    return true;
}

/* A call through super starts to look in the superclass of the class whose method this is. So the instruction needs self as
 * that class, below the conversion to the superclass. */
static bool super_receiver(Call *c, const TtExpr *base, LwVal *out) {
    LwFn *f = c->f;
    const TtExpr *own = base;
    while (own->kind == TT_E_CONVERT && (own->as.convert.how == TT_C_UPCAST || own->as.convert.how == TT_C_UPCAST_META)) {
        own = own->as.convert.expr;
    }
    if (own == base) return fr_refuse(f, UNKNOWN, "a call through super on something else than self");
    if (!lw_expr(f, own, lw_want(LW_BORROWED), out)) return false;
    c->receiver = lw_borrowed(f, *out);
    if (ty_is(c->receiver->ty, TY_METATYPE)) {
        *out = class_object(f, *out, NULL);
        c->receiver = out->v;
    }
    return true;
}

/* lw_init.c hands a call of super.init back with a placeholder as its base: the object is taken out of its variable when
 * the arguments are there. The type it wants for that is the superclass; the lookup needs the class below. */
bool lw_init_self(LwFn *f, const Ty *formal, LwVal *out);
__attribute__((weak)) bool lw_init_self(LwFn *f, const Ty *formal, LwVal *out) {
    (void)formal;
    *out = lw_plain(NULL);
    return fr_refuse(f, TODO, "a call of self.init or super.init");
}

static bool is_late_self(const TtExpr *base) { return base && base->kind == TT_E_PLACEHOLDER && !base->as.hole; }

static bool take_self(Call *c, const Ty *formal, LwVal *out) {
    if (!lw_init_self(c->f, formal, out)) return false;
    if (c->ref->dispatch != TT_OBJC_SUPER) return true;
    /* above the superclass there is the class of this init */
    const IrInst *def = out->v->def;
    if (!def || def->op != IR_UPCAST_OP) return fr_refuse(c->f, BUG, "super.init without the class that calls it");
    c->lent = irb_borrow(&c->f->b, out->v);
    c->receiver = irb_cast(&c->f->b, IR_UNCHECKED_REF_CAST_OP, c->lent, def->operands[0]->ty);
    return true;
}

/* ---- For the rest of lowering ---- */

static bool start_ref(Call *c) {
    return lw_foreign_shape(c->f, lw_foreign_entry(c->f, c->ref), &c->shape) && start(c, c->ref->subs);
}

/* The same where self is there already, as the superclass: the class below it is what the tree says in front of `super`. */
static bool class_below(Call *c, LwVal self) {
    LwFn *f = c->f;
    const TtExpr *own = c->ref->base;
    while (own && own->kind == TT_E_CONVERT &&
           (own->as.convert.how == TT_C_UPCAST || own->as.convert.how == TT_C_UPCAST_META)) own = own->as.convert.expr;
    if (!self.v || !own || own == c->ref->base) return fr_refuse(f, UNKNOWN, "an accessor of super on something else than self");
    const Ty *type = lw_type(f, own->ty);
    if (ty_is(type, TY_SELF)) type = type->as.inner;
    if (!ty_is(type, TY_METATYPE)) {
        c->receiver = irb_cast(&f->b, IR_UNCHECKED_REF_CAST_OP, lw_borrowed(f, self), type);
        return c->receiver != NULL;
    }
    const Ty *cls = ty_is(type->as.inner, TY_SELF) ? type->as.inner->as.inner : type->as.inner;
    const Ty *to = ty_metatype_as(f->cx, ty_metatype(f->cx, cls), TY_META_OBJC);
    c->receiver = irb_cast(&f->b, IR_UNCHECKED_BITCAST_OP, lw_borrowed(f, class_object(f, self, NULL)), to);
    return c->receiver != NULL;
}

bool lw_apply_foreign(LwFn *f, const LwForeignCall *call, LwVal *args, uint32_t count, LwWant want, LwVal *out) {
    Call c = {.f = f, .ref = call->ref, .hop = call->hop, .can_throw = call->can_throw, .formal = call->result};
    if (!start_ref(&c)) return false;
    uint32_t formals = formal_count(&c);
    if (count != formals && count != formals + 1) return fr_refuse(f, BUG, "wrong number of arguments for a foreign call");
    for (uint32_t i = 0; i < formals; i++) if (!set_arg(&c, slot_of(&c.shape, i), args[i])) return false;
    const LwVal self = count > formals ? args[formals] : lw_plain(NULL);
    if (call->ref->dispatch == TT_OBJC_SUPER && call->ref->decl->kind == DCL_ACCESSOR && !class_below(&c, self)) return false;
    return set_receiver(&c, self) && finish(&c, want, out);
}

/* The observation context identifies a registration by address. The
 * initial observation can run synchronously and compare that very same
 * address before registration returns. No pointee is accessed here. */
static bool observer_context(const Call *c, const TtExpr *arg) {
    if (!c->ref || !c->ref->decl || c->shape.is_c) return false;
    while (arg->kind == TT_E_CONVERT && arg->as.convert.how == TT_C_WRAP) arg = arg->as.convert.expr;
    if (arg->kind != TT_E_CONVERT || arg->as.convert.how != TT_C_INOUT_TO_PTR) return false;
    OneCx *cx = c->f->cx;
    const Dcl *d = c->ref->decl;
    if (!dcl_foreign(cx, d) || !dcl_is_known(cx, dcl_nominal(cx, d), DCL_K_NSOBJECT)) return false;
    const char *selector = objc_selector(cx, d);
    return selector && (!strcmp(selector, "addObserver:forKeyPath:options:context:") ||
                        !strcmp(selector, "removeObserver:forKeyPath:context:"));
}

static bool eval_args(Call *c, const TtCall *call) {
    LwFn *f = c->f;
    uint32_t n = call->arg_count;
    if (n != formal_count(c)) return fr_refuse(f, BUG, "a call of C with the wrong number of arguments");
    LwPlace **late = ONE_NEW_N(f->cx->arena, LwPlace *, n + 1);
    for (uint32_t k = 0; k < n; k++) {
        uint32_t i = call->order ? call->order[k] : k, slot = i < n ? slot_of(&c->shape, i) : 0;
        const TtExpr *e = i < n ? call->args[i].expr : NULL;
        if (!e || call->args[i].kind == TT_ARG_PACK || e->kind == TT_E_INOUT) {
            return fr_refuse(f, BUG, "an argument that C cannot get");
        }
        if (lw_is_late_pointer(e)) {
            late[i] = lw_late_pointer_place(f, e);
            if (!late[i]) return false;
            continue;
        }
        LwVal v;
        LwUse use = c->sig->params[slot].conv == IR_IN_OWNED ? LW_OWNED : LW_BORROWED;
        if (!lw_expr(f, e, lw_want(use), &v) || !set_arg(c, slot, v)) return false;
    }
    for (uint32_t i = 0; i < n; i++) {
        LwVal v;
        if (!late[i]) continue;
        const TtExpr *arg = call->args[i].expr;
        if (i + 1 == n && observer_context(c, arg)) {
            LwPlace *root = late[i];
            while (root->kind == PLACE_STRUCT_PART || root->kind == PLACE_TUPLE_PART) root = root->base;
            const bool bare = root->is_bare;
            if (root->kind == PLACE_MEMORY || root->kind == PLACE_FIELD) root->is_bare = true;
            const bool opened = lw_late_pointer_open(f, arg, late[i], &v);
            root->is_bare = bare;
            if (!opened) return false;
        } else if (!lw_late_pointer_open(f, arg, late[i], &v)) return false;
        if (!set_arg(c, slot_of(&c->shape, i), v)) return false;
    }
    return true;
}

static bool call_value(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const TtCall *call = &e->as.call;
    Call c = {.f = f, .hop = &call->hop, .can_throw = call->can_throw, .formal = e->ty};
    LwVal func;
    if (!lw_expr(f, call->value, lw_want(LW_BORROWED), &func)) return false;
    c.func = lw_borrowed(f, func);
    if (!c.func || !ty_is(c.func->ty, TY_LFUNC)) return fr_refuse(f, BUG, "what is called is no function");
    c.shape = (LwForeignShape){c.func->ty->as.lfunc, NOWHERE, NOWHERE, NOWHERE, false};
    return start(&c, NULL) && eval_args(&c, call) && finish(&c, want, out);
}

/* The scope of the call is open: lw_expr_call has made it. */
bool lw_call_foreign(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const TtCall *call = &e->as.call;
    if (call->value) return call_value(f, e, want, out);
    const TtRef *ref = &call->callee;
    const bool late = is_late_self(ref->base);
    if (ref->decl->kind == DCL_INIT && !ref->allocating && !late) {
        return fr_refuse(f, TODO, "self.init or super.init of an Objective-C class outside of an init");
    }
    Call c = {.f = f, .ref = ref, .hop = &call->hop, .can_throw = call->can_throw, .formal = e->ty};
    if (!start_ref(&c)) return false;
    LwVal self = lw_plain(NULL);
    if (ref->base && !late && ref->dispatch == TT_OBJC_SUPER) {
        if (!super_receiver(&c, ref->base, &self)) return false;
    } else if (ref->base && !late && !lw_expr(f, ref->base, lw_want(LW_BORROWED), &self)) return false;
    if (!eval_args(&c, call) || (late && !take_self(&c, ref->base->ty, &self))) return false;
    return set_receiver(&c, self) && finish(&c, want, out);
}

/* ---- Variables and constants of headers ---- */

/* The type C has for a value: what a C function that gives it returns. */
static const Ty *foreign_type(LwFn *f, const Ty *formal) {
    if (ty_is(formal, TY_FUNC)) return lw_type(f, formal);
    /* A fixed-size array is imported as a tuple. C cannot return an array,
     * so check the element representation and keep its contiguous storage. */
    if (ty_is(formal, TY_TUPLE) && formal->as.tuple.count) {
        const Ty *element = formal->as.tuple.elems[0].type;
        const Ty *type = lw_type(f, formal);
        const TlClass held = lw_class(f, type);
        bool same = held.known && held.trivial;
        for (uint32_t i = 1; same && i < formal->as.tuple.count; ++i)
            same = formal->as.tuple.elems[i].type == element;
        if (same && foreign_type(f, element) == lw_type(f, element)) return type;
    }
    const TyFunc getter = {.result = formal, .rep = TY_REP_C, .escaping = true};
    const IrSig *sig = tl_sig_of_value(f->cx, ty_func(f->cx, &getter), tl_exact());
    if (sig && sig->result_count == 1) return sig->results[0].ty;
    fr_refuse(f, UNKNOWN, "the C type of a variable is not known");
    return NULL;
}

static IrValue *global_address(LwFn *f, const Dcl *var) {
    const char *symbol = sym_foreign(f->cx, var);
    const Ty *type = foreign_type(f, dcl_type(f->cx, var));
    if (!type) return NULL;
    if (!symbol || lw_is_c_function(f, var)) { fr_refuse(f, UNKNOWN, "the name of a C variable is not known"); return NULL; }
    IrLinkage linkage = IR_EXTERNAL;
#ifdef LW_HAS_SDK_IMAGE
    const struct SdkForeign *s = dcl_foreign(f->cx, var);
    if (s && (s->flags & SDK_FOREIGN_WEAK_IMPORT)) linkage = IR_EXTERNAL_WEAK;
#endif
    return irb_global_addr(&f->b, ir_global(f->m, symbol, linkage, type, var), false);
}

#ifdef LW_HAS_SDK_IMAGE
/* A macro or enumerator has no memory. */
static IrValue *number(LwFn *f, const Ty *t, const struct SdkForeign *s) {
    const Ty *core = lw_core_type(f, t);
    if (!core) return NULL;
    const StrView name = core->as.builtin;
    if (!sv_starts_with_cstr(name, "FPIEEE")) {
        if (s->value_kind == 1) return lw_wrap_core(f, t, irb_int(&f->b, core, s->int_value));
        fr_refuse(f, UNKNOWN, "a constant of a header is no integer, but its type is");
        return NULL;
    }
    const double wide = s->value_kind == 1 ? (double)s->int_value : s->float_value;
    const float narrow = (float)wide;
    uint64_t bits = 0;
    uint32_t low;
    if (sv_eq_cstr(name, "FPIEEE64")) memcpy(&bits, &wide, sizeof wide);
    else if (sv_eq_cstr(name, "FPIEEE32")) { memcpy(&low, &narrow, sizeof low); bits = low; }
    else { fr_refuse(f, TODO, "a constant of a header with an unusual number type"); return NULL; }
    return lw_wrap_core(f, t, irb_float(&f->b, core, bits));
}
#endif

#ifdef LW_HAS_SDK_IMAGE
/* A second enumerator with the value of a case is a constant of the enum that means this case. */
static bool is_same_case(OneCx *cx, const Dcl *the_case, const struct SdkForeign *s) {
    const struct SdkForeign *c = dcl_foreign(cx, the_case);
    return c && c->value_kind == 1 && s->value_kind == 1 && c->int_value == s->int_value;
}

/* The struct that importing makes around the codes of an error has a constant for each code, under the name of the case. */
static bool is_code_of_error(OneCx *cx, const Dcl *var) {
    const struct SdkForeign *around = var->parent->kind == DCL_STRUCT ? dcl_foreign(cx, var->parent) : NULL;
    const Dcl *type = ty_decl(dcl_type(cx, var));
    return around && around->kind == SDK_FOREIGN_ERROR_ENUM && (var->flags & DCL_F_STATIC) && type &&
           type->kind == DCL_ENUM && type->parent == var->parent;
}

/* The constant for the domain that the same struct has. Stock's getter reads the C variable that the attribute of the enum
 * names, and so does this: *domain is that variable, or NULL when `var` is something else. False: a refusal. */
static bool domain_of_error(LwFn *f, const Dcl *var, const Dcl **domain) {
    const struct SdkForeign *s = dcl_foreign(f->cx, var), *around;
    const Dcl *string = dcl_known(f->cx, DCL_K_STRING);
    DclList types;
    *domain = NULL;
    if (!s || s->kind || !(var->flags & DCL_F_STATIC) || !var->parent || var->parent->kind != DCL_STRUCT) return true;
    around = dcl_foreign(f->cx, var->parent);
    if (!around || around->kind != SDK_FOREIGN_ERROR_ENUM || !string || ty_decl(dcl_type(f->cx, var)) != string) return true;
    for (uint32_t i = 0; dcl_member_types(f->cx, var->parent, &types) && i < types.count; i++) {
        const struct SdkForeign *codes = types.items[i]->kind == DCL_ENUM ? dcl_foreign(f->cx, types.items[i]) : NULL;
        if (!codes || codes->kind != SDK_FOREIGN_ERROR_ENUM || !codes->str_value || !codes->str_value[0]) continue;
        const Dcl *named = dcl_library_c_decl(f->cx, types.items[i], sv_from_cstr(codes->str_value));
        if (named && named->kind == DCL_VAR && dcl_type(f->cx, named) == dcl_type(f->cx, var)) return *domain = named, true;
        break;
    }
    return fr_refuse(f, UNKNOWN, "the variable that holds the domain of an error is not known"), false;
}

static IrValue *enumerator(LwFn *f, const Dcl *var, const Ty *t, const struct SdkForeign *s) {
    const Dcl *type = ty_decl(t);
    DclList cases;
    if (!type || type->kind != DCL_ENUM) return number(f, t, s);
    for (uint32_t i = 0; dcl_cases(f->cx, type, &cases) && i < cases.count; i++) {
        const Dcl *c = cases.items[i];
        if (s->kind ? is_same_case(f->cx, c, s) : sv_eq(c->name, var->name)) return irb_enum(&f->b, t, c, NULL);
    }
    fr_refuse(f, UNKNOWN, "which case of an enum a constant of a header is");
    return NULL;
}
#endif

#ifdef LW_HAS_SDK_IMAGE
static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* A header-defined static const aggregate whose exact bytes are stored in str_value as hex. */
static IrValue *constant_bytes(LwFn *f, const Dcl *var, const Ty *t, const struct SdkForeign *s) {
    const char *hex = s->str_value;
    const size_t n = hex ? strlen(hex) : 0;
    if (!n || (n & 1) || n / 2 != s->size) {
        fr_refuse(f, UNKNOWN, "a constant of a header with invalid aggregate bytes");
        return NULL;
    }
    const uint32_t count = (uint32_t)(n / 2);
    const TlInfo *info = tl_info(f->cx, t, NULL);
    if (!info || !info->is.known || !info->fixed || info->size != count) {
        fr_refuse(f, UNKNOWN, "the layout of a header constant does not match its bytes");
        return NULL;
    }
    uint8_t *bytes = ONE_NEW_N(f->m->cx->arena, uint8_t, count);
    for (uint32_t i = 0; i < count; i++) {
        const int hi = hex_digit(hex[2 * i]), lo = hex_digit(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) {
            fr_refuse(f, UNKNOWN, "a constant of a header with invalid hex bytes");
            return NULL;
        }
        bytes[i] = (uint8_t)((hi << 4) | lo);
    }
    const char *sym = var->image_id
        ? one_printf(f->m->cx->arena, "l_c.const.%u", var->image_id)
        : one_printf(f->m->cx->arena, "l_c.const.%s", s->c_name);
    IrGlobal *g = ir_global(f->m, sym, IR_PRIVATE, t, var);
    if (!g) return NULL;
    if (!g->is_static) {
        g->is_static = g->is_let = true;
        g->is_declaration = false;
        g->bytes = bytes;
        g->byte_count = count;
    }
    return irb_load(&f->b, irb_global_addr(&f->b, g, false), IR_F_COPY);
}
#endif

/* True: *out is the value of a constant without memory, or a refusal. */
static bool is_number(LwFn *f, const Dcl *var, const Ty *type, LwVal *out) {
#ifdef LW_HAS_SDK_IMAGE
    const struct SdkForeign *s = dcl_foreign(f->cx, var);
    if (s && (s->kind == SDK_FOREIGN_ENUM_CASE || (!s->kind && is_code_of_error(f->cx, var)))) {
        *out = lw_plain(enumerator(f, var, type, s));
        return true;
    }
    /* A constant that a header defines has no symbol that we could be sure of. */
    const bool defined = s && s->kind == SDK_FOREIGN_GLOBAL && (s->flags & SDK_FOREIGN_INLINE_ONLY) && s->value_kind;
    if (!s || (s->kind != SDK_FOREIGN_CONSTANT && !defined)) return false;
    if (s->value_kind == 1 || s->value_kind == 2) *out = lw_plain(number(f, type, s));
    else if (s->value_kind == 4) *out = lw_plain(constant_bytes(f, var, type, s));
    else if (s->value_kind != 3) fr_refuse(f, UNKNOWN, "a constant of a header without a value");
    else if (!lw_library_literal(f, TT_E_STRING, sv_from_cstr(s->str_value), DCL_K_STRING, lw_want(LW_OWNED), out)) *out = lw_plain(NULL);
    return true;
#else
    (void)f;
    (void)var;
    (void)type;
    (void)out;
    return false;
#endif
}

bool lw_c_global_read(LwFn *f, const Dcl *var, LwWant want, LwVal *out) {
#ifdef LW_HAS_SDK_IMAGE
    const Dcl *domain;
    *out = lw_plain(NULL);
    if (!domain_of_error(f, var, &domain)) return false;
    if (domain) var = domain;
#endif
    const Ty *formal = dcl_type(f->cx, var), *type = lw_type(f, formal);
    *out = lw_plain(NULL);
    if (is_number(f, var, type, out)) {
        if (!out->v) return false;
    } else {
        IrValue *addr = global_address(f, var);
        if (!addr) return false;
        bool constant = (var->flags & DCL_F_LET) != 0;
        IrValue *open = constant ? addr : irb_begin_access(&f->b, addr, IR_ACCESS_READ, true);
        LwVal v = lw_own(f, irb_load(&f->b, open, IR_F_COPY));
        if (!constant) irb_end_access(&f->b, open);
        *out = lw_from_objc(f, v, type);
        if (lw_failed(*out, type)) return false;
    }
    if (tl_lower(f->cx, formal, want.pattern) != type) *out = lw_reabstract(f, *out, formal, tl_exact(), want.pattern);
    *out = lw_finish(f, *out, want);
    return true;
}

bool lw_c_global_write(LwFn *f, const Dcl *var, LwVal value) {
    IrValue *addr = global_address(f, var);
    if (!addr) return false;
    value = lw_to_objc(f, value, addr->ty);
    if (lw_failed(value, addr->ty)) return false;
    IrValue *owned = lw_forward(f, value), *open = irb_begin_access(&f->b, addr, IR_ACCESS_MODIFY, true);
    irb_store(&f->b, owned, open, IR_F_ASSIGN);
    irb_end_access(&f->b, open);
    return true;
}
