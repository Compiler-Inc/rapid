/* Which of CGFloat and Double a generic parameter is where a call has both (SE-0307), as the stock compiler takes it. Both have
 * the same values, but T.self and the overload for T show it. Measured with 294 calls:
 *   max(g, d)                      Double, and so with `let x: CGFloat = max(g, d)`: the result is converted
 *   let x: Double = max(g, h)      Double: the arguments are converted
 *   let x: CGFloat = max(0, max(g, d))   CGFloat for the outer one: a call that chooses for itself says nothing
 *   let x: Double = first([g])     CGFloat: a type around T fixes it, and the result is converted */
#include "typecheck_internal.h"

static bool is_float(const TcType *t, TcPrimKind kind) { return t->kind == TC_TY_PRIM && t->as.prim == kind; }

static bool is_either(const TcType *t) { return is_float(t, TC_PRIM_DOUBLE) || is_float(t, TC_PRIM_CGFLOAT); }

/* The parameter that `given` is one of the two for. */
typedef struct Found { const TcType *param, *given; bool inside; } Found;

static Found find(TcContext *ctx, TcType *param, TcType *given, bool inside) {
    param = tc_resolve(ctx, param);
    given = tc_resolve(ctx, given);
    if (param->kind == TC_TY_GEN_PARAM) return (Found){is_either(given) ? param : NULL, given, inside};
    if (param->kind == TC_TY_OPTIONAL && given->kind != TC_TY_OPTIONAL) return find(ctx, param->as.inner, given, inside);
    if (param->kind != given->kind) return (Found){0};
    if (param->kind == TC_TY_OPTIONAL || param->kind == TC_TY_ARRAY || param->kind == TC_TY_SET)
        return find(ctx, param->as.inner, given->as.inner, true);
    if (param->kind != TC_TY_NOMINAL || param->as.nominal.type_def_idx != given->as.nominal.type_def_idx) return (Found){0};
    for (uint32_t i = 0; i < param->as.nominal.type_arg_count && i < given->as.nominal.type_arg_count; ++i) {
        const Found f = find(ctx, param->as.nominal.type_args[i], given->as.nominal.type_args[i], true);
        if (f.param) return f;
    }
    return (Found){0};
}

static uint32_t pair_of(const TcSubst *sub, uint32_t id) {
    for (uint32_t i = 0; i < sub->count; ++i)
        if (sub->pairs[i].gen_id == id) return i;
    return UINT32_MAX;
}

/* The variable behind a generic parameter that has a type now. */
static uint32_t last_variable(const TcContext *ctx, const TcType *t) {
    uint32_t id = UINT32_MAX;
    while (t->kind == TC_TY_VAR && t->as.var.id < ctx->tvar_count && ctx->tvars[t->as.var.id].bound) {
        id = t->as.var.id;
        t = ctx->tvars[id].bound;
    }
    return id;
}

static void set_variable(TcContext *ctx, uint32_t id, TcType *t) {
    tc_trail_push(ctx, id);
    ctx->tvars[id].bound = t;
}

/* The types behind T.Magnitude and T.Stride, which follow from T. */
static void forget_members(TcContext *ctx, const TcSubst *sub, uint32_t base, unsigned depth) {
    if (depth > 8u) return;
    for (const TcProjection *p = ctx->projections[base % 4096u]; p; p = p->next) {
        const uint32_t id = p->base_id == base ? p->type->as.gen_param.id : UINT32_MAX;
        for (uint32_t i = 0; id != UINT32_MAX && i < sub->count; ++i) {
            if (sub->pairs[i].gen_id != id) continue;
            const uint32_t var = last_variable(ctx, sub->pairs[i].replacement);
            if (var != UINT32_MAX) set_variable(ctx, var, NULL);
            forget_members(ctx, sub, id, depth + 1u);
        }
    }
}

static bool rebind(TcContext *ctx, TcSubst *sub, uint32_t pair, TcPrimKind kind) {
    const uint32_t id = last_variable(ctx, sub->pairs[pair].replacement), mark = tc_trail_mark(ctx);
    if (id == UINT32_MAX || !is_either(ctx->tvars[id].bound) || is_float(ctx->tvars[id].bound, kind)) return false;
    set_variable(ctx, id, tc_mk_prim(ctx, kind));
    forget_members(ctx, sub, sub->pairs[pair].gen_id, 0);
    if (tc_bind_projections(ctx, sub, false)) return true;
    tc_trail_rollback(ctx, mark);
    return false;
}

bool tc_settle_float(TcContext *ctx, TcSubst *sub, TcType *param, TcType *given, bool chosen, uint64_t *fixed) {
    const Found f = find(ctx, param, given, false);
    const uint32_t pair = f.param ? pair_of(sub, f.param->as.gen_param.id) : UINT32_MAX;
    if (pair == UINT32_MAX || pair >= 64u || (*fixed >> pair & 1u)) return false;
    if (f.inside) *fixed |= UINT64_C(1) << pair;
    else if (chosen || !is_float(f.given, TC_PRIM_DOUBLE)) return false;
    return rebind(ctx, sub, pair, f.given->as.prim);
}

bool tc_settle_float_result(TcContext *ctx, const TcSpecCand *cand, TcSubst *sub, TcType *wanted, uint64_t fixed) {
    TcType *made = cand->ret_type ? tc_resolve(ctx, cand->ret_type) : NULL;
    wanted = tc_unwrap_alias(ctx, tc_resolve(ctx, wanted));
    if (!made || made->kind != TC_TY_GEN_PARAM || wanted->kind != TC_TY_OPTIONAL ||
        !is_float(tc_unwrap_alias(ctx, tc_resolve(ctx, wanted->as.inner)), TC_PRIM_DOUBLE)) return false;
    for (uint32_t i = 0; i < cand->param_count; ++i)
        if (tc_resolve(ctx, cand->params[i].type)->kind == TC_TY_FUNC) return false;
    const uint32_t pair = pair_of(sub, made->as.gen_param.id);
    return pair < 64u && !(fixed >> pair & 1u) && rebind(ctx, sub, pair, TC_PRIM_DOUBLE);
}
