/*
 * tl_pattern.c: abstraction patterns, and types as code holds them.
 */
#include "tl_priv.h"

/* ---- Rebuilding a type with other parameters or without dynamic Self ---- */

typedef struct Rebuild {
    OneCx *cx;
    uint32_t mask;                     /* only types with one of these flags change */
    uint32_t shift;                    /* parameters move that many depths in */
    const Ty *self;                    /* when set, depth 0 becomes `self` and deeper ones move to `own_depth` */
    const GenSig *in;                  /* signature `self` lives in, so associated types on it can be reduced */
    uint32_t own_depth;
} Rebuild;

static const Ty *rebuild(const Rebuild *r, const Ty *t);

static const Ty **rebuild_all(const Rebuild *r, const Ty *const *items, uint32_t count) {
    const Ty **out = ONE_NEW_N(r->cx->arena, const Ty *, count ? count : 1u);
    for (uint32_t i = 0; i < count; i++) out[i] = rebuild(r, items[i]);
    return out;
}

static const Ty *rebuild_tuple(const Rebuild *r, const Ty *t) {
    uint32_t count = t->as.tuple.count;
    TyElem *elems = ONE_NEW_N(r->cx->arena, TyElem, count ? count : 1u);
    for (uint32_t i = 0; i < count; i++) {
        elems[i] = t->as.tuple.elems[i];
        elems[i].type = rebuild(r, elems[i].type);
    }
    return ty_tuple(r->cx, elems, count);
}

static const Ty *rebuild_func(const Rebuild *r, const Ty *t) {
    TyFunc f = t->as.func;
    TyParam *params = ONE_NEW_N(r->cx->arena, TyParam, f.param_count ? f.param_count : 1u);
    for (uint32_t i = 0; i < f.param_count; i++) {
        params[i] = f.params[i];
        params[i].type = rebuild(r, params[i].type);
    }
    f.params = params;
    f.result = rebuild(r, f.result);
    if (f.thrown) f.thrown = rebuild(r, f.thrown);
    if (f.global_actor) f.global_actor = rebuild(r, f.global_actor);
    return ty_func(r->cx, &f);
}

static const Ty *rebuild_exist(const Rebuild *r, const Ty *t) {
    if (t->as.exist.inverses) return t;
    GenReq *reqs = ONE_NEW_N(r->cx->arena, GenReq, t->as.exist.req_count ? t->as.exist.req_count : 1u);
    for (uint32_t i = 0; i < t->as.exist.req_count; i++) {
        reqs[i] = t->as.exist.reqs[i];          /* the subject is the type itself, $0_0, and stays */
        if (reqs[i].type) reqs[i].type = rebuild(r, reqs[i].type);
    }
    const Ty *superclass = t->as.exist.superclass ? rebuild(r, t->as.exist.superclass) : NULL;
    return ty_exist(r->cx, t->as.exist.protos, t->as.exist.proto_count, superclass, t->as.exist.any_object, reqs,
                    t->as.exist.req_count);
}

static const Ty *rebuild_metatype(const Rebuild *r, const Ty *t) {
    const Ty *inner = rebuild(r, t->as.inner);
    const Ty *made = ty_is(t, TY_METATYPE) ? ty_metatype_exact(r->cx, inner) : ty_metatype(r->cx, inner);
    return t->meta == TY_META_NONE ? made : ty_metatype_as(r->cx, made, t->meta);
}

static const Ty *rebuild(const Rebuild *r, const Ty *t) {
    if (!(t->flags & r->mask)) return t;
    OneCx *cx = r->cx;
    switch (t->kind) {
    case TY_PARAM:
        if (r->self) {
            if (!t->as.param.depth) return r->self;
            return ty_param(cx, r->own_depth + t->as.param.depth - 1u, t->as.param.index, t->as.param.is_pack);
        }
        if (!r->shift) return t;
        return ty_param(cx, t->as.param.depth + r->shift, t->as.param.index, t->as.param.is_pack);
    case TY_SELF:
        return r->mask & TY_HAS_SELF ? rebuild(r, t->as.inner) : ty_dynamic_self(cx, rebuild(r, t->as.inner));
    case TY_ASSOC: return ty_assoc(cx, rebuild(r, t->as.assoc.base), t->as.assoc.assoc, r->in);
    case TY_NOMINAL:
        return ty_nominal(cx, t->as.nominal.decl, rebuild_all(r, t->as.nominal.args, t->as.nominal.arg_count),
                          t->as.nominal.arg_count);
    case TY_TUPLE: return rebuild_tuple(r, t);
    case TY_FUNC: return rebuild_func(r, t);
    case TY_METATYPE:
    case TY_EXIST_META: return rebuild_metatype(r, t);
    case TY_EXIST: return rebuild_exist(r, t);
    case TY_PACK: return ty_pack(cx, rebuild_all(r, t->as.pack.elems, t->as.pack.count), t->as.pack.count);
    case TY_PACK_EXPANSION:
        return ty_pack_expansion_over(cx, rebuild(r, t->as.inner), t->as.repeat_pack ? rebuild(r, t->as.repeat_pack) : NULL);
    case TY_REF: return ty_ref(cx, t->as.ref.kind, rebuild(r, t->as.ref.type));
    default: return ty_unknown(cx);
    }
}

const Ty *tl_without_self(OneCx *cx, const Ty *t) {
    const Rebuild r = {.cx = cx, .mask = TY_HAS_SELF};
    return rebuild(&r, t);
}

const Ty *tl_shift_params(OneCx *cx, const Ty *t, uint32_t by) {
    const Rebuild r = {.cx = cx, .mask = TY_HAS_PARAM | TY_HAS_ASSOC, .shift = by};
    return by ? rebuild(&r, t) : t;
}

const Ty *tl_subst_witness(OneCx *cx, const Ty *t, const Ty *self, const GenSig *in, uint32_t own_depth) {
    const Rebuild r = {.cx = cx, .mask = TY_HAS_PARAM | TY_HAS_ASSOC, .self = self, .in = in, .own_depth = own_depth};
    return t ? rebuild(&r, t) : t;
}

const Ty *tl_array_of(OneCx *cx, const Ty *element) {
    const Dcl *array = dcl_known(cx, DCL_K_ARRAY);
    return array ? ty_nominal(cx, array, &element, 1) : ty_unknown(cx);
}

/* ---- Patterns ---- */

static bool is_parameter(const Ty *t) { return ty_is(t, TY_PARAM) || ty_is(t, TY_ASSOC); }

bool tl_is_opaque(OneCx *cx, TlPattern p) {
    if (p.opaque) return true;
    return p.orig && is_parameter(p.orig) && !ty_is_class(cx, p.orig, p.sig);
}

static TlPattern with_type(TlPattern p, const Ty *orig) {
    p.orig = orig;
    return p;
}

/* The part of a pattern; `part` NULL: the pattern does not have that form, which is a mistake of the caller. */
static TlPattern part_of(OneCx *cx, TlPattern whole, const Ty *part) {
    if (tl_is_opaque(cx, whole)) return tl_opaque();
    if (!whole.orig) return whole;
    return with_type(whole, part ? part : ty_unknown(cx));
}

TlPattern tl_of_decl(OneCx *cx, const Dcl *decl) {
    TlPattern p = {dcl_type(cx, decl), NULL, false};
    if (!dcl_sig(cx, decl, &p.sig)) p.orig = ty_unknown(cx);
    return p;
}

/* The type of a case is that of the function which makes it, so its payload has a pattern of its own. */
TlPattern tl_of_stored(OneCx *cx, const Dcl *decl) {
    if (decl->kind != DCL_CASE) return tl_of_decl(cx, decl);
    const DclParam *params;
    uint32_t count;
    TlPattern p = {ty_unknown(cx), NULL, false};
    if (!dcl_params(cx, decl, &params, &count) || !dcl_sig(cx, decl->parent, &p.sig)) return p;
    TyElem *elems = ONE_NEW_N(cx->arena, TyElem, count ? count : 1u);
    for (uint32_t i = 0; i < count; i++) elems[i] = (TyElem){params[i].label, params[i].type};
    p.orig = count == 1 ? params[0].type : ty_tuple(cx, elems, count);
    return p;
}

TlPattern tl_param(OneCx *cx, TlPattern func, uint32_t index) {
    const Ty *f = func.orig, *part = NULL;
    if (ty_is(f, TY_FUNC) && index < f->as.func.param_count) {
        const TyParam *param = &f->as.func.params[index];
        part = param->variadic ? tl_array_of(cx, param->type) : param->type;
    }
    return part_of(cx, func, part);
}

TlPattern tl_result(OneCx *cx, TlPattern func) {
    return part_of(cx, func, ty_is(func.orig, TY_FUNC) ? func.orig->as.func.result : NULL);
}

TlPattern tl_thrown(OneCx *cx, TlPattern func) {
    if (ty_is(func.orig, TY_FUNC) && !func.orig->as.func.thrown) return tl_exact();
    return part_of(cx, func, ty_is(func.orig, TY_FUNC) ? func.orig->as.func.thrown : NULL);
}

TlPattern tl_elem(OneCx *cx, TlPattern tuple, uint32_t index) {
    const Ty *t = tuple.orig;
    bool has = ty_is(t, TY_TUPLE) && index < t->as.tuple.count;
    return part_of(cx, tuple, has ? t->as.tuple.elems[index].type : NULL);
}

TlPattern tl_wrapped(OneCx *cx, TlPattern optional) {
    return part_of(cx, optional, optional.orig ? ty_wrapped(cx, optional.orig) : NULL);
}

/* ---- Lists with packs ---- */

/* The pattern of what an expansion repeats. */
static TlPattern repeated(OneCx *cx, TlPattern p) {
    return part_of(cx, p, ty_is(p.orig, TY_PACK_EXPANSION) ? p.orig->as.inner : NULL);
}

static bool is_expansion(TlPattern p) { return ty_is(p.orig, TY_PACK_EXPANSION); }

bool tl_pair(OneCx *cx, const Ty *const *items, uint32_t count, const TlPattern *patterns, uint32_t pattern_count,
             TlPair **pairs, uint32_t *pair_count) {
    uint32_t expansions = 0;
    for (uint32_t i = 0; i < pattern_count; i++) expansions += is_expansion(patterns[i]) ? 1u : 0u;
    uint32_t fixed = pattern_count - expansions;
    if (count < fixed || (!expansions && count != fixed)) return false;
    /* With several packs the lengths follow only if all are empty or nothing was filled in: (Int, String) may be two packs
     * of one, or one of two and an empty one. */
    uint32_t each = count - fixed;
    if (expansions > 1 && each) {
        if (count != pattern_count) return false;
        for (uint32_t i = 0; i < count; i++) if (is_expansion(patterns[i]) && !ty_is(items[i], TY_PACK_EXPANSION)) return false;
        each = 1;
    }

    TlPair *out = ONE_NEW_N(cx->arena, TlPair, pattern_count ? pattern_count : 1u);
    uint32_t at = 0;
    for (uint32_t i = 0; i < pattern_count; i++) {
        if (patterns[i].orig && !is_expansion(patterns[i]) && ty_is(items[at], TY_PACK_EXPANSION)) return false;
        bool exact = !patterns[i].orig && !patterns[i].opaque;
        bool pack = is_expansion(patterns[i]) || (exact && ty_is(items[at], TY_PACK_EXPANSION));
        out[i] = (TlPair){&items[at], is_expansion(patterns[i]) ? each : 1u, pack,
                          is_expansion(patterns[i]) ? repeated(cx, patterns[i]) : patterns[i]};
        at += out[i].count;
    }
    *pairs = out;
    *pair_count = pattern_count;
    return true;
}

/* ---- Tuples whose packs are filled in ----
 * A tuple of one element is that element: `(repeat each T)` itself is just the expansion, and with T = {Int} it is Int. */

static bool is_list(TlPattern p) { return ty_is(p.orig, TY_TUPLE) || is_expansion(p); }

typedef ONE_VEC(TlPattern) PatternVec;

/* The elements that a tuple was declared with. */
static PatternVec declared_elements(OneCx *cx, TlPattern p) {
    PatternVec all = {0};
    if (is_expansion(p)) *ONE_PUSH(cx->arena, &all) = p;
    else for (uint32_t i = 0; i < p.orig->as.tuple.count; i++) *ONE_PUSH(cx->arena, &all) = tl_elem(cx, p, i);
    return all;
}

/* What is left if all but one element are gone. False: more than one stays, or it cannot be told which. */
static bool one_element(OneCx *cx, const PatternVec *all, TlPattern *one) {
    uint32_t fixed = 0, expansions = 0;
    for (uint32_t i = 0; i < all->count; i++) {
        bool expansion = is_expansion(all->items[i]);
        if (!expansion || !fixed) *one = all->items[i];
        expansion ? expansions++ : fixed++;
    }
    if (is_expansion(*one)) *one = repeated(cx, *one);
    return expansions && (fixed ? fixed == 1 : expansions == 1);
}

bool tl_pair_elements(OneCx *cx, const Ty *t, TlPattern p, TlPair **pairs, uint32_t *pair_count) {
    const bool tuple = ty_is(t, TY_TUPLE);
    const uint32_t count = tuple ? t->as.tuple.count : 1u;
    PatternVec patterns = {0};
    if (is_list(p)) {
        TlPattern one = p;
        patterns = declared_elements(cx, p);
        /* The one that is left can be a tuple too: then (Int, String) may be two elements or one, and nobody can say. */
        bool either = tuple && t != p.orig && patterns.count && one_element(cx, &patterns, &one);
        if (either && (ty_is(one.orig, TY_TUPLE) || tl_is_opaque(cx, one))) return false;
    } else {
        for (uint32_t i = 0; i < count; i++) *ONE_PUSH(cx->arena, &patterns) = tl_elem(cx, p, i);
    }
    const Ty **types = ONE_NEW_N(cx->arena, const Ty *, count ? count : 1u);
    for (uint32_t i = 0; i < count; i++) types[i] = tuple ? t->as.tuple.elems[i].type : t;
    return tl_pair(cx, types, count, patterns.items, patterns.count, pairs, pair_count);
}

/* Whatever fills the packs, every element is held as an unconstrained T is. */
static bool all_opaque(OneCx *cx, const PatternVec *all) {
    for (uint32_t i = 0; i < all->count; i++) {
        TlPattern p = all->items[i];
        if (!tl_is_opaque(cx, is_expansion(p) ? repeated(cx, p) : p)) return false;
    }
    return true;
}

/* ---- Lowered types ---- */

/* Whether there is only one value of the type `instance`.Type, so that it needs no bits. */
static bool one_metatype(const Ty *instance) {
    switch (instance->kind) {
    case TY_NOMINAL: return instance->as.nominal.decl->kind == DCL_STRUCT || instance->as.nominal.decl->kind == DCL_ENUM;
    case TY_TUPLE:
    case TY_FUNC:
    case TY_BUILTIN:
    case TY_EXIST: return true;
    case TY_METATYPE: return one_metatype(instance->as.inner);
    default: return false;
    }
}

static const Ty *lower_metatype(OneCx *cx, const Ty *t, TlPattern p) {
    bool thin = ty_is(t, TY_METATYPE) && one_metatype(t->as.inner) && !tl_is_opaque(cx, p);
    if (thin && p.orig) thin = ty_is(p.orig, TY_METATYPE) && one_metatype(p.orig->as.inner);
    return ty_metatype_as(cx, t, thin ? TY_META_THIN : TY_META_THICK);
}

static const Ty *lower_tuple(OneCx *cx, const Ty *t, TlPattern p) {
    uint32_t count = t->as.tuple.count, pair_count, at = 0;
    TyElem *elems = ONE_NEW_N(cx->arena, TyElem, count ? count : 1u);
    TlPair *pairs;
    if (is_list(p) && t != p.orig) {
        const PatternVec declared = declared_elements(cx, p);
        if (all_opaque(cx, &declared)) p = tl_opaque();
    }
    if (p.orig && !is_list(p) && !tl_is_opaque(cx, p)) return ty_unknown(cx);
    if (!tl_pair_elements(cx, t, p, &pairs, &pair_count)) return ty_unknown(cx);
    for (uint32_t i = 0; i < pair_count; i++) {
        for (uint32_t k = 0; k < pairs[i].count; k++, at++) {
            elems[at] = t->as.tuple.elems[at];
            elems[at].type = tl_lower(cx, elems[at].type, pairs[i].pattern);
        }
    }
    return ty_tuple(cx, elems, count);
}

static const Ty *lower_function(OneCx *cx, const Ty *t, TlPattern p) {
    const IrSig *sig = tl_sig_of_value(cx, t, p);
    return sig ? ty_lfunc(cx, sig) : ty_unknown(cx);
}

const Ty *tl_lower(OneCx *cx, const Ty *type, TlPattern pattern) {
    if (!ty_known(type)) return ty_unknown(cx);
    if (is_list(pattern) && !ty_is(type, TY_TUPLE) && !ty_is(type, TY_PACK_EXPANSION)) {
        const PatternVec declared = declared_elements(cx, pattern);
        if (!declared.count || !one_element(cx, &declared, &pattern)) return ty_unknown(cx);
    }
    switch (type->kind) {
    case TY_FUNC: return lower_function(cx, type, pattern);
    case TY_METATYPE:
    case TY_EXIST_META: return type->meta == TY_META_NONE ? lower_metatype(cx, type, pattern) : type;
    case TY_TUPLE: return lower_tuple(cx, type, pattern);
    case TY_PACK_EXPANSION: {
        const Ty *inner = tl_lower(cx, type->as.inner, is_expansion(pattern) ? repeated(cx, pattern) : pattern);
        return ty_known(inner) ? ty_pack_expansion_over(cx, inner, type->as.repeat_pack) : inner;
    }
    case TY_NOMINAL: {
        const Ty *wrapped = ty_wrapped(cx, type);
        if (!wrapped) return type;
        const Ty *lowered = tl_lower(cx, wrapped, tl_wrapped(cx, pattern));
        return ty_known(lowered) ? ty_optional(cx, lowered) : lowered;
    }
    default: return type;
    }
}
