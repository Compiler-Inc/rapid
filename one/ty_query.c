/*
 * ty_query.c: questions about one type.
 */
#include "ty_table.h"

bool ty_is_void(const Ty *t) { return ty_is(t, TY_TUPLE) && !t->as.tuple.count; }

const Dcl *ty_decl(const Ty *t) {
    if (ty_is(t, TY_SELF)) t = t->as.inner;
    return ty_is(t, TY_NOMINAL) ? t->as.nominal.decl : NULL;
}

bool ty_has_param_from(const Ty *t, uint32_t outer_depths) {
    if (!t || !(t->flags & TY_HAS_PARAM)) return false;
    switch (t->kind) {
    case TY_PARAM: return t->as.param.depth >= outer_depths;
    case TY_ASSOC: return ty_has_param_from(t->as.assoc.base, outer_depths);
    case TY_NOMINAL:
        for (uint32_t i = 0; i < t->as.nominal.arg_count; i++) {
            if (ty_has_param_from(t->as.nominal.args[i], outer_depths)) return true;
        }
        return false;
    case TY_TUPLE:
        for (uint32_t i = 0; i < t->as.tuple.count; i++) {
            if (ty_has_param_from(t->as.tuple.elems[i].type, outer_depths)) return true;
        }
        return false;
    case TY_FUNC:
        for (uint32_t i = 0; i < t->as.func.param_count; i++) {
            if (ty_has_param_from(t->as.func.params[i].type, outer_depths)) return true;
        }
        return ty_has_param_from(t->as.func.result, outer_depths) || ty_has_param_from(t->as.func.thrown, outer_depths);
    case TY_EXIST:
        if (ty_has_param_from(t->as.exist.superclass, outer_depths)) return true;
        for (uint32_t i = 0; i < t->as.exist.req_count; i++) {
            if (ty_has_param_from(t->as.exist.reqs[i].type, outer_depths)) return true;
        }
        return false;
    case TY_PACK:
        for (uint32_t i = 0; i < t->as.pack.count; i++) {
            if (ty_has_param_from(t->as.pack.elems[i], outer_depths)) return true;
        }
        return false;
    case TY_METATYPE:
    case TY_EXIST_META:
    case TY_PACK_EXPANSION:
    case TY_SELF: return ty_has_param_from(t->as.inner, outer_depths);
    case TY_REF: return ty_has_param_from(t->as.ref.type, outer_depths);
    default: return true;
    }
}

bool ty_is_never(OneCx *cx, const Ty *t) { return ty_is(t, TY_NOMINAL) && dcl_is_known(cx, ty_decl(t), DCL_K_NEVER); }

const Ty *ty_wrapped(OneCx *cx, const Ty *t) {
    return ty_is(t, TY_NOMINAL) && t->as.nominal.arg_count == 1 && dcl_is_known(cx, ty_decl(t), DCL_K_OPTIONAL)
               ? t->as.nominal.args[0] : NULL;
}

/* An existential with a Swift protocol carries a witness table next to the reference. */
static bool is_reference_existential(const Ty *t) {
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++)
        if (!(t->as.exist.protos[i]->flags & (DCL_F_OBJC | DCL_F_MARKER))) return false;
    return t->as.exist.any_object;
}

bool ty_is_class_in(OneCx *cx, const Ty *t, TyMachine *env) {
    TyMachine *m;
    const Ty *own;
    if (!t || !ty_known(t)) return false;
    t = ty_reduce_in(cx, t, env);
    switch (t->kind) {
    case TY_NOMINAL: return t->as.nominal.decl->kind == DCL_CLASS || t->as.nominal.decl->kind == DCL_ACTOR;
    case TY_SELF: return true;
    case TY_EXIST: return is_reference_existential(t);
    case TY_BUILTIN: return sv_eq_cstr(t->as.builtin, "NativeObject");
    case TY_PARAM: case TY_ASSOC: case TY_OPENED: case TY_OPAQUE: case TY_PACK_ELEMENT:
        return ty_home(cx, t, env, &m, &own) && ty_machine_is_class(cx, m, own);
    default: return false;
    }
}

bool ty_is_class(OneCx *cx, const Ty *t, const GenSig *sig) { return ty_is_class_in(cx, t, ty_machine(sig)); }

/* A protocol of Swift adds its table, a marker adds nothing. The superclass need not be one of Objective-C. */
bool ty_is_object_existential(const Ty *t) {
    if (!t || t->kind != TY_EXIST) return false;
    bool object = t->as.exist.any_object || t->as.exist.superclass;
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++) {
        const Dcl *p = t->as.exist.protos[i];
        if (!(p->flags & (DCL_F_MARKER | DCL_F_OBJC))) return false;
        object |= (p->flags & DCL_F_OBJC) != 0;
    }
    return object;
}

/* False: the class inherits itself, and whoever walks up from it would never arrive. The mark moves on at every power of
 * two, so a circle comes back to it wherever it starts. */
static bool has_root(OneCx *cx, const Dcl *cls) {
    const Dcl *mark = cls, *d = cls;
    for (uint32_t steps = 1, next = 1; d && !ty_name(cx, d)->has_root; steps++) {
        const Ty *super = NULL;
        if (!dcl_superclass(cx, d, &super) || (super && !ty_known(super))) return true;    /* and there the walk ends */
        d = ty_decl(super);
        if (d && d == mark) return false;
        if (steps == next) mark = d, next *= 2;
    }
    const Ty *super = NULL;
    for (d = cls; d && !ty_name(cx, d)->has_root; d = dcl_superclass(cx, d, &super) ? ty_decl(super) : NULL)
        ((TyName *)(uintptr_t)ty_name(cx, d))->has_root = true;
    return true;
}

static const Ty *declared_superclass(OneCx *cx, const Ty *t, TyMachine *env) {
    const Ty *super = NULL;
    if (t->as.nominal.decl->kind != DCL_CLASS) return NULL;
    if (!has_root(cx, t->as.nominal.decl)) return ty_unknown(cx);
    if (!dcl_superclass(cx, t->as.nominal.decl, &super)) return ty_unknown(cx);
    if (!super || !(super->flags & (TY_HAS_PARAM | TY_HAS_ASSOC))) return super;
    const Substs *subs = ty_nominal_substs_in(cx, t, env);
    return subs ? ty_subst_in(cx, super, subs, env) : ty_unknown(cx);
}

const Ty *ty_superclass_in(OneCx *cx, const Ty *t, TyMachine *env) {
    TyMachine *m;
    const Ty *own;
    if (!t || !ty_known(t)) return ty_unknown(cx);
    t = ty_reduce_in(cx, t, env);
    switch (t->kind) {
    case TY_NOMINAL: return declared_superclass(cx, t, env);
    case TY_SELF: return t->as.inner;
    case TY_EXIST: return t->as.exist.superclass;
    case TY_PARAM: case TY_ASSOC: case TY_OPENED: case TY_OPAQUE: case TY_PACK_ELEMENT:
        if (!ty_home(cx, t, env, &m, &own)) return ty_unknown(cx);
        own = ty_machine_superclass(cx, m, own);
        return own ? ty_from_home(cx, t, own, env) : NULL;
    case TY_UNKNOWN: return t;
    default: return NULL;
    }
}

const Ty *ty_superclass(OneCx *cx, const Ty *t, const GenSig *sig) { return ty_superclass_in(cx, t, ty_machine(sig)); }

const Substs *ty_nominal_substs_in(OneCx *cx, const Ty *t, TyMachine *env) {
    const GenSig *sig = NULL;
    if (ty_is(t, TY_SELF)) t = t->as.inner;
    if (!ty_is(t, TY_NOMINAL) || !dcl_sig(cx, t->as.nominal.decl, &sig) || !sig) return NULL;
    return sig->param_count == t->as.nominal.arg_count ? ty_substs_in(cx, sig, t->as.nominal.args, env) : NULL;
}

const Substs *ty_nominal_substs(OneCx *cx, const Ty *t, const GenSig *in) {
    return ty_nominal_substs_in(cx, t, ty_machine(in));
}

/* ---- Tuples ---- */

static StrView label_of(const Ty *tuple, uint32_t i) { return tuple->as.tuple.elems[i].label; }

/* Every element of `to` without a label, or with that of the element in its place. */
static bool in_place(const Ty *from, const Ty *to) {
    for (uint32_t i = 0; i < to->as.tuple.count; i++)
        if (label_of(to, i).len && !sv_eq(label_of(to, i), label_of(from, i))) return false;
    return true;
}

/* Measured: a label of `to` takes the element with the same one, wherever it is. What is left over goes in its order to the
 * others, but never one label to another: `(a: 1, 2, 3)` as (Int, a: Int, Int) is (2, a: 1, 3). */
const uint32_t *ty_tuple_order(OneCx *cx, const Ty *from, const Ty *to) {
    const uint32_t count = to->as.tuple.count;
    uint32_t *order = ONE_NEW_N(cx->arena, uint32_t, count + 1u), next = 0;
    const bool same = in_place(from, to);
    bool *taken = same ? NULL : ONE_NEW_N(cx->arena, bool, count + 1u);
    for (uint32_t i = 0; i < count; i++) {
        order[i] = same ? i : UINT32_MAX;
        for (uint32_t j = 0; !same && label_of(to, i).len && j < count; j++) {
            if (taken[j] || !sv_eq(label_of(from, j), label_of(to, i))) continue;
            order[i] = j;
            taken[j] = true;
            break;
        }
    }
    for (uint32_t i = 0; i < count; i++) {
        if (order[i] != UINT32_MAX) continue;
        while (taken[next]) next++;
        if (label_of(from, next).len && label_of(to, i).len) return NULL;
        order[i] = next++;
    }
    return order;
}

/* ---- Members ---- */

/* `base` as the type `owner`: itself or a superclass. NULL: it is neither. */
static const Ty *as_owner(OneCx *cx, const Ty *base, const Dcl *owner, const GenSig *in) {
    const Ty *t = ty_is(base, TY_SELF) ? base->as.inner : base;
    while (t && ty_known(t) && !(ty_is(t, TY_NOMINAL) && t->as.nominal.decl == owner)) t = ty_superclass(cx, t, in);
    return t && ty_known(t) ? t : NULL;
}

typedef struct SelfMapper { TyMapper map; const Ty *base; } SelfMapper;

static const Ty *replace_dynamic_self(OneCx *cx, TyMapper *m, const Ty *t) {
    (void)cx;
    return t->kind == TY_SELF ? ((const SelfMapper *)(const void *)m)->base : NULL;
}

const Ty *ty_replace_self(OneCx *cx, const Ty *t, const Ty *by, const GenSig *in) {
    SelfMapper self = {.map = {.leaf = replace_dynamic_self, .mask = TY_HAS_SELF, .env = ty_machine(in)}, .base = by};
    return ty_map(cx, &self.map, t);
}

/* What a value of the case carries: nothing, the one thing, or a tuple. NULL: not known. */
static const Ty *payload(OneCx *cx, const Dcl *the_case) {
    const DclParam *params;
    uint32_t count;
    if (!dcl_params(cx, the_case, &params, &count)) return NULL;
    if (count == 1) return params[0].type;
    TyElem *elems = ONE_NEW_N(cx->scratch, TyElem, count + 1);
    for (uint32_t i = 0; i < count; i++) elems[i] = (TyElem){.label = params[i].label, .type = params[i].type};
    return ty_tuple(cx, elems, count);
}

const Ty *ty_of_member(OneCx *cx, const Ty *base, const Dcl *d, const GenSig *in) {
    const Dcl *owner = d ? dcl_nominal(cx, d) : NULL;
    const GenSig *sig = NULL;
    const Ty *type = !d ? NULL : d->kind == DCL_CASE ? payload(cx, d) : dcl_type(cx, d);
    if (!base || !ty_known(base) || !owner || !type || !ty_known(type) || !dcl_sig(cx, d, &sig)) return ty_unknown(cx);
    /* `Self` in a member of a class means the type that it is used on. */
    type = ty_replace_self(cx, type, base, in);
    if (owner->kind == DCL_PROTOCOL) {
        if (!sig || sig->param_count != 1) return ty_unknown(cx);
        const Substs *subs = ty_substs(cx, sig, &base, in);
        return subs ? ty_subst(cx, type, subs, in) : ty_unknown(cx);
    }
    const Ty *t = as_owner(cx, base, owner, in);
    if (!t) return ty_unknown(cx);
    if (!sig) return type;
    const Substs *subs = sig->param_count == t->as.nominal.arg_count ? ty_substs(cx, sig, t->as.nominal.args, in) : NULL;
    return subs ? ty_subst(cx, type, subs, in) : ty_unknown(cx);
}
