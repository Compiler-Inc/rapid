/*
 * lw_convert.c: conversions with a few instructions of their own: to a superclass, between metatypes, to AnyHashable,
 * between Double and CGFloat, in and out of `some P`, and of thrown errors.
 *
 * Those of Optionals are in lw_optional.c, of tuples in lw_tuple.c, of existentials in lw_exist.c, of collections in
 * lw_collection.c, of weak references in lw_assign.c.
 */
#include "lw_cast.h"

/* Proposed for lw.h (REVIEW_BUILDERS.md, P21); these lines go when they are there. */
bool lw_erase(LwFn *f, const TtExpr *e, const Ty *concrete, const Ty *exist, const Conf *const *confs, uint32_t count,
              LwWant want, LwVal *out);
LwVal lw_same_ref(LwFn *f, LwVal v, IrOp op, IrAttrs at);

static bool refuse(LwFn *f, OneWhy why, OneCap cap, const char *what) {
    return lw_refuse(f, why, cap, f->b.loc, "%s", what);
}

/* ---- Classes and their types ---- */

bool lw_conv_upcast(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const Ty *lowered = lw_type(f, e->ty);
    if (!lw_expr(f, e->as.convert.expr, lw_want(want.use == LW_IGNORE ? LW_IGNORE : LW_ANY), out)) return false;
    if (!out->v || out->v->ty == lowered) return true;
    if (out->v->is_addr) return refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_CLASSES, "a class instance that is no reference");
    *out = lw_same_ref(f, *out, IR_UPCAST_OP, (IrAttrs){.ty = lowered});
    return true;
}

bool lw_conv_upcast_meta(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    LwWant inner = lw_want(want.use == LW_IGNORE ? LW_IGNORE : LW_ANY);
    inner.pattern = tl_opaque();
    if (!lw_expr(f, e->as.convert.expr, inner, out) || !out->v) return out->v || want.use == LW_IGNORE;
    const Ty *lowered = tl_lower(f->cx, e->ty, tl_opaque());
    if (out->v->is_addr || out->v->ty->meta != lowered->meta) {
        return refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_CLASSES, "a class metatype in another form");
    }
    if (out->v->ty != lowered) *out = lw_plain(irb_cast(&f->b, IR_UPCAST_OP, out->v, lowered));
    return true;
}

/* The metatype is one class and nothing else: a protocol of Swift would add its table. */
static bool is_only_a_class(LwFn *f, const Ty *meta) {
    if (ty_is(meta, TY_METATYPE)) return !ty_is(meta->as.inner, TY_EXIST) && ty_is_class(f->cx, meta->as.inner, f->sig);
    if (!ty_is(meta, TY_EXIST_META) || !ty_is(meta->as.inner, TY_EXIST)) return false;
    const Ty *held = meta->as.inner;
    bool object = held->as.exist.any_object || held->as.exist.superclass;
    for (uint32_t i = 0; i < held->as.exist.proto_count; i++) {
        const Dcl *p = held->as.exist.protos[i];
        if (p->flags & DCL_F_MARKER) continue;
        if (!(p->flags & DCL_F_OBJC) && !dcl_foreign(f->cx, p)) return false;
        object = true;
    }
    return object;
}

/* P in `P.self`, for one protocol of Objective-C, or NULL. */
static const Dcl *is_only_a_protocol(LwFn *f, const Ty *meta) {
    if (!ty_is(meta, TY_METATYPE) || !ty_is(meta->as.inner, TY_EXIST)) return NULL;
    const Ty *t = meta->as.inner;
    if (t->as.exist.proto_count != 1 || t->as.exist.superclass) return NULL;
    const Dcl *p = t->as.exist.protos[0];
    return p->flags & DCL_F_OBJC || dcl_foreign(f->cx, p) ? p : NULL;
}

/* The class or protocol object that Objective-C knows. A class lives forever; a protocol counts its references. */
bool lw_conv_meta_to_object(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const TtExpr *value = e->as.convert.expr;
    if (want.use == LW_IGNORE) return lw_expr(f, value, want, out);
    const Dcl *protocol = is_only_a_protocol(f, value->ty);
    if (protocol) {
        if (!lw_expr(f, value, lw_want(LW_IGNORE), out)) return false;
        const Ty *object = lw_type(f, e->ty);
        IrInst *made = irb_inst(&f->b, IR_OBJC_PROTOCOL_OP, NULL, 0, &(IrAttrs){.decl = protocol}, &object, 1);
        if (!made) return false;
        *out = lw_own(f, irb_copy(&f->b, made->results[0]));
        return true;
    }
    if (!is_only_a_class(f, value->ty)) {
        return refuse(f, ONE_WHY_TODO, ONE_CAP_OBJC_CALLS, "a metatype as an object that is not of one class");
    }
    LwWant inner = lw_want(LW_ANY);
    inner.pattern = tl_opaque();
    if (!lw_expr(f, value, inner, out)) return false;
    IrValue *meta = out->v;
    if (meta->ty->meta != TY_META_OBJC) meta = irb_cast(&f->b, IR_THICK_TO_OBJC_META_OP, meta, value->ty);
    *out = lw_plain(irb_cast(&f->b, IR_METATYPE_TO_OBJECT_OP, meta, lw_type(f, e->ty)));
    return true;
}

/* ---- Calls of the library ---- */

bool lw_conv_hashable(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const TtExpr *value = e->as.convert.expr;
    const Dcl *func = dcl_known(f->cx, DCL_K_TO_ANY_HASHABLE);
    const GenSig *sig;
    const Substs *subs = NULL;
    if (func && dcl_sig(f->cx, func, &sig) && sig && sig->param_count == 1) {
        subs = e->as.convert.conf_count == sig->conf_count ? ty_substs_with(f->cx, sig, &value->ty, e->as.convert.confs)
                                                           : ty_substs(f->cx, sig, &value->ty, f->sig);
    }
    LwVal v;
    if (!subs) return refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_COLLECTIONS, "the function that makes an AnyHashable is not known");
    return lw_expr(f, value, lw_want(LW_BORROWED), &v) && lw_call_decl(f, func, subs, &v, 1, want, out);
}

/* Both have the same 64 bits here, but the call is what the other compiler writes. */
bool lw_conv_double_cgfloat(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const TtExpr *value = e->as.convert.expr;
    const Dcl *from = ty_decl(value->ty), *to = ty_decl(e->ty);
    const bool up = dcl_is_known(f->cx, from, DCL_K_DOUBLE) && dcl_is_known(f->cx, to, DCL_K_CGFLOAT);
    const bool down = dcl_is_known(f->cx, from, DCL_K_CGFLOAT) && dcl_is_known(f->cx, to, DCL_K_DOUBLE);
    LwVal v;
    if (!up && !down) return refuse(f, ONE_WHY_BUG, ONE_CAP_BASE, "a conversion between other types than Double and CGFloat");
    return lw_expr(f, value, lw_want(LW_ANY), &v) &&
           lw_call_decl(f, dcl_known(f->cx, up ? DCL_K_DOUBLE_TO_CGFLOAT : DCL_K_CGFLOAT_TO_DOUBLE), NULL, &v, 1, want, out);
}

/* ---- some P ----
 * Where the type may be looked through, both sides are lowered to the same type and nothing is to do. Elsewhere the
 * opaque one is memory of a size that is only known at run time, and the other one the view of it that knows more. One
 * that must be a class is a reference on both sides, and a type of it is a thick metatype. */

static IrValue *seen_as(LwFn *f, IrValue *addr, const Ty *lowered) {
    return addr->ty == lowered ? addr : irb_cast(&f->b, IR_UNCHECKED_ADDR_CAST_OP, addr, lowered);
}

/* Of an object or a metatype only the type changes. */
static bool same_pointer(LwFn *f, const Ty *to, LwVal *v) {
    const Ty *from = v->v && !v->v->is_addr ? v->v->ty : NULL;
    if (from && lw_class(f, from).single_ref && lw_class(f, to).single_ref) *v = lw_recast(f, *v, IR_UNCHECKED_REF_CAST_OP, to);
    else if (ty_is(from, TY_METATYPE) && ty_is(to, TY_METATYPE) && from->meta == to->meta) *v = lw_recast(f, *v, IR_UNCHECKED_BITCAST_OP, to);
    else return refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_OPAQUE, "it is not known how `some P` is held");
    return true;
}

bool lw_conv_to_opaque(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const TtExpr *value = e->as.convert.expr;
    const Ty *to = tl_lower(f->cx, e->ty, want.pattern);
    if (want.use == LW_IGNORE || tl_lower(f->cx, value->ty, want.pattern) == to) return lw_expr(f, value, want, out);
    TlClass c = lw_class(f, to);
    if (c.known && (c.single_ref || ty_is(to, TY_METATYPE))) {
        LwWant any = lw_want(LW_ANY);
        any.pattern = tl_opaque();
        return lw_expr(f, value, any, out) && same_pointer(f, to, out);
    }
    if (!c.known || !c.address_only) return refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_OPAQUE, "it is not known how `some P` is held");
    IrValue *memory = want.use == LW_INTO ? want.into : lw_temp(f, to);
    LwWant inner = lw_into(seen_as(f, memory, tl_lower(f->cx, value->ty, tl_opaque())));
    inner.pattern = tl_opaque();
    if (!lw_expr(f, value, inner, out)) return false;
    *out = want.use == LW_INTO ? lw_plain(NULL) : lw_own(f, memory);
    return true;
}

bool lw_conv_from_opaque(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const TtExpr *value = e->as.convert.expr;
    const Ty *to = tl_lower(f->cx, e->ty, tl_opaque());
    if (want.use == LW_IGNORE || tl_lower(f->cx, value->ty, want.pattern) == tl_lower(f->cx, e->ty, want.pattern)) {
        return lw_expr(f, value, want, out);
    }
    if (!lw_expr(f, value, lw_want(LW_ANY), out)) return false;
    if (out->v && out->v->is_addr) {
        IrValue *addr = seen_as(f, out->v, to);
        const bool ours = out->cleanup.index != 0;
        lw_cleanup_off(f, out->cleanup);
        *out = ours ? lw_own(f, addr) : lw_plain(addr);
    } else if (!same_pointer(f, to, out)) {
        return false;
    }
    if (to != tl_lower(f->cx, e->ty, want.pattern)) *out = lw_reabstract(f, *out, e->ty, tl_opaque(), want.pattern);
    return out->v != NULL;
}

/* ---- Thrown errors ---- */

bool lw_conv_error(LwFn *f, const TtExpr *e, LwWant want, LwVal *out) {
    const TtExpr *value = e->as.convert.expr;
    const Dcl *error = dcl_known(f->cx, DCL_K_ERROR);
    if (value->ty == e->ty) return lw_expr(f, value, want, out);
    if (ty_is(e->ty, TY_EXIST)) {
        const Conf *conf;
        if (!error || ty_conforms(f->cx, value->ty, error, f->sig, &conf) != TY_YES) {
            return refuse(f, ONE_WHY_UNKNOWN, ONE_CAP_ERRORS, "it is not known how a thrown type conforms to Error");
        }
        return lw_erase(f, value, value->ty, e->ty, &conf, 1, want, out);
    }
    LwVal v;
    return lw_expr(f, value, lw_want(LW_OWNED), &v) && lw_cast_value(f, v, value->ty, e->ty, false, want.pattern, out);
}
