#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"

/* The type that all arguments for a generic parameter have in common.
 *
 * An argument is checked with what the ones before it said about T. In two(derived, other) for two<T>(_: T, _: T) that is
 * Derived, which the second one is not: T is the class above both. So when a call does not fit, and only then, the types that
 * the arguments have by themselves are joined, and it is tried once more with the result. Measured with 28 forms:
 *   two classes             the nearest class above both
 *   T and T?, T and nil     T?
 *   a box and what fits it  the box
 *   [A] and [B], A.Type and B.Type   the same of what A and B have in common
 *   anything else           nothing: stock does not go looking for an Any either
 * Literals take the type of the others and count only when there are no others. */

static TcType *plain(TcContext *ctx, TcType *type) { return tc_unwrap_alias(ctx, tc_resolve(ctx, type)); }

static bool is_class(const TcContext *ctx, const TcType *t) {
    return t->kind == TC_TY_NOMINAL && !t->opaque && t->as.nominal.type_def_idx < ctx->typedef_count &&
           ctx->typedefs[t->as.nominal.type_def_idx].kind == TC_NOM_CLASS;
}

static TcType *join_classes(TcContext *ctx, TcType *a, TcType *b) {
    TcType *up = a;
    for (uint32_t i = 0; up && i <= ctx->typedef_count && is_class(ctx, up); ++i) {
        TcType *other = tc_as_superclass(ctx, b, up->as.nominal.type_def_idx);
        if (other && tc_type_same(ctx, other, up)) return up;
        up = tc_image_superclass(ctx, up, up->as.nominal.type_def_idx);
        if (up) up = plain(ctx, up);
    }
    return NULL;
}

static bool takes(TcContext *ctx, TcType *box, TcType *type) {
    if (box->kind != TC_TY_ANY && !tc_is_existential(ctx, box)) return false;
    const uint32_t mark = tc_trail_mark(ctx), missing = ctx->missing_sendable;
    int32_t cost = 0;
    const bool fits = tc_assignable(ctx, type, box, &cost);
    tc_trail_rollback(ctx, mark);
    ctx->missing_sendable = missing;
    return fits;
}

static TcType *join(TcContext *ctx, TcType *a, TcType *b, unsigned depth) {
    a = plain(ctx, a), b = plain(ctx, b);
    if (tc_type_same(ctx, a, b)) return a;
    if (depth > 32u || a->opaque || b->opaque) return NULL;
    if (takes(ctx, a, b)) return a;
    if (takes(ctx, b, a)) return b;
    if (a->kind == TC_TY_OPTIONAL || b->kind == TC_TY_OPTIONAL) {
        TcType *one = join(ctx, a->kind == TC_TY_OPTIONAL ? a->as.inner : a, b->kind == TC_TY_OPTIONAL ? b->as.inner : b, depth + 1u);
        return one ? tc_mk_opt(ctx, one) : NULL;
    }
    if (a->kind == b->kind && (a->kind == TC_TY_ARRAY || a->kind == TC_TY_METATYPE)) {
        TcType *one = join(ctx, a->as.inner, b->as.inner, depth + 1u);
        return one ? tc_intern(ctx, &(TcType){.kind = a->kind, .as.inner = one}) : NULL;
    }
    return is_class(ctx, a) && is_class(ctx, b) ? join_classes(ctx, a, b) : NULL;
}

/* ---- What the arguments give ---- */

typedef struct Sum {
    TcType *typed, *literal;
    bool nil, failed;
    uint32_t count;
} Sum;

static bool names(const TcType *type, uint32_t id) { return type->kind == TC_TY_GEN_PARAM && type->as.gen_param.id == id; }

/* `list`: the elements of the argument are given for T; `lifted`: the parameter is T?. */
static void add(TcContext *ctx, Sum *sum, const AstExpr *arg, bool list, bool lifted) {
    bool literal = false;
    TcType *type = tc_type_alone(ctx, arg, &literal);
    if (type) type = plain(ctx, type);
    if (type && list) type = type->kind == TC_TY_ARRAY ? type->as.inner : NULL;
    if (type && lifted && type->kind == TC_TY_OPTIONAL) type = type->as.inner;
    TcType **into = literal ? &sum->literal : &sum->typed;
    if (type) *into = *into ? join(ctx, *into, type, 0) : type;
    sum->failed |= !type || !*into;
    ++sum->count;
}

static void read(TcContext *ctx, Sum *sum, const TcFuncParamInfo *p, uint32_t id, const AstExpr *arg) {
    TcType *param = tc_resolve(ctx, p->type);
    arg = tc_unwrap_parens(arg);
    if (arg && param->kind == TC_TY_FUNC && names(tc_resolve(ctx, param->as.func.ret), id)) {
        if (!p->facts.autoclosure) {
            if (arg->kind != EXPR_CLOSURE || param->as.func.param_count || arg->as.closure.ret_type || arg->as.closure.body_count != 1) return;
            const AstStmt *s = arg->as.closure.body[0];
            arg = s->kind == STMT_EXPR || s->kind == STMT_RETURN ? tc_unwrap_parens(s->as.expr) : NULL;
        }
        param = tc_resolve(ctx, param->as.func.ret);
    }
    if (!arg) return;
    const bool lifted = param->kind == TC_TY_OPTIONAL, list = param->kind == TC_TY_ARRAY;
    if (lifted || list) param = tc_resolve(ctx, param->as.inner);
    if (!names(param, id)) sum->failed |= tc_mentions_param(ctx, p->type, id, 0);
    else if (arg->kind == EXPR_NIL) sum->nil |= !lifted;
    else if (list && arg->kind == EXPR_ARRAY)
        for (uint32_t i = 0; i < arg->as.array.elem_count; ++i) add(ctx, sum, arg->as.array.elems[i], false, false);
    else add(ctx, sum, arg, list, lifted);
}

bool tc_join_arguments(TcContext *ctx, TcSpecCand *cand, const uint32_t *map, const AstCallArg *args, uint32_t n,
                       const AstTrailingClosure *trailing, uint32_t nt) {
    TcType **joined = NULL;
    for (uint32_t k = 0; k < cand->gen_param_count; ++k) {
        Sum sum = {0};
        for (uint32_t i = 0; i < n + nt && !sum.failed; ++i)
            read(ctx, &sum, &cand->params[map[i]], cand->gen_params[k].id, i < n ? args[i].value : trailing[i - n].closure);
        TcType *type = sum.typed ? sum.typed : sum.literal;
        if (sum.failed || !type || sum.count + sum.nil < 2u) continue;
        if (sum.nil && plain(ctx, type)->kind != TC_TY_OPTIONAL) type = tc_mk_opt(ctx, type);
        if (!joined) joined = ARENA_ALLOC_N(&ctx->arena, TcType *, cand->gen_param_count);
        joined[k] = type;
    }
    cand->joined = joined;
    return joined != NULL;
}

/* ---- Two types without one in common ---- */

static bool is_value_type(const TcContext *ctx, const TcType *t) {
    if (t->kind == TC_TY_ARRAY || t->kind == TC_TY_DICT || t->kind == TC_TY_SET) return true;
    if (t->kind == TC_TY_PRIM) return t->as.prim != TC_PRIM_NEVER;
    if (t->kind != TC_TY_NOMINAL || t->as.nominal.type_def_idx >= ctx->typedef_count || tc_is_any_hashable(ctx, t)) return false;
    const TcTypeDef *td = &ctx->typedefs[t->as.nominal.type_def_idx];
    return td->kind == TC_NOM_STRUCT || td->kind == TC_NOM_ENUM;
}

/* A class can share a superclass, an Optional takes what is in it, and a box takes much. */
TcImageAnswer tc_share_no_type(TcContext *ctx, TcType *a, TcType *b) {
    a = plain(ctx, a), b = plain(ctx, b);
    if (tc_type_same(ctx, a, b)) return TC_IMAGE_NO;
    if (a->kind == TC_TY_ARRAY && b->kind == TC_TY_ARRAY) return tc_share_no_type(ctx, a->as.inner, b->as.inner);
    const bool one = is_class(ctx, a), two = is_class(ctx, b);
    if (a->opaque || b->opaque || (one && two) || !(one || is_value_type(ctx, a)) || !(two || is_value_type(ctx, b))) return TC_IMAGE_UNKNOWN;
    /* CGFloat and Double become each other. */
    if (a->kind == TC_TY_PRIM && b->kind == TC_TY_PRIM && (a->as.prim == TC_PRIM_CGFLOAT || b->as.prim == TC_PRIM_CGFLOAT)) return TC_IMAGE_UNKNOWN;
    return TC_IMAGE_YES;
}
