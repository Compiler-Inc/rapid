/*
 * tq_opening.c: arguments whose box is opened. In `show(p)` with `func show<T: P>(_ t: T)` and `p` of type `any P`, T is
 * the type inside the box, and what the call gives has `any P` in its place again. Such boxes are opened before
 * anything else of the call is evaluated.
 *
 * Where `any P` could be T itself, language mode 6 opens too, but only if the type of the argument is known before the
 * call is solved: `show(all[0])` opens, `show(all.first!)` and `show(type(of: p))` do not. Measured with 250 forms in
 * both modes. What was not measured is refused.
 */
#include "tq_checker.h"

#include <string.h>

typedef enum Answer { NO, YES, NOT_SURE } Answer;

/* ---- Where T is named ---- */

/* Whether `any P` can stand for `param` everywhere in `t`. `side` is 1 where the call gives a value of the type, -1
 * where it takes one, 0 where the type must be exact. *named: it is there at all. */
static bool boxes_again(OneCx *cx, const Ty *t, const Ty *param, int side, bool *named) {
    if (!t) return false;
    const Ty *wrapped = ty_wrapped(cx, t);
    if (wrapped) return boxes_again(cx, wrapped, param, side, named);
    bool ok = true;
    switch (t->kind) {
        case TY_PARAM:
            *named |= t == param;
            return t != param || side > 0;
        case TY_ASSOC: {
            const Ty *base = t;
            while (base->kind == TY_ASSOC) base = base->as.assoc.base;
            *named |= base == param;
            return base != param || side > 0;
        }
        case TY_METATYPE: return boxes_again(cx, t->as.inner, param, side, named);
        case TY_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.count; ++i)
                ok &= boxes_again(cx, t->as.tuple.elems[i].type, param, side, named);
            return ok;
        case TY_FUNC:
            for (uint32_t i = 0; i < t->as.func.param_count; ++i)
                ok &= boxes_again(cx, t->as.func.params[i].type, param,
                                  t->as.func.params[i].own == TY_OWN_INOUT ? 0 : -side, named);
            if (t->as.func.thrown) ok &= boxes_again(cx, t->as.func.thrown, param, side, named);
            return boxes_again(cx, t->as.func.result, param, side, named) && ok;
        case TY_NOMINAL: {
            bool array = ty_decl(t) == dcl_known(cx, DCL_K_ARRAY), dict = ty_decl(t) == dcl_known(cx, DCL_K_DICTIONARY);
            for (uint32_t i = 0; i < t->as.nominal.arg_count; ++i)
                ok &= boxes_again(cx, t->as.nominal.args[i], param, array || (dict && i == 1) ? side : 0, named);
            return ok;
        }
        case TY_OPAQUE:
            /* An opaque result in output position closes back to its upper-bound existential. */
            if (side > 0) return true;
            return !ty_is_dependent(t);
        default: return !ty_is_dependent(t);
    }
}

static const Ty *plain_param(OneCx *cx, const DclParam *p) {
    const Ty *t = p->type, *wrapped = t ? ty_wrapped(cx, t) : NULL;
    if (wrapped) t = wrapped;
    if (t && t->kind == TY_METATYPE) t = t->as.inner;
    return t && t->kind == TY_PARAM ? t : NULL;
}

/* The one parameter that opens a box for `param`. UINT32_MAX: none. */
static uint32_t opening_parameter(OneCx *cx, const Dcl *d, const DclParam *params, uint32_t count, const Ty *param) {
    const Ty *whole = dcl_type(cx, d);
    uint32_t at = UINT32_MAX;
    bool named = false;
    for (uint32_t p = 0; p < count && at == UINT32_MAX; ++p)
        if (plain_param(cx, &params[p]) == param && !params[p].variadic) at = p;
    if (at == UINT32_MAX || !ty_is(whole, TY_FUNC) || whole->as.func.param_count != count) return UINT32_MAX;
    if (whole->as.func.params[at].autoclosure) return UINT32_MAX;
    for (uint32_t p = 0; p < count; ++p)
        if (p != at && !boxes_again(cx, params[p].type, param, whole->as.func.params[p].own == TY_OWN_INOUT ? 0 : -1, &named))
            return UINT32_MAX;
    if (d->kind != DCL_INIT && !boxes_again(cx, whole->as.func.result, param, 1, &named)) return UINT32_MAX;
    if (whole->as.func.thrown && !boxes_again(cx, whole->as.func.thrown, param, 1, &named)) return UINT32_MAX;
    return at;
}

/* ---- Whether the type of an argument is known before the call is solved ---- */

static Answer known_before(TqFile *f, const AstExpr *e);

static uint32_t outer_param_count(OneCx *cx, const Dcl *d) {
    const Dcl *owner = dcl_nominal(cx, d);
    const GenSig *outer = NULL;
    return owner && dcl_sig(cx, owner, &outer) && outer ? outer->param_count : 0;
}

static uint32_t flat_param_index(const GenSig *sig, const Ty *p) {
    uint32_t at = p->as.param.index;
    for (uint32_t d = 0; d < p->as.param.depth && d < sig->depth_count; ++d) at += sig->depth_counts[d];
    return at;
}

static bool has_own_param_in(const GenSig *sig, uint32_t from, const Ty *t) {
    if (!t || !ty_is_dependent(t)) return false;
    switch (t->kind) {
        case TY_PARAM: return flat_param_index(sig, t) >= from;
        case TY_ASSOC: return has_own_param_in(sig, from, t->as.assoc.base);
        case TY_METATYPE: case TY_EXIST_META: case TY_PACK_EXPANSION:
            return has_own_param_in(sig, from, t->as.inner);
        case TY_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.count; ++i)
                if (has_own_param_in(sig, from, t->as.tuple.elems[i].type)) return true;
            return false;
        case TY_FUNC:
            for (uint32_t i = 0; i < t->as.func.param_count; ++i)
                if (has_own_param_in(sig, from, t->as.func.params[i].type)) return true;
            return has_own_param_in(sig, from, t->as.func.result) || has_own_param_in(sig, from, t->as.func.thrown);
        case TY_NOMINAL:
            for (uint32_t i = 0; i < t->as.nominal.arg_count; ++i)
                if (has_own_param_in(sig, from, t->as.nominal.args[i])) return true;
            return false;
        default: return false;
    }
}

/* True if `t` mentions one of `d`'s own generic parameters (not inherited from an enclosing type/protocol). */
static bool uses_own_param(OneCx *cx, const Dcl *d, const Ty *t) {
    const GenSig *sig = NULL;
    if (!ty_is_dependent(t)) return false;
    if (!dcl_sig(cx, d, &sig)) return true;
    if (!sig) return false;
    return has_own_param_in(sig, outer_param_count(cx, d), t);
}

static const AstExpr *unwrap_callee(const AstExpr *e) {
    for (;;) {
        e = tq_strip(e);
        if (e && e->kind == EXPR_SPECIALIZE) e = e->as.specialize.base;
        else return e;
    }
}

/* Whether an unannotated parameter of a single-expression closure has its concrete type before the closure body is solved. */
static Answer closure_param_known(TqFile *f, const TqVar *v) {
    TqNode *cn = v->closure ? tq_node(f, v->closure) : NULL;
    if (!cn) return NOT_SURE;
    TqNode *at = cn, *up = cn->parent;
    while (up && up->expr->kind == EXPR_TUPLE && tq_strip(up->expr) == tq_strip(at->expr)) {
        at = up;
        up = up->parent;
    }
    if (!up) return YES;
    const AstExprKind k = up->expr->kind;
    if (k != EXPR_CALL && k != EXPR_SUBSCRIPT && k != EXPR_BINARY && k != EXPR_PREFIX && k != EXPR_POSTFIX) return YES;
    const TqCall *c = tq_expr_call(f, up);
    if (!c) return NOT_SURE;
    if (c->kind == TQ_CALL_VALUE) return k == EXPR_CALL ? known_before(f, up->expr->as.call.callee) : NOT_SURE;
    if (c->kind != TQ_CALL_FUNC || !c->callee.decl) return NOT_SURE;
    uint32_t param_idx = UINT32_MAX;
    for (uint32_t p = 0; p < c->arg_count && param_idx == UINT32_MAX; ++p)
        for (uint32_t i = 0; i < c->args[p].count; ++i)
            if (tq_strip(c->args[p].exprs[i]) == v->closure) param_idx = p;
    const Ty *declared = dcl_type(f->cx, c->callee.decl);
    if (param_idx == UINT32_MAX || !ty_is(declared, TY_FUNC) || param_idx >= declared->as.func.param_count) return NOT_SURE;
    const Ty *fn = declared->as.func.params[param_idx].type;
    if (ty_wrapped(f->cx, fn)) fn = ty_wrapped(f->cx, fn);
    if (!ty_is(fn, TY_FUNC) || v->sub >= fn->as.func.param_count) return NOT_SURE;
    if (uses_own_param(f->cx, c->callee.decl, fn->as.func.params[v->sub].type)) return NO;
    if (c->callee.base == TQ_BASE_EXPR && k == EXPR_CALL) {
        const AstExpr *cal = unwrap_callee(up->expr->as.call.callee);
        if (cal && cal->kind == EXPR_MEMBER) {
            const AstExpr *b = tq_strip(cal->as.member.base);
            if (b && b->kind == EXPR_OPTIONAL_CHAIN) b = tq_strip(b->as.unary.inner);
            return known_before(f, b);
        }
    }
    return YES;
}

static Answer variable(TqFile *f, const TqVar *v) {
    if (v->kind == TQ_VAR_CAPTURE) {
        if (!v->closure) return NOT_SURE;
        /* A multi-statement closure settles its capture list before checking the body; a single-expression one does not. */
        return v->closure->as.closure.body_count != 1 ? YES : NO;
    }
    if (v->kind != TQ_VAR_CLOSURE_PARAM) return YES;
    /* The body of one with several statements is looked at after its parameters are settled. */
    if (v->closure->as.closure.body_count != 1) return YES;
    if (v->sub < v->closure->as.closure.param_count && v->closure->as.closure.params[v->sub].type) return YES;
    return closure_param_known(f, v);
}

static bool add_unique(OneCx *cx, TqDcls *out, const Dcl *d) {
    for (uint32_t i = 0; i < out->count; ++i)
        if (out->items[i] == d) return true;
    *ONE_PUSH(cx->scratch, out) = d;
    return true;
}

static bool collect_proto_members(OneCx *cx, const Dcl *proto, StrView name, TqDcls *out) {
    DclList family = {0};
    bool class_bound = false;
    if (!dcl_proto_family(cx, proto, &family, &class_bound)) return false;
    for (uint32_t i = 0; i < family.count; ++i) {
        DclList list = {0};
        if (!dcl_lookup(cx, family.items[i], name, &list)) return false;
        for (uint32_t k = 0; k < list.count; ++k) add_unique(cx, out, list.items[k]);
    }
    return true;
}

static bool collect_for_base(TqFile *f, const Ty *base, const GenSig *in, StrView name, TqDcls *out) {
    if (!base) return false;
    if (base->kind == TY_METATYPE || base->kind == TY_EXIST_META) base = base->as.inner;
    if (base->kind == TY_SELF) base = base->as.inner;
    if (base->kind == TY_EXIST) {
        for (uint32_t i = 0; i < base->as.exist.proto_count; ++i)
            if (!collect_proto_members(f->cx, base->as.exist.protos[i], name, out)) return false;
        if (base->as.exist.superclass) {
            TqDcls sup = {0};
            if (!tq_reachable(f, base->as.exist.superclass, in, name, true, &sup)) return false;
            for (uint32_t i = 0; i < sup.count; ++i) add_unique(f->cx, out, sup.items[i]);
        }
        return true;
    }
    TqDcls raw = {0};
    if (!tq_reachable(f, base, in, name, true, &raw)) return false;
    for (uint32_t i = 0; i < raw.count; ++i) add_unique(f->cx, out, raw.items[i]);
    return true;
}

static bool labels_match_call(OneCx *cx, const Dcl *cand, const AstExpr *call_expr) {
    const DclParam *params = NULL;
    uint32_t pcount = 0;
    if (!dcl_params(cx, cand, &params, &pcount)) return true;     /* unknown: assume it could match */
    if (call_expr->kind == EXPR_BINARY) {
        uint32_t req = 0;
        for (uint32_t p = 0; p < pcount; ++p) req += (params[p].def == DCL_DEF_NONE && !params[p].variadic);
        return req <= 2 && pcount >= 2 && !params[0].label.len && !params[1].label.len;
    }
    if (call_expr->kind == EXPR_PREFIX || call_expr->kind == EXPR_POSTFIX) {
        return pcount == 1 && !params[0].label.len;
    }
    const AstCallArg *args = call_expr->as.call.args;
    const uint32_t acount = call_expr->as.call.arg_count, tcount = call_expr->as.call.trailer_count;
    uint32_t p = 0;
    for (uint32_t i = 0; i < acount; ++i) {
        const StrView label = args[i].label;
        while (p < pcount && !sv_eq(params[p].label, label) && (params[p].def != DCL_DEF_NONE || params[p].variadic)) ++p;
        if (p >= pcount || !sv_eq(params[p].label, label)) return false;
        if (params[p].variadic) {
            while (i + 1 < acount && !args[i + 1].label.len) ++i;
        }
        ++p;
    }
    for (uint32_t i = 0; i < tcount; ++i) {
        const StrView label = call_expr->as.call.trailers[i].label;
        if (i == 0 && !label.len) {
            /* Unlabeled first trailing closure may match any remaining parameter. */
            if (p >= pcount) return false;
            ++p;
            continue;
        }
        while (p < pcount && !sv_eq(params[p].label, label) && (params[p].def != DCL_DEF_NONE || params[p].variadic)) ++p;
        if (p >= pcount || !sv_eq(params[p].label, label)) return false;
        ++p;
    }
    while (p < pcount && (params[p].def != DCL_DEF_NONE || params[p].variadic)) ++p;
    return p == pcount;
}

static bool member_is_static(const Dcl *d) {
    return (d->flags & DCL_F_STATIC) != 0;
}

/* Whether a member property reference resolves without an overload disjunction. */
static Answer member_unique(TqFile *f, const TqNode *n, const TqRef *r) {
    const Dcl *d = r->decl, *owner = dcl_nominal(f->cx, d), *type = r->base_type ? ty_decl(r->base_type) : NULL;
    if (!owner) return d->kind == DCL_VAR || d->kind == DCL_PARAM ? YES : NOT_SURE;
    const bool multi_exist = r->base_type && r->base_type->kind == TY_EXIST && r->base_type->as.exist.proto_count > 1;
    const bool only_type = !multi_exist && dcl_only_name(f->cx, d, type ? type : owner);
    const bool only_owner = owner == type || !type || dcl_only_name(f->cx, d, owner);
    if (only_type && only_owner) return YES;
    TqDcls all = {0};
    if (!r->base_type || !collect_for_base(f, r->base_type, tq_place_sig(f, n->place), d->name, &all)) return NOT_SURE;
    if (owner->kind == DCL_PROTOCOL && !collect_proto_members(f->cx, owner, d->name, &all)) return NOT_SURE;
    const bool want_static = member_is_static(d);
    uint32_t count = 0;
    for (uint32_t i = 0; i < all.count; ++i) {
        const Dcl *m = all.items[i];
        if (member_is_static(m) != want_static) continue;
        const bool hides = m->kind == DCL_VAR && d->kind == DCL_VAR && dcl_nominal(f->cx, m) != owner;
        if (m != d && hides) continue;
        ++count;
    }
    return count <= 1 ? YES : NO;
}

/* Whether a call or subscript resolves its result type before the outer call is matched. */
static Answer call_unique(TqFile *f, const TqNode *n, const TqCall *c, bool allow_common_ret) {
    const Dcl *d = c->callee.decl, *owner = dcl_nominal(f->cx, d);
    const Dcl *type = c->callee.base_type ? ty_decl(c->callee.base_type) : NULL;
    if (!owner && dcl_is_local(d)) return YES;
    const bool multi_exist = c->callee.base_type && c->callee.base_type->kind == TY_EXIST &&
                             c->callee.base_type->as.exist.proto_count > 1;
    const bool only_type = !multi_exist && dcl_only_name(f->cx, d, owner ? (type ? type : owner) : NULL);
    const bool only_owner = !owner || owner == type || !type || dcl_only_name(f->cx, d, owner);
    if (only_type && only_owner) return YES;
    TqDcls all = {0};
    if (!owner) {
        DclList list = {0};
        if (!dcl_top_named(f->cx, f->cx->file, d->name, &list)) return NOT_SURE;
        for (uint32_t i = 0; i < list.count; ++i) add_unique(f->cx, &all, list.items[i]);
    } else {
        if (!c->callee.base_type || !collect_for_base(f, c->callee.base_type, tq_place_sig(f, n->place), d->name, &all))
            return NOT_SURE;
        if (owner->kind == DCL_PROTOCOL && !collect_proto_members(f->cx, owner, d->name, &all)) return NOT_SURE;
    }
    const bool is_sub = d->kind == DCL_SUBSCRIPT, is_init = d->kind == DCL_INIT;
    const bool want_static = owner && !is_init && member_is_static(d);
    const Ty *chosen_ty = dcl_type(f->cx, d);
    const Ty *common_ret = allow_common_ret && ty_is(chosen_ty, TY_FUNC) && !ty_is_dependent(chosen_ty->as.func.result)
                         ? chosen_ty->as.func.result : NULL;
    uint32_t matched = 0;
    bool same_ret = common_ret != NULL;
    for (uint32_t i = 0; i < all.count; ++i) {
        const Dcl *m = all.items[i];
        if (is_sub ? m->kind != DCL_SUBSCRIPT : is_init ? m->kind != DCL_INIT : (m->kind != DCL_FUNC && m->kind != DCL_VAR))
            continue;
        if (owner && !is_init && member_is_static(m) != want_static) continue;
        if (m->kind != DCL_VAR && !labels_match_call(f->cx, m, n->expr)) continue;
        ++matched;
        if (same_ret) {
            const Ty *mt = dcl_type(f->cx, m);
            same_ret = ty_is(mt, TY_FUNC) && mt->as.func.result == common_ret;
        }
    }
    if (matched <= 1) return YES;
    return same_ret ? YES : NO;
}

/* `all[0]` and `d["a"]`: the element is looked up without choosing an overload. */
static Answer element(TqFile *f, const AstExpr *e) {
    if (e->as.call.arg_count == 1 && e->as.call.args[0].label.len &&
        sv_eq_cstr(e->as.call.args[0].label, "keyPath")) {
        /* A key-path subscript erases to Any or reads a property; Swift 6 does not open the resulting box. */
        return NO;
    }
    const AstExpr *base = e->as.call.callee;
    TqNode *n = tq_node(f, e), *b = tq_node(f, base);
    const TqCall *call = n ? tq_expr_call(f, n) : NULL;
    const Ty *t = b ? tq_expr_type(f, b) : NULL;
    const Dcl *type = t ? ty_decl(t) : NULL;
    if (!call || call->kind != TQ_CALL_FUNC || !type) return NOT_SURE;
    if (call->arg_count == 1 && e->as.call.arg_count == 1 && !e->as.call.args[0].label.len) {
        const Ty *index = call->func_type->as.func.params[0].type;
        bool array = type == dcl_known(f->cx, DCL_K_ARRAY) && ty_decl(index) == dcl_known(f->cx, DCL_K_INT);
        bool dict = type == dcl_known(f->cx, DCL_K_DICTIONARY) && index == t->as.nominal.args[0];
        if (array || dict) return known_before(f, base);
    }
    const Answer uniq = call_unique(f, n, call, false);
    if (uniq != YES) return uniq;
    return known_before(f, base);
}

/* The compiler itself carries these out, and no box is opened for them. */
static bool only_the_compiler_can(TqFile *f, const Dcl *d) {
    const StrView *texts = NULL;
    uint32_t count = 0;
    if (d->kind != DCL_FUNC || d->file != UINT32_MAX || !dcl_semantics(f->cx, d, &texts, &count)) return false;
    for (uint32_t i = 0; i < count; ++i)
        if (sv_starts_with_cstr(texts[i], "typechecker.")) return true;
    return false;
}

/* The result of `same(x)`, `func same<T>(_ t: T) -> T`, is known no earlier than x.
 * A member whose return type only names outer generic parameters (e.g. Result.get() -> Success) depends only on its base. */
static Answer by_arguments(TqFile *f, const TqCall *c) {
    const Ty *func = dcl_type(f->cx, c->callee.decl);
    if (!ty_is(func, TY_FUNC)) return NOT_SURE;
    if (!uses_own_param(f->cx, c->callee.decl, func->as.func.result)) return YES;
    for (uint32_t i = 0; i < c->arg_count; ++i) {
        if (i < func->as.func.param_count && !uses_own_param(f->cx, c->callee.decl, func->as.func.params[i].type)) continue;
        if (c->args[i].kind != TQ_ARG_VALUE || c->args[i].count != 1) return NOT_SURE;
        const Answer one = known_before(f, c->args[i].exprs[0]);
        if (one != YES) return one;
    }
    return YES;
}

/* A function call or operator without conflicting overloads. */
static Answer result(TqFile *f, TqNode *n) {
    const AstExpr *callee = n->expr->kind == EXPR_CALL ? unwrap_callee(n->expr->as.call.callee) : NULL;
    if (callee && callee->kind == EXPR_CLOSURE) return NO;
    const TqCall *c = tq_expr_call(f, n);
    if (c && c->kind == TQ_CALL_VALUE) return callee ? known_before(f, callee) : NOT_SURE;
    const Dcl *d = c && c->kind == TQ_CALL_FUNC ? c->callee.decl : NULL;
    if (!d) return NOT_SURE;
    if (only_the_compiler_can(f, d)) return sv_eq_cstr(d->name, "type") ? NO : NOT_SURE;
    const Answer uniq = call_unique(f, n, c, true);
    if (uniq != YES) return uniq;
    const Answer base = c->callee.base == TQ_BASE_EXPR && callee && callee->kind == EXPR_MEMBER
                      ? known_before(f, callee->as.member.base) : YES;
    return base == YES ? by_arguments(f, c) : base;
}

static Answer member(TqFile *f, TqNode *n) {
    const AstExpr *base = n->expr->as.member.base;
    /* An identity projection uses its base without looking up a member. */
    if (!n->expr->as.member.member.backticked && sv_eq_cstr(n->expr->as.member.member.name, "self"))
        return known_before(f, base);
    const Ty *t = base ? tq_expr_type(f, tq_node(f, base)) : NULL;
    if (t && t->kind == TY_TUPLE) return known_before(f, base);
    const TqRef *r = tq_expr_ref(f, n);
    if (!r) return NOT_SURE;
    if (r->dynamic) return known_before(f, r->dynamic);
    if (r->decl->kind != DCL_VAR) return NOT_SURE;
    const Answer uniq = member_unique(f, n, r);
    if (uniq != YES) return uniq;
    return r->base == TQ_BASE_EXPR ? known_before(f, base) : YES;
}

static Answer known_before(TqFile *f, const AstExpr *e) {
    e = tq_strip(e);
    TqNode *n = e ? tq_node(f, e) : NULL;
    if (!n) return NOT_SURE;
    switch (e->kind) {
        case EXPR_SELF:
        case EXPR_KEYPATH:
        case EXPR_INT: case EXPR_FLOAT: case EXPR_STRING: case EXPR_BOOL: case EXPR_NIL:
            return YES;
        case EXPR_INOUT: case EXPR_FORCE_UNWRAP: case EXPR_AWAIT: case EXPR_COPY: case EXPR_CONSUME: case EXPR_UNSAFE:
            return known_before(f, e->as.unary.inner);
        case EXPR_SPECIALIZE:
            return known_before(f, e->as.specialize.base);
        case EXPR_TRY: return sv_eq_cstr(e->as.try_expr.qualifier, "?") ? NO : known_before(f, e->as.try_expr.expr);
        case EXPR_OPTIONAL_CHAIN: case EXPR_TERNARY: case EXPR_IF: case EXPR_SWITCH:
        case EXPR_IMPLICIT_MEMBER: case EXPR_TYPE:
            return NO;
        case EXPR_CAST: return YES;             /* parenthesized `(x as any P)` / `(x as! any P)` / `((x as? any P)!)` */
        case EXPR_CALL: case EXPR_BINARY: case EXPR_PREFIX: case EXPR_POSTFIX:
            return result(f, n);
        case EXPR_MEMBER: return member(f, n);
        case EXPR_SUBSCRIPT: return element(f, e);
        case EXPR_IDENT: {
            if (n->var) return variable(f, n->var);
            const TqRef *r = tq_expr_ref(f, n);
            return r && (r->decl->kind == DCL_VAR || r->decl->kind == DCL_PARAM) ? member_unique(f, n, r) : NOT_SURE;
        }
        default: return NOT_SURE;
    }
}

/* The body of a library function that is compiled here keeps the mode of its library. */
static Answer mode_opens_all(TqFile *f, const TqPlace *place) {
    OneCx *cx = f->cx;
    const Dcl *owner = tq_place_owner(f, place), *module = owner ? dcl_module_of(owner) : NULL;
    if (module && module != dcl_this_module(cx)) {
        if (dcl_keeps_boxes(cx, module) || sv_eq_cstr(module->name, "Swift")) return NO;
        return dcl_built_in(cx, module) == 6 ? YES : NOT_SURE;
    }
    return one_has_6(cx->options, "ImplicitOpenExistentials") ? YES : NO;
}

/* `any P` could be T itself. */
static Answer opens_freely(TqFile *f, const AstExpr *arg, const TqPlace *place) {
    const Answer mode = mode_opens_all(f, place);
    const Answer before = mode == NO ? NO : known_before(f, arg);
    return before == YES ? mode : before;
}

/* ---- Type arguments ---- */

static Answer fits_itself(TqFile *f, const GenSig *sig, const Ty *param, const Ty *t, const GenSig *in) {
    for (uint32_t i = 0; i < sig->req_count; ++i) {
        const GenReq *r = &sig->reqs[i];
        const Conf *conf = NULL;
        if (r->kind != GEN_CONFORMS || r->subject != param) continue;
        TyAnswer answer = ty_conforms(f->cx, t, r->proto, in, &conf);
        if (answer != TY_YES) return answer == TY_NO ? NO : NOT_SURE;
    }
    return YES;
}

static bool names(const Ty *t, const Ty *param) {
    while (t->kind == TY_ASSOC) t = t->as.assoc.base;
    return t == param;
}

static const Ty *param_at(OneCx *cx, const GenSig *sig, uint32_t at) {
    uint32_t depth = 0, index = at;
    while (index >= sig->depth_counts[depth]) index -= sig->depth_counts[depth++];
    return ty_param(cx, depth, index, false);
}

/* 0: does not touch an opened param, 1: touches one with a non-dependent other side,
 * 2: ties an opened param to a dependent type that must be checked, 3: same-shape pack tie (always refused). */
static int same_req_tie(OneCx *cx, const GenSig *sig, const GenReq *r, uint32_t from,
                        const Ty *const *orig, const Ty *const *opened) {
    if (r->kind != GEN_SAME_TYPE && r->kind != GEN_SAME_SHAPE) return 0;
    bool touches = false, non_dep_other = false;
    for (uint32_t at = from; at < sig->param_count; ++at) {
        if (opened[at] == orig[at]) continue;
        const Ty *param = param_at(cx, sig, at);
        const bool in_subj = names(r->subject, param), in_type = names(r->type, param);
        if (!in_subj && !in_type) continue;
        touches = true;
        if (in_subj && !in_type && !ty_is_dependent(r->type)) non_dep_other = true;
        if (in_type && !in_subj && !ty_is_dependent(r->subject)) non_dep_other = true;
    }
    if (!touches) return 0;
    if (r->kind == GEN_SAME_SHAPE) return 3;
    return non_dep_other ? 1 : 2;
}

/* `T == U.Element` ties T to another type that cannot be checked without leaving an opened box unresolved.
 * When both sides reduce to the same concrete or outer type (e.g. `S.Element == Self.Element` for
 * `Array.append(contentsOf: xs)` with `xs: any Collection<Int>`), the opening is safe. */
static bool ties_opened_boxes(TqFile *f, const GenSig *sig, uint32_t from, const Ty *const *orig,
                              const Ty *const *opened, const GenSig *in) {
    bool needs_check = false;
    for (uint32_t i = 0; i < sig->req_count; ++i) {
        const int kind = same_req_tie(f->cx, sig, &sig->reqs[i], from, orig, opened);
        if (kind == 3) return true;
        if (kind == 2) needs_check = true;
    }
    if (!needs_check) return false;
    const Substs *subs = ty_substs(f->cx, sig, opened, in);
    if (!subs) return false;                    /* let the caller report the conformance failure directly */
    for (uint32_t i = 0; i < sig->req_count; ++i) {
        const GenReq *r = &sig->reqs[i];
        if (same_req_tie(f->cx, sig, r, from, orig, opened) != 2) continue;
        const Ty *lhs = ty_subst(f->cx, r->subject, subs, in);
        const Ty *rhs = ty_subst(f->cx, r->type, subs, in);
        if (!lhs || !rhs || !ty_known(lhs) || !ty_known(rhs)) return true;
        if ((lhs->flags & TY_HAS_OPENED) || (rhs->flags & TY_HAS_OPENED)) return true;
    }
    return false;
}

const Ty *tq_opened_core(const Ty *t) {
    if (t && t->kind == TY_METATYPE) t = t->as.inner;
    return t && t->kind == TY_OPENED && t->as.opened.id ? t : NULL;
}

/* An `Any` that is only made for the parameter is no box that can be opened. */
static bool is_no_box(TqFile *f, const AstExpr *arg) {
    TqNode *n = tq_node(f, arg);
    const Ty *t = n ? tq_expr_type(f, n) : NULL;
    while (t && ty_wrapped(f->cx, t)) t = ty_wrapped(f->cx, t);
    return t && t->kind != TY_EXIST && t->kind != TY_EXIST_META;
}

/* An unparenthesized explicit cast (`x as any P`, `try x as! any P`) disables implicit opening. */
static bool is_explicit_cast(const AstExpr *e) {
    while (e) {
        if (e->kind == EXPR_TRY) e = e->as.try_expr.expr;
        else if (e->kind == EXPR_AWAIT || e->kind == EXPR_UNSAFE || e->kind == EXPR_INOUT ||
                 e->kind == EXPR_COPY || e->kind == EXPR_CONSUME) e = e->as.unary.inner;
        else break;
    }
    return e && e->kind == EXPR_CAST;
}

/* `param` of `d` was found to be `have`, which is a box. */
static bool open_one(TqFile *f, const Dcl *d, const GenSig *sig, const Ty *param, const TqOpening *o, const Ty **have) {
    const DclParam *params = NULL;
    uint32_t count = 0;
    if (!o->call || !dcl_params(f->cx, d, &params, &count) || count != o->call->parameter_count) return true;
    uint32_t p = opening_parameter(f->cx, d, params, count, param);
    if (p == UINT32_MAX) return true;
    const AstExpr *arg = NULL;
    for (uint32_t i = 0; i < o->call->argument_count; ++i)
        if (o->call->argument_to_parameter[i] == p) arg = tq_argument(o->whole, i);
    if (!arg || is_explicit_cast(arg)) return true;
    Answer itself = fits_itself(f, sig, param, *have, o->in);
    if (itself == NOT_SURE) return true;                    /* the substitutions fail and say why */
    Answer opens = itself == NO ? YES : opens_freely(f, arg, o->place);
    if (opens == NO || (opens == NOT_SURE && is_no_box(f, arg))) return true;
    const Ty *given = opens == YES ? tq_expr_type(f, tq_node(f, arg)) : *have;      /* that of a branch can depend on this */
    if (!given) return false;
    if (given->kind != TY_EXIST_META && given->kind != TY_EXIST) return true;       /* an `(any P)?` for `T?` */
    if (opens == NOT_SURE) {
        f->undecided = true;
        return TQ_NO(f, "whether the box of an argument is opened");
    }
    const Ty *box = (*have)->kind == TY_EXIST_META ? (*have)->as.inner : *have;
    const Ty *inside = ty_opened(f->cx, UINT32_MAX - p, box);
    *have = box == *have ? inside : ty_metatype(f->cx, inside);
    return true;
}

bool tq_open_boxes(TqFile *f, const Dcl *d, const GenSig *sig, uint32_t from, const TqOpening *o, const Ty **types) {
    if (only_the_compiler_can(f, d)) return true;
    const Ty **opened = ONE_NEW_N(f->cx->scratch, const Ty *, sig->param_count + 1);
    for (uint32_t i = 0; i < sig->param_count; ++i) opened[i] = types[i];
    bool any = false;
    for (uint32_t at = from; at < sig->param_count; ++at) {
        const Ty *t = opened[at];
        if (!t || (t->kind != TY_EXIST && t->kind != TY_EXIST_META)) continue;
        if (!open_one(f, d, sig, param_at(f->cx, sig, at), o, &opened[at])) return false;
        any |= opened[at] != types[at];
    }
    if (!any) return true;
    if (ties_opened_boxes(f, sig, from, types, opened, o->in)) {
        f->undecided = true;
        return TQ_NO(f, "a box is opened for a type that another one depends on");
    }
    for (uint32_t i = from; i < sig->param_count; ++i) types[i] = opened[i];
    return true;
}

static bool holds_opened_id(const Ty *t, uint32_t id) {
    if (!t || !(t->flags & TY_HAS_OPENED)) return false;
    switch (t->kind) {
        case TY_OPENED: return t->as.opened.id == id || holds_opened_id(t->as.opened.exist, id);
        case TY_ASSOC: return holds_opened_id(t->as.assoc.base, id);
        case TY_METATYPE: case TY_EXIST_META: case TY_PACK_EXPANSION: case TY_SELF: case TY_ERROR_BOX:
            return holds_opened_id(t->as.inner, id);
        case TY_REF: return holds_opened_id(t->as.ref.type, id);
        case TY_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.count; ++i)
                if (holds_opened_id(t->as.tuple.elems[i].type, id)) return true;
            return false;
        case TY_FUNC:
            for (uint32_t i = 0; i < t->as.func.param_count; ++i)
                if (holds_opened_id(t->as.func.params[i].type, id)) return true;
            return holds_opened_id(t->as.func.result, id) || holds_opened_id(t->as.func.thrown, id) ||
                   holds_opened_id(t->as.func.global_actor, id);
        case TY_NOMINAL:
            for (uint32_t i = 0; i < t->as.nominal.arg_count; ++i)
                if (holds_opened_id(t->as.nominal.args[i], id)) return true;
            return false;
        case TY_OPAQUE:
            for (uint32_t i = 0; t->as.opaque.subs && i < t->as.opaque.subs->sig->param_count; ++i)
                if (holds_opened_id(t->as.opaque.subs->types[i], id)) return true;
            return false;
        case TY_EXIST:
            if (holds_opened_id(t->as.exist.superclass, id)) return true;
            for (uint32_t i = 0; i < t->as.exist.req_count; ++i)
                if (holds_opened_id(t->as.exist.reqs[i].type, id)) return true;
            return false;
        default: return false;
    }
}

static const Ty *close_box_id(TqFile *f, const Ty *t, uint32_t id, unsigned depth) {
    if (!t || !holds_opened_id(t, id)) return t;
    if (depth > 24u) return ty_unknown(f->cx);
    if (t->kind == TY_OPENED && t->as.opened.id == id) return t->as.opened.exist;
    if (t->kind == TY_ASSOC || t->kind == TY_OPAQUE || t->kind == TY_EXIST) {
        const Ty *closed = tq_result_of(f, t, NULL);
        return closed ? closed : ty_unknown(f->cx);
    }
    if (t->kind == TY_EXIST_META) {
        const Ty *inner = close_box_id(f, t->as.inner, id, depth + 1u);
        return ty_known(inner) ? ty_metatype(f->cx, inner) : ty_unknown(f->cx);
    }
    if (t->kind == TY_METATYPE) {
        const Ty *inner = close_box_id(f, t->as.inner, id, depth + 1u);
        if (!ty_known(inner)) return ty_unknown(f->cx);
        const bool was_exist = t->as.inner->kind == TY_EXIST || t->as.inner->kind == TY_EXIST_META;
        return was_exist ? ty_metatype_exact(f->cx, inner) : ty_metatype(f->cx, inner);
    }
    if (t->kind == TY_REF) {
        const Ty *inner = close_box_id(f, t->as.ref.type, id, depth + 1u);
        return ty_known(inner) ? ty_ref(f->cx, t->as.ref.kind, inner) : ty_unknown(f->cx);
    }
    if (t->kind == TY_TUPLE) {
        TyElem *elems = ONE_NEW_N(f->cx->scratch, TyElem, t->as.tuple.count + 1u);
        for (uint32_t i = 0; i < t->as.tuple.count; ++i) {
            elems[i] = t->as.tuple.elems[i];
            if (!ty_known(elems[i].type = close_box_id(f, elems[i].type, id, depth + 1u))) return ty_unknown(f->cx);
        }
        return ty_tuple(f->cx, elems, t->as.tuple.count);
    }
    if (t->kind == TY_FUNC) {
        TyFunc fn = t->as.func;
        TyParam *params = ONE_NEW_N(f->cx->scratch, TyParam, fn.param_count + 1u);
        for (uint32_t i = 0; i < fn.param_count; ++i) {
            params[i] = fn.params[i];
            if (!ty_known(params[i].type = close_box_id(f, params[i].type, id, depth + 1u))) return ty_unknown(f->cx);
        }
        fn.params = params;
        if (!ty_known(fn.result = close_box_id(f, fn.result, id, depth + 1u))) return ty_unknown(f->cx);
        if (fn.thrown && !ty_known(fn.thrown = close_box_id(f, fn.thrown, id, depth + 1u))) return ty_unknown(f->cx);
        return ty_func(f->cx, &fn);
    }
    if (t->kind == TY_NOMINAL) {
        const Ty **args = ONE_NEW_N(f->cx->scratch, const Ty *, t->as.nominal.arg_count + 1u);
        for (uint32_t i = 0; i < t->as.nominal.arg_count; ++i)
            if (!ty_known(args[i] = close_box_id(f, t->as.nominal.args[i], id, depth + 1u))) return ty_unknown(f->cx);
        return ty_nominal(f->cx, ty_decl(t), args, t->as.nominal.arg_count);
    }
    return ty_close_opened(f->cx, t, id);
}

const Ty *tq_close_boxes(TqFile *f, const Ty *t, const Substs *subs) {
    for (uint32_t i = 0; subs && t && i < subs->sig->param_count; ++i) {
        const Ty *o = tq_opened_core(subs->types[i]);
        if (o) t = close_box_id(f, t, o->as.opened.id, 0);
    }
    return t;
}
