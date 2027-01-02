#include "typecheck_internal.h"

/* An operand of an overloaded operator is checked alone and then as an
 * argument of every candidate, and so are the operands inside it. Without a
 * memory the work doubles at every level of nesting. The outcome depends on
 * the expression, the expected type and the scope, as long as no type variable
 * that a trial can still change is involved, and no property has got its type
 * since: before that a check which asked for it had no answer. */
#define TC_CHECK_SLOTS 4096u

struct TcCheckMemo {
    const AstExpr *expr;
    const TcScope *scope;
    const TcSymbol *newest;        /* of the scope */
    uint64_t want;                 /* the expected type, 1 for none */
    uint32_t known_types;          /* ctx->known_property_types at the time */
    TcType *type;
    int32_t cost;
    uint32_t overloads, dots, proto_defaults, omitted;
    bool failed;
    bool recorded;                 /* checked outside of a trial, so the results are stored */
    bool open_result, open_result_whole; /* as in TcContext, for this expression */
};

TcScratchMark tc_scratch_mark(const TcContext *ctx) {
    ArenaBlock *b = ctx->scratch.cur;
    return (TcScratchMark){b, b ? b->used : 0};
}

void tc_scratch_release(TcContext *ctx, TcScratchMark mark) {
    ArenaBlock *b = mark.block ? mark.block : ctx->scratch.head;
    if (!b) return;
    ctx->scratch.cur = b;
    b->used = mark.used;
    while ((b = b->next)) b->used = 0;
}

static uint64_t mix(uint64_t h, uint64_t v) {
    h = (h ^ v) * 0x9E3779B97F4A7C15u;
    return h ^ (h >> 29);
}

static uint64_t mix_name(uint64_t h, StrView name) {
    for (uint32_t i = 0; i < name.len; ++i) h = (h ^ (unsigned char)name.ptr[i]) * 1099511628211u;
    return mix(h, name.len);
}

/* Follows bound variables. NULL for one that is open or bound by the current trial. */
static TcType *settled(const TcContext *ctx, TcType *ty, bool trial_ok) {
    for (unsigned guard = 0; ty && ty->kind == TC_TY_VAR && guard < 128u; ++guard) {
        const TcTypeVar *tv = &ctx->tvars[ty->as.var.id];
        if (!tv->bound || (tv->bound_in_trial && !trial_ok)) return NULL;
        ty = tv->bound;
    }
    return ty && ty->kind != TC_TY_VAR ? ty : NULL;
}

static bool mix_part(const TcContext *ctx, uint64_t *h, TcType *ty, bool trial_ok, unsigned depth) {
    uint64_t part = tc_type_shape(ctx, ty, trial_ok, depth + 1u);
    *h = mix(*h, part);
    return part != 0;
}

/* The expression whose value `use` takes a member or an element of. */
const AstExpr *tc_used_base(const AstExpr *use, bool *optional) {
    const AstExpr *e = use->kind == EXPR_MEMBER ? use->as.member.base : use->as.call.callee;
    while (e) {
        if (e->kind == EXPR_OPTIONAL_CHAIN) *optional = true, e = e->as.unary.inner;
        else if (e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1 && !e->as.tuple.elems[0].label.len)
            e = e->as.tuple.elems[0].value;
        else break;
    }
    return e;
}

/* A number for the type, or 0 if it is not settled. */
uint64_t tc_type_shape(const TcContext *ctx, TcType *ty, bool trial_ok, unsigned depth) {
    if (depth > 32u || !(ty = settled(ctx, ty, trial_ok))) return 0;
    if (ty->shape) return ty->shape;
    const TcOpaque *opaque = ty->opaque;
    uint64_t h = mix(mix((uint64_t)ty->kind + 1u, ty->exist * 2u + ty->implicit_unwrap),
                     (uint64_t)(uintptr_t)(opaque ? opaque->place : NULL));
    bool known = true;
    if (opaque && opaque->base) {
        h = mix_name(h, opaque->member);
        if (!mix_part(ctx, &h, (TcType *)(uintptr_t)opaque->base, trial_ok, depth)) return 0;
    }
    for (uint32_t i = 0; opaque && i < opaque->arg_count; ++i)
        if (!mix_part(ctx, &h, opaque->args[i], trial_ok, depth)) return 0;
    switch (ty->kind) {
        case TC_TY_PRIM: h = mix(h, (uint64_t)ty->as.prim); break;
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: case TC_TY_METATYPE:
            known = mix_part(ctx, &h, ty->as.inner, trial_ok, depth);
            break;
        case TC_TY_DICT:
            known = mix_part(ctx, &h, ty->as.dict.key, trial_ok, depth) &&
                    mix_part(ctx, &h, ty->as.dict.val, trial_ok, depth);
            break;
        case TC_TY_TUPLE:
            h = mix(h, ty->as.tuple.count);
            for (uint32_t i = 0; i < ty->as.tuple.count && known; ++i) {
                h = mix_name(h, ty->as.tuple.elems[i].label);
                known = mix_part(ctx, &h, ty->as.tuple.elems[i].type, trial_ok, depth);
            }
            break;
        case TC_TY_FUNC:
            h = mix(h, ty->as.func.param_count * 4u + ty->as.func.is_throws * 2u + ty->as.func.is_async);
            for (uint32_t i = 0; i < ty->as.func.param_count && known; ++i) {
                const TcFuncParam *p = &ty->as.func.params[i];
                h = mix(h, p->is_variadic * 4u + p->is_inout * 2u + p->facts.autoclosure);
                known = mix_part(ctx, &h, p->type, trial_ok, depth);
            }
            known = known && mix_part(ctx, &h, ty->as.func.ret, trial_ok, depth);
            break;
        case TC_TY_NOMINAL:
            h = mix(h, ty->as.nominal.type_def_idx);
            h = mix_name(h, ty->as.nominal.name);
            h = mix(h, ty->as.nominal.type_arg_count * 2u + ty->as.nominal.sendable_keypath);
            if (ty->as.nominal.type_def_idx < ctx->typedef_count) {
                const TcTypeDef *td = &ctx->typedefs[ty->as.nominal.type_def_idx];
                for (uint32_t i = 0; i < td->part_count && known; ++i) known = mix_part(ctx, &h, td->parts[i], trial_ok, depth);
            }
            for (uint32_t i = 0; i < ty->as.nominal.type_arg_count && known; ++i)
                known = mix_part(ctx, &h, ty->as.nominal.type_args[i], trial_ok, depth);
            break;
        case TC_TY_GEN_PARAM: h = mix(h, ty->as.gen_param.id); break;
        default: break;
    }
    return !known ? 0 : h ? h : 1u;
}

static bool fixed(const TcType *part, bool *closed) {
    *closed &= part->closed;
    return part->shape != 0;
}

/* Every view, stack and builder around a value adds a level to its type, so walking the types at
 * each level multiplies the work. Keep what the walk would find in a type that cannot change.
 * A function type can, because its flags are set after it is made. */
void tc_note_shape(const TcContext *ctx, TcType *ty) {
    bool closed = ty->kind != TC_TY_GEN_PARAM, known = ty->kind != TC_TY_VAR && ty->kind != TC_TY_FUNC;
    ty->closed = false;
    ty->shape = 0;
    bool args_closed = true;
    if (ty->opaque && ty->opaque->base && !fixed(ty->opaque->base, &args_closed)) return;
    for (uint32_t i = 0; ty->opaque && i < ty->opaque->arg_count; ++i)
        if (!fixed(ty->opaque->args[i], &args_closed)) return;
    switch (ty->kind) {
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: case TC_TY_METATYPE:
            known = fixed(ty->as.inner, &closed);
            break;
        case TC_TY_DICT:
            known = fixed(ty->as.dict.key, &closed) && fixed(ty->as.dict.val, &closed);
            break;
        case TC_TY_TUPLE:
            for (uint32_t i = 0; i < ty->as.tuple.count && known; ++i) known = fixed(ty->as.tuple.elems[i].type, &closed);
            break;
        case TC_TY_NOMINAL:
            closed = !sv_eq_cstr(ty->as.nominal.name, "Self");
            if (ty->as.nominal.type_def_idx < ctx->typedef_count) {
                const TcTypeDef *td = &ctx->typedefs[ty->as.nominal.type_def_idx];
                for (uint32_t i = 0; i < td->part_count && known; ++i) known = fixed(td->parts[i], &closed);
            }
            for (uint32_t i = 0; i < ty->as.nominal.type_arg_count && known; ++i)
                known = ty->as.nominal.type_args && ty->as.nominal.type_args[i] && fixed(ty->as.nominal.type_args[i], &closed);
            break;
        default: break;
    }
    if (!known) return;
    ty->shape = tc_type_shape(ctx, ty, false, 0);
    ty->closed = closed && args_closed;
}

static bool is_local_settled(const TcContext *ctx, TcType *ty, uint32_t floor) {
    for (unsigned g = 0; ty && ty->kind == TC_TY_VAR && g < 128u; ++g) {
        if (ty->as.var.id < floor) return false;
        const TcTypeVar *tv = &ctx->tvars[ty->as.var.id];
        if (!tv->bound) return false;
        ty = tv->bound;
    }
    return ty && tc_type_shape(ctx, ty, false, 0) != 0;
}

/* A variable of the scope was read. What it means can change with its type. */
void tc_note_read(TcContext *ctx, const TcSymbol *sym, bool in_env) {
    if (sym->type && !tc_type_shape(ctx, sym->type, false, 0)) {
        if (!ctx->memo_tvar_floor || !is_local_settled(ctx, sym->type, ctx->memo_tvar_floor - 1u)) {
            ++ctx->open_reads;
            if (!in_env || !is_local_settled(ctx, sym->type, 0))
                ++ctx->closure_open_reads;
        }
    }
}

static bool is_remembered(const AstExpr *e) {
    switch (e->kind) {
        case EXPR_BINARY: case EXPR_PREFIX: case EXPR_CALL: case EXPR_SUBSCRIPT: case EXPR_TERNARY: return true;
        case EXPR_TUPLE: return e->as.tuple.elem_count == 1;
        default: return false;
    }
}

static struct TcCheckMemo *memo_slot(TcContext *ctx, const AstExpr *expr, uint64_t want) {
    uint64_t h = mix(mix((uint64_t)(uintptr_t)expr, (uint64_t)(uintptr_t)ctx->cur_scope), want);
    return &ctx->checks[h % TC_CHECK_SLOTS];
}

static const struct TcCheckMemo *find_check(TcContext *ctx, const AstExpr *expr, uint64_t want) {
    if (ctx->lift) return NULL;      /* it wants to see what the operators ask for */
    const struct TcCheckMemo *m = memo_slot(ctx, expr, want);
    return m->expr == expr && m->want == want && m->scope == ctx->cur_scope &&
           m->newest == ctx->cur_scope->syms && m->known_types == ctx->known_property_types &&
           (ctx->silent || m->recorded) ? m : NULL;
}

/* What a `try?` gives can depend on the call around it, and then so does all inside that call. */
static uint64_t with_try(const TcContext *ctx, uint64_t want) {
    return ctx->optional_twice ? mix(want, (uint64_t)(uintptr_t)ctx->optional_try) | 2u : want;
}

bool tc_begin_check(TcContext *ctx, const AstExpr *expr, TcType *expected, TcCheckMark *mark) {
    mark->want = 0;
    if (!expr || !is_remembered(expr) || ctx->in_implicit_chain_base || !ctx->cur_scope)
        return false;
    /* What is done with the result has a say in it. */
    bool optional = false;
    if (ctx->opts.image && ctx->member_of && tc_used_base(ctx->member_of, &optional) == expr) return false;
    uint64_t shape = expected ? tc_type_shape(ctx, expected, true, 0) : 1u, want = with_try(ctx, shape);
    if (!shape) return false;
    if (!ctx->checks) ctx->checks = ARENA_ALLOC_N(&ctx->arena, struct TcCheckMemo, TC_CHECK_SLOTS);
    const struct TcCheckMemo *m = find_check(ctx, expr, want);
    if (!m && expected && ctx->silent) {
        /* Without a context it already has the expected type. Outside of a trial
         * the context can still settle the types of the parts. */
        m = find_check(ctx, expr, with_try(ctx, 1u));
        if (m && (m->failed || tc_type_shape(ctx, m->type, true, 0) != shape)) m = NULL;
    }
    if (m) {
        ctx->spec_cost += m->cost;
        ctx->overload_resolutions += m->overloads;
        ctx->dot_resolutions += m->dots;
        ctx->proto_defaults += m->proto_defaults;
        ctx->spec_omitted += m->omitted;
        ctx->spec_had_error |= m->failed;
        if (m->open_result || ctx->open_result == expr) ctx->open_result = m->open_result ? expr : NULL;
        if (m->open_result) ctx->open_result_whole = m->open_result_whole;
        mark->type = m->type;
        return true;
    }
    *mark = (TcCheckMark){.want = want, .open_reads = ctx->open_reads, .cost = ctx->spec_cost,
                          .overloads = ctx->overload_resolutions, .dots = ctx->dot_resolutions,
                          .proto_defaults = ctx->proto_defaults,
                          .omitted = ctx->spec_omitted,
                          .diags = ctx->diags.count, .thrown = ctx->init_flow.thrown ? ctx->init_flow.thrown->count : 0,
                          .had_error = ctx->spec_had_error};
    ctx->spec_had_error = false;
    return false;
}

void tc_end_check(TcContext *ctx, const AstExpr *expr, TcType *type, const TcCheckMark *mark) {
    if (!mark->want) return;
    bool failed = ctx->spec_had_error;
    ctx->spec_had_error |= mark->had_error;
    /* A check with its messages muted must not stand for one that reports. */
    if (ctx->muted && !ctx->silent) return;
    uint32_t thrown = ctx->init_flow.thrown ? ctx->init_flow.thrown->count : 0;
    if (!type || ctx->open_reads != mark->open_reads || ctx->diags.count != mark->diags || thrown != mark->thrown) return;
    if (!tc_type_shape(ctx, type, true, 0)) return;
    if (!tc_type_shape(ctx, type, false, 0)) {
        /* Variables bound by the trial are open again after it: store the type without them. */
        TcSubst none = {.count = 1, .pairs = {{UINT32_MAX, NULL}}};
        type = tc_subst(ctx, type, &none, 0);
        if (!tc_type_shape(ctx, type, false, 0)) return;
    }
    *memo_slot(ctx, expr, mark->want) = (struct TcCheckMemo){
        .expr = expr, .scope = ctx->cur_scope, .newest = ctx->cur_scope->syms, .want = mark->want, .type = type,
        .known_types = ctx->known_property_types,
        .cost = ctx->spec_cost - mark->cost, .overloads = ctx->overload_resolutions - mark->overloads,
        .dots = ctx->dot_resolutions - mark->dots, .proto_defaults = ctx->proto_defaults - mark->proto_defaults,
        .omitted = ctx->spec_omitted - mark->omitted,
        .failed = failed, .recorded = !ctx->silent,
        .open_result = ctx->open_result == expr, .open_result_whole = ctx->open_result_whole};
}
