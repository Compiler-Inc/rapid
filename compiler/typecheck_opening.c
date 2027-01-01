#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"

/* An argument of type `any P` for a parameter of type T opens its box: T stands for the type
 * inside, and what the call gives has `any P` in its place again. That only works where
 * nothing else of the call has to know the type. */

static bool is_self_type(const TcContext *ctx, const TcType *type) {
    return type->kind == TC_TY_NOMINAL && !type->opaque &&
           type->as.nominal.type_def_idx < ctx->typedef_count &&
           ctx->typedefs[type->as.nominal.type_def_idx].kind == TC_NOM_PROTOCOL &&
           !type->as.nominal.module.len && sv_eq_cstr(type->as.nominal.name, "Self");
}

static bool is_box(TcContext *ctx, const TcType *type) {
    if (type->opaque || tc_image_is_self(ctx, type)) return false;
    if (type->kind == TC_TY_ANY) return !(type->exist & TC_EXIST_SUPPRESSED);
    return type->kind == TC_TY_NOMINAL && type->as.nominal.type_def_idx < ctx->typedef_count &&
           ctx->typedefs[type->as.nominal.type_def_idx].kind == TC_NOM_PROTOCOL;
}

/* Stands for the id of a parameter where Self of a protocol is meant. */
#define SELF_ID UINT32_MAX

/* The names in T.A.B from the parameter `id` on. False if the type is not a member of that. */
static bool names_from(const TcContext *ctx, uint32_t at, uint32_t id, StrView *names, uint32_t *count, unsigned depth) {
    if (at == id) return true;
    if (at >= ctx->gen_slot_cap || depth > 8u) return false;
    const TcGenSlot *slot = &ctx->gen_slots[at];
    if (slot->projection) {
        if (!names_from(ctx, slot->projection->base_id, id, names, count, depth + 1u)) return false;
        names[(*count)++] = slot->projection->member;
        return true;
    }
    if (id != SELF_ID || (!slot->associated && !slot->primary.len)) return false;
    names[(*count)++] = slot->associated ? slot->associated->decl->as.alias_decl.name.name : slot->primary;
    return true;
}

/* Whether the parameter is only named where `any P` can take its place. `side` is 1 where the
 * call gives a value of the type, -1 where it takes one and 0 where the type must be exact. */
static bool can_box_again(TcContext *ctx, TcType *type, uint32_t id, TcType *box, int side, unsigned depth) {
    if (!type || depth > 24u) return true;
    type = tc_unwrap_alias(ctx, tc_resolve(ctx, type));
    switch (type->kind) {
        case TC_TY_GEN_PARAM: {
            StrView names[10];
            uint32_t count = 0;
            return side > 0 || !names_from(ctx, type->as.gen_param.id, id, names, &count, 0) ||
                   (box && count && tc_image_fixed_member(ctx, box, names, count));
        }
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_METATYPE:
            return can_box_again(ctx, type->as.inner, id, box, side, depth + 1u);
        case TC_TY_SET: return can_box_again(ctx, type->as.inner, id, box, 0, depth + 1u);
        case TC_TY_DICT:
            return can_box_again(ctx, type->as.dict.key, id, box, 0, depth + 1u) &&
                   can_box_again(ctx, type->as.dict.val, id, box, side, depth + 1u);
        case TC_TY_TUPLE:
            for (uint32_t i = 0; i < type->as.tuple.count; ++i)
                if (!can_box_again(ctx, type->as.tuple.elems[i].type, id, box, side, depth + 1u)) return false;
            return true;
        case TC_TY_FUNC:
            for (uint32_t i = 0; i < type->as.func.param_count; ++i)
                if (!can_box_again(ctx, type->as.func.params[i].type, id, box, -side, depth + 1u)) return false;
            return can_box_again(ctx, type->as.func.ret, id, box, side, depth + 1u);
        case TC_TY_NOMINAL:
            if (id == SELF_ID && side <= 0 && is_self_type(ctx, type)) return false;
            for (uint32_t i = 0; i < type->as.nominal.type_arg_count; ++i)
                if (!can_box_again(ctx, type->as.nominal.type_args[i], id, box, 0, depth + 1u)) return false;
            return true;
        default: return true;
    }
}

/* Whether a type written with Self and its members can be written with `any P` and theirs instead. */
bool tc_can_box_again(TcContext *ctx, TcType *type, TcType *box) {
    return can_box_again(ctx, type, SELF_ID, box, 1, 0);
}

/* Whether a member can be used on a value of `any P`, whose own type nobody knows. */
static bool usable_on_box(TcContext *ctx, const TcMemberDef *m, TcType *box) {
    for (uint32_t i = 0; i < m->param_count; ++i)
        if (!can_box_again(ctx, m->params[i].type, SELF_ID, box, m->params[i].is_inout ? 0 : -1, 0)) return false;
    return can_box_again(ctx, m->ret_type, SELF_ID, box, 1, 0) && can_box_again(ctx, m->type, SELF_ID, box, 1, 0);
}

/* Leaves the members that can be used on `base` and reports it if there is none. */
uint32_t tc_usable_members(TcContext *ctx, TcType *base, TcMemberDef *ms, uint32_t count, SrcLoc loc) {
    if (!ctx->opts.image || !count || !is_box(ctx, base)) return count;
    uint32_t kept = 0;
    StrView name = ms[0].name;
    for (uint32_t i = 0; i < count; ++i)
        if (usable_on_box(ctx, &ms[i], base)) ms[kept++] = ms[i];
    if (!kept)
        tc_diag_emit(ctx, TC_DIAG_ERROR, loc, "member '%.*s' cannot be used on value of type 'any %s'; consider using "
                     "a generic constraint instead", (int)name.len, name.ptr, tc_ty_str(ctx, base));
    return kept;
}

/* Whether a property of a box has a type that only fits the value inside, so that nothing can be put there. */
bool tc_type_is_boxed(TcContext *ctx, TcType *base, const TcMemberDef *m) {
    return ctx->opts.image && is_box(ctx, base) && !can_box_again(ctx, m->type ? m->type : m->ret_type, SELF_ID, base, 0, 0);
}

/* ---- What is known of an argument before the call is matched ----
 *
 * The box is opened when the call is matched with its arguments, so only where the type of the
 * argument is known by then. It is not where an overload still has to be chosen: `items.first!`
 * is given to T as the box, `items[0]` is opened. */

static bool is_early(TcContext *ctx, const AstExpr *e, unsigned depth);
static bool opens(TcContext *ctx, const TcSpecCand *cand, uint32_t parameter, const AstExpr *arg, TcType *value,
                  uint32_t *id, unsigned depth);

const AstExpr *tc_unwrap_parens(const AstExpr *e) {
    while (e && e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1u && !e->as.tuple.elems[0].label.len) e = e->as.tuple.elems[0].value;
    return e;
}

static TcType *early_type(TcContext *ctx, const AstExpr *e) {
    TcType *type = tc_try_context(ctx, e, NULL);
    return type ? tc_unwrap_alias(ctx, tc_resolve(ctx, type)) : NULL;
}

static bool is_whole_literal(const AstExpr *e) {
    e = tc_unwrap_parens(e);
    return e->kind == EXPR_INT || (e->kind == EXPR_PREFIX && e->as.op_expr.rhs && e->as.op_expr.rhs->kind == EXPR_INT);
}

/* The declared result says what the call gives, or an opened argument does. */
static bool result_is_early(TcContext *ctx, const TcSpecCand *c, const AstCallArg *args, uint32_t count, unsigned depth) {
    for (uint32_t i = 0; i < c->gen_param_count; ++i) {
        if (can_box_again(ctx, c->ret_type, c->gen_params[i].id, NULL, 0, 0)) continue; /* it is not named */
        bool opened = false;
        for (uint32_t k = 0; k < count && !opened; ++k) {
            uint32_t id = 0;
            TcType *type = early_type(ctx, args[k].value);
            opened = type && opens(ctx, c, c->mapping[k], args[k].value, type, &id, depth + 1u) && id == c->gen_params[i].id;
        }
        if (!opened) return false;
    }
    return true;
}

/* One declaration has the labels of the call, or all that have them give the same type. */
static bool one_result(TcContext *ctx, TcSpecCand *cands, uint32_t count, const AstExpr *call, bool shared, unsigned depth) {
    const AstCallArg *args = call->as.call.args;
    uint32_t total = call->as.call.arg_count, n = 0;
    TcSpecCand *only = NULL;
    bool same = shared;
    for (uint32_t i = 0; i < count; ++i) {
        TcSpecCand *c = &cands[i];
        if (!tc_takes_arguments(ctx, c, args, total, call->as.call.trailers, call->as.call.trailer_count)) continue;
        same = same && !tc_names_a_param(ctx, c->ret_type) && (!only || tc_type_same(ctx, only->ret_type, c->ret_type));
        only = c;
        ++n;
    }
    if (n > 1u) return same;
    return !only || result_is_early(ctx, only, args, total, depth);
}

/* The members that a name can mean on this value or type. */
static uint32_t members_named(TcContext *ctx, TcType *base, StrView name, TcSpecCand *out, uint32_t max_out, bool *stored) {
    bool meta = base->kind == TC_TY_METATYPE;
    if (meta) base = tc_unwrap_alias(ctx, tc_resolve(ctx, base->as.inner));
    uint32_t tid = tc_get_type_def_for_type(ctx, base);
    if (tid >= ctx->typedef_count) return 0;
    TcMemberDef *found = TC_SCRATCH_N(ctx, TcMemberDef, max_out);
    uint32_t n = tc_collect_members_rec(ctx, tid, name, meta, !meta, found, max_out, 0);
    for (uint32_t i = 0; i < n; ++i) {
        *stored |= found[i].kind == TC_MEM_VAR || found[i].kind == TC_MEM_LET;
        out[i] = tc_member_to_cand(ctx, &found[i], base, tid, tc_sv_to_cstr(&ctx->arena, name));
    }
    return n;
}

static bool early_member(TcContext *ctx, TcType *base, StrView name, const AstExpr *call, unsigned depth) {
    if (!base || base->kind == TC_TY_ERROR || base->kind == TC_TY_VAR) return false;
    if (base->kind == TC_TY_TUPLE) return true;
    bool stored = false;
    TcSpecCand *cands = TC_SCRATCH_N(ctx, TcSpecCand, TC_MAX_OVERLOAD_CANDS);
    uint32_t n = members_named(ctx, base, name, cands, TC_MAX_OVERLOAD_CANDS, &stored);
    if (!call || stored) return n <= 1u;
    /* What a requirement gives to a type parameter is only known with the choice. */
    return one_result(ctx, cands, n, call, call->kind == EXPR_CALL && base->kind != TC_TY_GEN_PARAM, depth);
}

/* Int(x) can be a number or nil, and Int(2) is a literal. */
static bool early_value_of_type(TcContext *ctx, const AstExpr *call) {
    const AstExpr *callee = call->as.call.callee;
    TcType *type = early_type(ctx, callee);
    if (!type || type->kind != TC_TY_METATYPE) return false;
    type = tc_unwrap_alias(ctx, tc_resolve(ctx, type->as.inner));
    uint32_t tid = tc_get_type_def_for_type(ctx, type);
    if (tid >= ctx->typedef_count || (ctx->typedefs[tid].gen_param_count && callee->kind != EXPR_SPECIALIZE)) return false;
    if (call->as.call.arg_count == 1u && !call->as.call.args[0].label.len && is_whole_literal(call->as.call.args[0].value)) return true;
    bool stored = false, fails = false, works = false;
    TcSpecCand *cands = TC_SCRATCH_N(ctx, TcSpecCand, TC_MAX_OVERLOAD_CANDS);
    uint32_t n = members_named(ctx, tc_mk_meta(ctx, type), sv_from_cstr("init"), cands, TC_MAX_OVERLOAD_CANDS, &stored);
    for (uint32_t i = 0; i < n; ++i) {
        if (!tc_takes_arguments(ctx, &cands[i], call->as.call.args, call->as.call.arg_count, call->as.call.trailers,
                                call->as.call.trailer_count)) continue;
        *(cands[i].is_failable_init ? &fails : &works) = true;
    }
    return !fails || !works;
}

static bool early_call(TcContext *ctx, const AstExpr *call, unsigned depth) {
    const AstExpr *callee = tc_unwrap_parens(call->as.call.callee);
    if (tc_names_type(ctx, callee)) return early_value_of_type(ctx, call);
    if (callee->kind == EXPR_SPECIALIZE) callee = callee->as.specialize.base;
    if (callee->kind == EXPR_MEMBER) {
        const AstExpr *base = callee->as.member.base;
        return is_early(ctx, base, depth + 1u) && early_member(ctx, early_type(ctx, base), callee->as.member.member.name, call, depth);
    }
    if (callee->kind != EXPR_IDENT) return is_early(ctx, callee, depth + 1u);
    StrView name = callee->as.ident.name;
    if (tc_lookup_var_only(ctx, name)) return true;
    TcSymbol **found = TC_SCRATCH_N(ctx, TcSymbol *, TC_MAX_OVERLOAD_CANDS);
    TcSpecCand *cands = TC_SCRATCH_N(ctx, TcSpecCand, TC_MAX_OVERLOAD_CANDS);
    bool stored = false;
    uint32_t n = ctx->cur_self_type ? members_named(ctx, ctx->cur_self_type, name, cands, TC_MAX_OVERLOAD_CANDS, &stored) : 0;
    if (stored) return n == 1u;
    if (!n) {
        n = tc_lookup_funcs(ctx, name, found, TC_MAX_OVERLOAD_CANDS);
        for (uint32_t i = 0; i < n; ++i) cands[i] = tc_sym_to_cand(found[i], NULL);
    }
    /* What the language itself defines, such as type(of:), has several forms. */
    return n && one_result(ctx, cands, n, call, true, depth);
}

/* The elements of an array or dictionary are found without a choice of subscript when the index
 * has the type for them. */
static bool early_element(TcContext *ctx, const TcType *base, const AstExpr *index, unsigned depth) {
    const AstExpr *at = tc_unwrap_parens(index);
    if (base->kind != TC_TY_ARRAY && base->kind != TC_TY_DICT) return false;
    TcType *key = base->kind == TC_TY_ARRAY ? tc_mk_int(ctx) : tc_unwrap_alias(ctx, tc_resolve(ctx, base->as.dict.key));
    if (is_whole_literal(at)) return key->kind == TC_TY_PRIM && tc_type_same(ctx, key, tc_mk_int(ctx));
    if (at->kind == EXPR_STRING || at->kind == EXPR_STRING_INTERP) return tc_type_same(ctx, key, tc_mk_string(ctx));
    if (!is_early(ctx, at, depth + 1u)) return false;
    TcType *type = early_type(ctx, at);
    return type && tc_type_same(ctx, type, key);
}

static bool early_subscript(TcContext *ctx, const AstExpr *e, unsigned depth) {
    const AstExpr *base = e->as.call.callee;
    const AstCallArg *args = e->as.call.args;
    if (!is_early(ctx, base, depth + 1u)) return false;
    TcType *type = early_type(ctx, base);
    if (!type) return false;
    if (e->as.call.arg_count == 1u && !args[0].label.len && early_element(ctx, type, args[0].value, depth)) return true;
    if (e->as.call.arg_count == 1u && sv_eq_cstr(args[0].label, "keyPath")) return false;
    return early_member(ctx, type, sv_from_cstr("subscript"), e, depth);
}

static bool is_early(TcContext *ctx, const AstExpr *e, unsigned depth) {
    if (!e || depth > 16u) return false;
    e = tc_unwrap_parens(e);
    if (tc_names_type(ctx, e)) return true;
    switch (e->kind) {
        case EXPR_SELF: case EXPR_SUPER: case EXPR_CAST: case EXPR_TYPE: return true;
        case EXPR_IDENT: {
            if (tc_lookup_var_only(ctx, e->as.ident.name)) return true;
            return ctx->cur_self_type && early_member(ctx, ctx->cur_self_type, e->as.ident.name, NULL, depth);
        }
        case EXPR_FORCE_UNWRAP: case EXPR_AWAIT: case EXPR_UNSAFE: case EXPR_INOUT:
        case EXPR_CONSUME: case EXPR_COPY:
            return is_early(ctx, e->as.unary.inner, depth + 1u);
        case EXPR_TRY: return sv_eq_cstr(e->as.try_expr.qualifier, "?") ? false : is_early(ctx, e->as.try_expr.expr, depth + 1u);
        case EXPR_TUPLE: return true;
        case EXPR_MEMBER: {
            const AstExpr *base = e->as.member.base;
            return is_early(ctx, base, depth + 1u) && early_member(ctx, early_type(ctx, base), e->as.member.member.name, NULL, depth);
        }
        case EXPR_CALL: return early_call(ctx, e, depth);
        case EXPR_SUBSCRIPT: return early_subscript(ctx, e, depth);
        default: return false;
    }
}

/* `value as any P` asks for the box itself; in parentheses it is a value like any other. */
static bool is_cast(const AstExpr *e) {
    while (e->kind == EXPR_TRY || e->kind == EXPR_AWAIT || e->kind == EXPR_UNSAFE)
        e = e->kind == EXPR_TRY ? e->as.try_expr.expr : e->as.unary.inner;
    return e->kind == EXPR_CAST;
}

static bool opens(TcContext *ctx, const TcSpecCand *cand, uint32_t parameter, const AstExpr *arg, TcType *value,
                  uint32_t *id, unsigned depth) {
    const TcFuncParamInfo *p = &cand->params[parameter];
    TcType *type = tc_unwrap_alias(ctx, tc_resolve(ctx, p->type));
    value = tc_unwrap_alias(ctx, tc_resolve(ctx, value));
    if (p->is_variadic || p->facts.autoclosure) return false;
    if (type->kind == TC_TY_OPTIONAL && value->kind != TC_TY_OPTIONAL) type = tc_unwrap_alias(ctx, tc_resolve(ctx, type->as.inner));
    if (type->kind == TC_TY_METATYPE && value->kind == TC_TY_METATYPE) {
        /* `(any P).self` is the type of the box. */
        if (tc_names_type(ctx, arg) || (arg->kind == EXPR_MEMBER && !arg->as.member.member.backticked &&
                                        sv_eq_cstr(arg->as.member.member.name, "self") &&
                                        tc_names_type(ctx, arg->as.member.base))) return false;
        type = tc_unwrap_alias(ctx, tc_resolve(ctx, type->as.inner));
        value = tc_unwrap_alias(ctx, tc_resolve(ctx, value->as.inner));
    }
    TcType *inner = value->kind == TC_TY_METATYPE && !tc_names_type(ctx, arg) ? tc_unwrap_alias(ctx, tc_resolve(ctx, value->as.inner)) : value;
    if (type->kind != TC_TY_GEN_PARAM || !is_box(ctx, inner)) return false;
    *id = type->as.gen_param.id;
    uint32_t own = 0;
    while (own < cand->gen_param_count && cand->gen_params[own].id != *id) ++own;
    /* With T == S.Element the type inside has to be that of the other argument. */
    if (own == cand->gen_param_count || (cand->equated >> own & 1u)) return false;
    if (!can_box_again(ctx, cand->ret_type, *id, value, 1, 0)) return false;
    for (uint32_t i = 0; i < cand->param_count; ++i)
        if (i != parameter && !can_box_again(ctx, cand->params[i].type, *id, value, cand->params[i].is_inout ? 0 : -1, 0)) return false;
    if (is_cast(arg)) return false;
    TcScratchMark mark = tc_scratch_mark(ctx);
    bool early = is_early(ctx, arg, depth);
    tc_scratch_release(ctx, mark);
    return early;
}

/* Whether this argument opens its box, and for which parameter of the callee. */
bool tc_opens_box(TcContext *ctx, const TcSpecCand *cand, uint32_t parameter, const AstExpr *arg, TcType *value, uint32_t *id) {
    return arg && opens(ctx, cand, parameter, arg, value, id, 0);
}

/* `any P.Type` for T.Type only fits by opening it. */
bool tc_box_type_misfits(TcContext *ctx, const TcSpecCand *cand, uint32_t parameter, const AstExpr *arg, TcType *value) {
    TcType *type = tc_unwrap_alias(ctx, tc_resolve(ctx, cand->params[parameter].type));
    value = tc_unwrap_alias(ctx, tc_resolve(ctx, value));
    if (!arg || type->kind != TC_TY_METATYPE || value->kind != TC_TY_METATYPE ||
        !is_box(ctx, tc_unwrap_alias(ctx, tc_resolve(ctx, value->as.inner)))) return false;
    type = tc_unwrap_alias(ctx, tc_resolve(ctx, type->as.inner));
    bool own = false;
    for (uint32_t i = 0; type->kind == TC_TY_GEN_PARAM && i < cand->gen_param_count; ++i)
        own |= cand->gen_params[i].id == type->as.gen_param.id;
    arg = tc_unwrap_parens(arg);
    if (!own || tc_names_type(ctx, arg)) return false;
    if (arg->kind == EXPR_CALL)
        return arg->as.call.callee->kind == EXPR_IDENT && sv_eq_cstr(arg->as.call.callee->as.ident.name, "type") &&
               arg->as.call.arg_count == 1u && sv_eq_cstr(arg->as.call.args[0].label, "of");
    return arg->kind == EXPR_FORCE_UNWRAP || arg->kind == EXPR_SUBSCRIPT;
}

TcType *tc_boxed_member(TcContext *ctx, TcType *type, StrView name) {
    if (type->kind != TC_TY_NOMINAL) return tc_mk_unknown(ctx);
    TcType *member = tc_image_boxed_member(ctx, type, name);
    return member ? member : tc_mk_unknown(ctx);
}

/* What a loop over a value of `any P` gives where P refines the protocol. NULL for other values. */
TcType *tc_boxed_element(TcContext *ctx, TcType *type, const char *protocol) {
    if (type->kind != TC_TY_NOMINAL || !is_box(ctx, type) ||
        !tc_image_is_kind_of(ctx, type->as.nominal.type_def_idx, sv_from_cstr(protocol))) return NULL;
    return tc_boxed_member(ctx, type, sv_from_cstr("Element"));
}
