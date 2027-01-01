/*
 * tl_gap.c: why a signature is not known. Asked only after tl_sig_of or tl_sig_of_body gave NULL, for the refusal.
 */
#include "tl_priv.h"
#include "tt.h"

typedef struct Gap {
    OneCx *cx;
    const GenSig *sig;
    const char *what;                  /* the value that is looked at */
} Gap;

static const char *say(const Gap *g, const char *why) { return one_printf(g->cx->arena, "%s: %s", g->what, why); }

static const char *of_type(const Gap *g, const Ty *t, uint32_t depth);

/* A type that may be noncopyable: which part of `extension Box: Copyable where T: Copyable` is not known. */
static const char *of_copying(const Gap *g, const Ty *t, const Dcl *d) {
    OneCx *cx = g->cx;
    const Dcl *copyable = dcl_known(cx, DCL_K_COPYABLE);
    const DclConf *stated = NULL;
    const Conf *unused;
    if (!copyable) return say(g, "the protocol of types that can be copied is not found");
    if (!dcl_find_conformance(cx, d, copyable, &stated)) return say(g, one_printf(cx->arena, "whether a type can be copied: %s", dcl_why(cx, d)));
    for (uint32_t i = 0; i < t->as.nominal.arg_count; i++) {
        if (ty_conforms(cx, t->as.nominal.args[i], copyable, g->sig, &unused) == TY_CANNOT_TELL) return say(g, "whether the argument of a type can be copied");
    }
    if (!stated) return say(g, "whether a type can be copied: nothing is stated");
    if (stated->sig && stated->sig->param_count != t->as.nominal.arg_count) return say(g, "whether a type can be copied: the parameters of the extension");
    for (uint32_t i = 0; stated->sig && i < stated->sig->req_count; i++) {
        const GenReq *r = &stated->sig->reqs[i];
        if (r->kind == GEN_CONFORMS && ty_is(r->subject, TY_PARAM) &&
            ty_conforms(cx, t->as.nominal.args[r->subject->as.param.index], r->proto, g->sig, &unused) == TY_CANNOT_TELL) {
            return say(g, one_printf(cx->arena, "whether a type can be copied: requirement %u of the extension", i));
        }
    }
    return say(g, "whether a type can be copied");
}

static const char *of_fields(const Gap *g, const Ty *t, const Dcl *d, uint32_t depth) {
    OneCx *cx = g->cx;
    const char *where = d->image ? "of a library" : "of the source";
    DclList list;
    if (d->kind == DCL_STRUCT) {
        if (!dcl_fields(cx, d, &list)) return say(g, one_printf(cx->arena, "the stored properties of a struct %s: %s", where, dcl_why(cx, d)));
        for (uint32_t i = 0; i < list.count; i++) {
            const Ty *field = ty_of_member(cx, t, list.items[i], g->sig);
            DclStorage st;
            if (!ty_known(field)) return say(g, one_printf(cx->arena, "the type of a stored property %s: %s", where, dcl_why(cx, list.items[i])));
            if (!dcl_storage(cx, list.items[i], &st)) return say(g, one_printf(cx->arena, "the storage of a property %s", where));
            if (!st.is_ref && !tl_class(cx, field, g->sig).known) return of_type(g, field, depth + 1);
        }
        if (d->flags & DCL_F_NONCOPYABLE) return of_copying(g, t, d);
        return say(g, one_printf(cx->arena, "a struct %s", where));
    }
    if (d->kind != DCL_ENUM) return say(g, "a type that is no struct, enum or class");
    if (!dcl_cases(cx, d, &list)) return say(g, one_printf(cx->arena, "the cases of an enum %s: %s", where, dcl_why(cx, d)));
    const Substs *subs = t->as.nominal.arg_count ? ty_nominal_substs(cx, t, g->sig) : NULL;
    if (t->as.nominal.arg_count && !subs) return say(g, "the arguments of a generic enum");
    for (uint32_t i = 0; i < list.count; i++) {
        const DclParam *params;
        uint32_t count;
        if (!dcl_params(cx, list.items[i], &params, &count)) return say(g, one_printf(cx->arena, "the payload of a case %s: %s", where, dcl_why(cx, list.items[i])));
        for (uint32_t k = 0; k < count; k++) {
            const Ty *part = ty_subst(cx, params[k].type, subs, g->sig);
            if (!tl_class(cx, part, g->sig).known) return of_type(g, part, depth + 1);
        }
    }
    if (d->flags & DCL_F_NONCOPYABLE) return of_copying(g, t, d);
    return say(g, one_printf(cx->arena, "an enum %s", where));
}

static const char *of_type(const Gap *g, const Ty *t, uint32_t depth) {
    if (!t || !ty_known(t)) return say(g, "its type is not known");
    if (depth > 16) return say(g, "a type inside itself");
    switch (t->kind) {
    case TY_TUPLE:
        for (uint32_t i = 0; i < t->as.tuple.count; i++) {
            const Ty *e = t->as.tuple.elems[i].type;
            if (!tl_class(g->cx, e, g->sig).known) return of_type(g, e, depth + 1);
        }
        return say(g, "a tuple");
    case TY_NOMINAL: return of_fields(g, t, t->as.nominal.decl, depth);
    case TY_FUNC: return say(g, "the signature of a function value");
    case TY_PARAM:
    case TY_ASSOC:
    case TY_OPAQUE:
    case TY_OPENED:
    case TY_PACK_ELEMENT:
        if (!g->sig && tl_needs_sig(t)) return say(g, "a type parameter without a signature");
        return say(g, "whether an abstract type can be copied");
    case TY_BUILTIN: return say(g, "a builtin type");
    case TY_REF: return say(g, "how the object of a reference is counted");
    default: return say(g, "a type of another kind");
    }
}

/* NULL: this value is not the obstacle. */
static const char *of_value(OneCx *cx, const char *what, const Ty *t, const GenSig *sig) {
    const Gap g = {cx, sig, what};
    if (!t) return NULL;
    if (!ty_known(t)) return of_type(&g, t, 0);
    const Ty *plain = tl_without_self(cx, t);
    if (!ty_known(plain)) return say(&g, "the type of Self");
    if (!tl_class_outside(cx, plain, sig).known) return of_type(&g, plain, 0);
    if (!ty_known(tl_lower(cx, plain, (TlPattern){NULL, sig, false}))) return say(&g, ty_is(plain, TY_FUNC) ? "the signature of a function value" : "the lowered type");
    return NULL;
}

static const char *of_shape(OneCx *cx, const Dcl *d) {
    const GenSig *sig;
    const Dcl *entity = d->kind == DCL_ACCESSOR ? d->parent : d;
    const DclParam *params;
    uint32_t count;
    DclStorage st;
    if (!dcl_sig(cx, d, &sig)) return one_printf(cx->arena, "generic parameters: %s", dcl_why(cx, d));
    if (entity->parent && (dcl_is_type(entity->parent) || entity->parent->kind == DCL_PROTOCOL || entity->parent->kind == DCL_EXTENSION) &&
        !ty_known(dcl_self_type(cx, entity->parent))) return "the type of self";
    if (!ty_known(dcl_type(cx, entity))) return one_printf(cx->arena, "its type: %s", dcl_why(cx, entity));
    if (entity != d) {
        if (!dcl_storage(cx, entity, &st)) return one_printf(cx->arena, "its storage: %s", dcl_why(cx, entity));
        if ((d->flags & DCL_F_THROWS) && !ty_known(dcl_type(cx, d))) return "what the accessor throws";
    }
    if (dcl_isolation(cx, d).kind == DCL_ISO_UNKNOWN) return one_printf(cx->arena, "its isolation: %s", dcl_why(cx, entity));
    if (entity->kind != DCL_VAR && !dcl_params(cx, entity, &params, &count)) return one_printf(cx->arena, "its parameters: %s", dcl_why(cx, entity));
    return "its shape";
}

const char *tl_sig_gap(OneCx *cx, TlFuncRef f) {
    TlShape s;
    const char *gap = NULL;
    if (!f.decl) return "no declaration";
    if (!tl_shape(cx, f.decl, f.entry, f.index, &s)) return of_shape(cx, f.decl);
    for (uint32_t i = 0; i < s.params.count && !gap; i++) {
        const bool self = i + 1 == s.params.count && s.rep != IR_REP_THIN;
        gap = of_value(cx, self ? "self" : "a parameter", s.params.items[i].type, s.sig);
        const TlSlot *slot = &s.params.items[i];
        if (!gap && tl_needs_place(cx, slot, tl_class_outside(cx, slot->type, s.sig), s.sig) == TL_PLACE_UNKNOWN) {
            gap = self ? "self, which the result borrows from: it is not known if it goes by its address" : "a parameter that the result borrows from: it is not known if it goes by its address";
        }
    }
    if (!gap) gap = of_value(cx, "the result", s.result, s.sig);
    if (!gap && s.yields) gap = of_value(cx, "the yielded value", s.yield.type, s.sig);
    if (!gap) gap = of_value(cx, "the error", s.thrown, s.sig);
    return gap ? gap : f.entry == TL_ENTRY_WITNESS ? "a witness" : f.entry == TL_ENTRY_VTABLE_THUNK ? "an override" : "the whole";
}

const char *tl_sig_gap_of_body(OneCx *cx, const TtBody *body) {
    const char *gap = NULL;
    if (!ty_known(body->type) || !ty_is(body->type, TY_FUNC)) return "the type of a closure";
    const TyFunc *f = &body->type->as.func;
    for (uint32_t i = 0; i < f->param_count && !gap; i++) gap = of_value(cx, "a parameter of a closure", f->params[i].type, body->sig);
    if (!gap) gap = of_value(cx, "the result of a closure", f->result, body->sig);
    if (!gap) gap = of_value(cx, "the error of a closure", f->thrown, body->sig);
    for (uint32_t i = 0; i < body->capture_count && !gap; i++) gap = of_value(cx, "a capture", body->captures[i].type, body->sig);
    return gap ? gap : "the whole of a closure";
}
