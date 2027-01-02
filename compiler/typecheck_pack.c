#define _POSIX_C_SOURCE 200809L

#include "typecheck_internal.h"

/* Parameter packs. `repeat P` is a tuple of the one element P with the mark TC_PACK_REPEAT, and what a pack stands
 * for is a tuple with the mark TC_PACK_VALUE. A call opens the packs of its callee: a parameter `repeat P` becomes
 * one parameter for each of its arguments, and each of them has a generic parameter of its own for `each T`. */

typedef struct OpenPack {
    uint32_t id;                   /* of the declared generic parameter */
    uint32_t first, count;         /* its elements in `elems` */
    uint64_t repeated;             /* a bit for each that is `repeat x` in the call */
    bool owner;                    /* of the type around the callee */
    bool counted;                  /* a parameter of the callee says how many there are */
} OpenPack;

struct TcOpenPacks {
    const struct TcOpenPacks *next;
    const TcFuncParamInfo *declared_params;
    const TcGenParamInfo *declared_gens;
    uint32_t declared_param_count, declared_gen_count;
    TcFuncParamInfo *params;
    TcGenParamInfo *gens, *elems;
    uint32_t *declared;            /* for a parameter the one it comes from */
    uint32_t *place;               /* and which element of that one it is */
    uint32_t param_count, gen_count, elem_count;
    OpenPack *packs;
    uint32_t pack_count;
};

static TcType *marked(TcContext *ctx, uint8_t mark, const TcTupleElem *elems, uint32_t count) {
    TcType *t = ARENA_ALLOC(&ctx->arena, TcType);
    t->kind = TC_TY_TUPLE;
    t->exist = mark;
    t->as.tuple.count = count;
    if (count) t->as.tuple.elems = memcpy(ARENA_ALLOC_N(&ctx->arena, TcTupleElem, count), elems, count * sizeof(*elems));
    tc_note_shape(ctx, t);
    return t;
}

TcType *tc_mk_repeat(TcContext *ctx, TcType *pattern) {
    const TcTupleElem one = {.type = pattern};
    return marked(ctx, TC_PACK_REPEAT, &one, 1);
}

TcType *tc_mk_pack(TcContext *ctx, TcType *const *types, uint32_t count) {
    TcTupleElem *elems = count ? TC_SCRATCH_N(ctx, TcTupleElem, count) : NULL;
    for (uint32_t i = 0; i < count; ++i) elems[i] = (TcTupleElem){.type = types[i]};
    return marked(ctx, TC_PACK_VALUE, elems, count);
}

TcType *tc_mk_own_arg(TcContext *ctx, const TcGenParamInfo *param) {
    TcType *own = tc_mk_gen(ctx, param->name, param->id);
    if (!param->is_pack || !ctx->opts.image) return own;
    own = tc_mk_repeat(ctx, own);
    return tc_mk_pack(ctx, &own, 1);
}

/* Whether the argument is what tc_mk_own_arg makes of the parameter `id`. */
bool tc_is_own_arg(TcContext *ctx, const TcType *arg, uint32_t id) {
    if (tc_is_pack(arg)) {
        if (arg->as.tuple.count != 1u || !tc_is_repeat(arg->as.tuple.elems[0].type)) return false;
        arg = tc_resolve(ctx, arg->as.tuple.elems[0].type->as.tuple.elems[0].type);
    }
    return arg->kind == TC_TY_GEN_PARAM && arg->as.gen_param.id == id;
}

bool tc_is_pack(const TcType *ty) {
    return ty && ty->kind == TC_TY_TUPLE && ty->exist == TC_PACK_VALUE;
}

static TcType *pattern_of(TcType *ty) {
    return tc_is_repeat(ty) ? ty->as.tuple.elems[0].type : ty;
}

static bool is_metatype_of_param(TcContext *ctx, TcType *ty) {
    return ty->kind == TC_TY_METATYPE && tc_resolve(ctx, ty->as.inner)->kind == TC_TY_GEN_PARAM;
}

TcType *tc_check_pack_expr(TcContext *ctx, const AstExpr *expr, TcType *expected) {
    if (!ctx->opts.image) return tc_mk_unknown(ctx);
    if (expr->kind == EXPR_REPEAT) {
        TcType *want = expected ? tc_resolve(ctx, expected) : NULL;
        return tc_mk_repeat(ctx, tc_check_expr(ctx, expr->as.unary.inner, tc_is_repeat(want) ? pattern_of(want) : NULL, false));
    }
    TcType *pack = tc_unwrap_alias(ctx, tc_resolve(ctx, tc_check_expr(ctx, expr->as.unary.inner, NULL, false)));
    if (tc_is_repeat(pack)) return pattern_of(pack);
    if (pack->kind == TC_TY_TUPLE && !pack->exist && pack->as.tuple.count == 1 && tc_is_repeat(pack->as.tuple.elems[0].type))
        return pattern_of(pack->as.tuple.elems[0].type);
    return is_metatype_of_param(ctx, pack) ? pack : tc_mk_unknown(ctx);
}

bool tc_names_param(TcContext *ctx, TcType *ty, uint32_t id, unsigned depth) {
    if (!ty || depth > 24u) return false;
    switch (ty->kind) {
        case TC_TY_GEN_PARAM: {
            if (ty->as.gen_param.id == id) return true;
            const TcGenSlot *slot = ty->as.gen_param.id < ctx->gen_slot_cap ? &ctx->gen_slots[ty->as.gen_param.id] : NULL;
            return slot && slot->projection && tc_names_param(ctx, (TcType *)(uintptr_t)slot->projection->base, id, depth + 1u);
        }
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: case TC_TY_METATYPE:
            return tc_names_param(ctx, ty->as.inner, id, depth + 1u);
        case TC_TY_DICT:
            return tc_names_param(ctx, ty->as.dict.key, id, depth + 1u) || tc_names_param(ctx, ty->as.dict.val, id, depth + 1u);
        case TC_TY_TUPLE:
            for (uint32_t i = 0; i < ty->as.tuple.count; ++i)
                if (tc_names_param(ctx, ty->as.tuple.elems[i].type, id, depth + 1u)) return true;
            return false;
        case TC_TY_FUNC:
            for (uint32_t i = 0; i < ty->as.func.param_count; ++i)
                if (tc_names_param(ctx, ty->as.func.params[i].type, id, depth + 1u)) return true;
            return tc_names_param(ctx, ty->as.func.ret, id, depth + 1u);
        case TC_TY_NOMINAL:
            for (uint32_t i = 0; i < ty->as.nominal.type_arg_count; ++i)
                if (tc_names_param(ctx, ty->as.nominal.type_args[i], id, depth + 1u)) return true;
            return false;
        default: return false;
    }
}

/* ---- Replacing ---- */

#define NO_PACK UINT32_MAX
#define UNEVEN (UINT32_MAX - 1u)

/* How many elements the packs named in `ty` have. NO_PACK: none of them is replaced. */
static uint32_t length_of(TcContext *ctx, TcType *ty, const TcSubst *s, uint32_t found) {
    for (uint32_t i = 0; ty && i < s->count && found != UNEVEN; ++i) {
        TcType *r = tc_resolve(ctx, s->pairs[i].replacement);
        const uint32_t id = s->pairs[i].gen_id;
        const bool is_pack = id < ctx->gen_slot_cap && ctx->gen_slots[id].is_pack;
        if ((!is_pack && !tc_is_pack(r)) || !tc_names_param(ctx, ty, id, 0)) continue;
        if (!tc_is_pack(r)) return r->kind == TC_TY_GEN_PARAM ? found : UNEVEN;
        found = found == NO_PACK || found == r->as.tuple.count ? r->as.tuple.count : UNEVEN;
    }
    return found;
}

/* `s` with element `at` in the place of every pack. Whether that is `repeat` of something itself. */
static bool one_round(const TcContext *ctx, const TcSubst *s, uint32_t at, TcSubst *out) {
    bool repeats = false;
    *out = *s;
    for (uint32_t i = 0; i < s->count; ++i) {
        TcType *r = tc_resolve(ctx, s->pairs[i].replacement);
        if (!tc_is_pack(r) || at >= r->as.tuple.count) continue;
        r = tc_resolve(ctx, r->as.tuple.elems[at].type);
        repeats |= tc_is_repeat(r);
        out->pairs[i].replacement = pattern_of(r);
    }
    return repeats;
}

/* The types that `repeat P` stands for. */
static TcType **expand(TcContext *ctx, TcType *repeat, const TcSubst *s, uint32_t depth, uint32_t *count) {
    TcType *pattern = pattern_of(repeat);
    const uint32_t n = length_of(ctx, pattern, s, NO_PACK);
    const uint32_t room = n < UNEVEN ? n : 1u;
    TcType **out = ARENA_ALLOC_N(&ctx->arena, TcType *, room + 1u);
    *count = room;
    if (n == UNEVEN) out[0] = tc_mk_unknown(ctx);
    if (n == NO_PACK) out[0] = tc_mk_repeat(ctx, tc_subst(ctx, pattern, s, depth + 1u));
    for (uint32_t i = 0; n < UNEVEN && i < n; ++i) {
        TcSubst one;
        const bool repeats = one_round(ctx, s, i, &one);
        out[i] = tc_subst(ctx, pattern, &one, depth + 1u);
        if (repeats) out[i] = tc_mk_repeat(ctx, out[i]);
    }
    return out;
}

bool tc_has_repeat(const TcType *ty) {
    if (ty->kind == TC_TY_TUPLE) {
        for (uint32_t i = 0; i < ty->as.tuple.count; ++i)
            if (tc_is_repeat(ty->as.tuple.elems[i].type)) return true;
        return tc_is_repeat(ty);
    }
    for (uint32_t i = 0; ty->kind == TC_TY_FUNC && i < ty->as.func.param_count; ++i)
        if (tc_is_repeat(ty->as.func.params[i].type)) return true;
    return false;
}

TcType *tc_subst_tuple_packs(TcContext *ctx, TcType *ty, const TcSubst *s, uint32_t depth) {
    uint32_t n = 0, room = 8u, some;
    TcTupleElem *es = ARENA_ALLOC_N(&ctx->arena, TcTupleElem, room);
    if (tc_is_repeat(ty)) {
        const bool replaced = length_of(ctx, pattern_of(ty), s, NO_PACK) != NO_PACK;
        TcType **types = expand(ctx, ty, s, depth, &some);
        return replaced ? tc_mk_pack(ctx, types, some) : types[0];
    }
    for (uint32_t i = 0; i < ty->as.tuple.count; ++i) {
        TcTupleElem e = ty->as.tuple.elems[i];
        TcType *own = tc_is_repeat(e.type) ? NULL : tc_subst(ctx, e.type, s, depth + 1u), **types = &own;
        some = 1;
        if (!own) types = expand(ctx, e.type, s, depth, &some);
        if (n + some > room) {
            TcTupleElem *more = ARENA_ALLOC_N(&ctx->arena, TcTupleElem, (n + some) * 2u);
            memcpy(more, es, n * sizeof(*es));
            es = more;
            room = (n + some) * 2u;
        }
        for (uint32_t k = 0; k < some; ++k) es[n++] = (TcTupleElem){k ? sv_empty() : e.label, types[k]};
    }
    if (tc_is_pack(ty)) return marked(ctx, TC_PACK_VALUE, es, n);
    /* There is no tuple of one type. */
    if (n == 1u && !es[0].label.len && !tc_is_repeat(es[0].type)) return es[0].type;
    return tc_mk_tuple(ctx, es, n);
}

TcFuncParam *tc_subst_func_packs(TcContext *ctx, const TcType *ty, const TcSubst *s, uint32_t depth, uint32_t *count) {
    uint32_t n = 0, room = 0;
    const uint32_t given = ty->as.func.param_count;
    TcType ***types = ARENA_ALLOC_N(&ctx->arena, TcType **, given);
    uint32_t *some = ARENA_ALLOC_N(&ctx->arena, uint32_t, given);
    for (uint32_t i = 0; i < given; ++i) {
        TcType *t = ty->as.func.params[i].type;
        if (tc_is_repeat(t)) {
            types[i] = expand(ctx, t, s, depth, &some[i]);
        } else {
            types[i] = ARENA_ALLOC(&ctx->arena, TcType *);
            types[i][0] = tc_subst(ctx, t, s, depth + 1u);
            some[i] = 1u;
        }
        room += some[i];
    }
    TcFuncParam *ps = ARENA_ALLOC_N(&ctx->arena, TcFuncParam, room + 1u);
    for (uint32_t i = 0; i < given; ++i)
        for (uint32_t k = 0; k < some[i]; ++k) {
            ps[n] = ty->as.func.params[i];
            if (k) ps[n].label = sv_empty();
            ps[n++].type = types[i][k];
        }
    *count = n;
    return ps;
}

/* A rule about `each T` holds for every element. False: there is no element `at`. */
bool tc_pack_round(TcContext *ctx, TcType *a, TcType *b, const TcSubst *s, uint32_t at, TcSubst *out) {
    const uint32_t n = length_of(ctx, b, s, length_of(ctx, a, s, NO_PACK));
    if (n >= UNEVEN || at >= n) return false;
    (void)one_round(ctx, s, at, out);
    return true;
}

bool tc_names_pack(TcContext *ctx, TcType *a, TcType *b, const TcSubst *s) {
    return length_of(ctx, b, s, length_of(ctx, a, s, NO_PACK)) != NO_PACK;
}

TcType *tc_repeated(TcType *ty) { return pattern_of(ty); }

/* ---- Calls ---- */

bool tc_has_packs(const TcSpecCand *cand) {
    if (cand->packs) return true;
    for (uint32_t i = 0; i < cand->param_count; ++i)
        if (tc_is_repeat(cand->params[i].type)) return true;
    for (uint32_t i = 0; i < cand->gen_param_count; ++i)
        if (cand->gen_params[i].is_pack) return true;
    return false;
}

void tc_close_packs(TcSpecCand *cand) {
    const struct TcOpenPacks *o = cand->packs;
    if (!o) return;
    cand->params = (TcFuncParamInfo *)(uintptr_t)o->declared_params;
    cand->param_count = o->declared_param_count;
    cand->gen_params = (TcGenParamInfo *)(uintptr_t)o->declared_gens;
    cand->gen_param_count = o->declared_gen_count;
    cand->packs = NULL;
}

static OpenPack *packs_of(TcContext *ctx, const TcSpecCand *cand, uint32_t *count) {
    OpenPack *packs = ARENA_ALLOC_N(&ctx->arena, OpenPack, cand->owner_gen_param_count + cand->gen_param_count + 1u);
    uint32_t n = 0;
    for (uint32_t i = 0; i < cand->owner_gen_param_count; ++i)
        if (cand->owner_gen_params[i].is_pack) packs[n++] = (OpenPack){.id = cand->owner_gen_params[i].id, .owner = true};
    for (uint32_t i = 0; i < cand->gen_param_count; ++i)
        if (cand->gen_params[i].is_pack) packs[n++] = (OpenPack){.id = cand->gen_params[i].id};
    *count = n;
    return packs;
}

static bool count_named(TcContext *ctx, OpenPack *packs, uint32_t count, TcType *pattern, uint32_t n, uint64_t repeated, bool *named) {
    for (uint32_t k = 0; k < count; ++k) {
        if (!tc_names_param(ctx, pattern, packs[k].id, 0)) continue;
        if (packs[k].counted && (packs[k].count != n || packs[k].repeated != repeated)) return false;
        packs[k].counted = *named = true;
        packs[k].count = n;
        packs[k].repeated = repeated;
    }
    return true;
}

static uint64_t repeated_in(const TcType *list, uint32_t first, uint32_t n) {
    uint64_t bits = 0;
    for (uint32_t i = 0; i < n && i < 64u; ++i) bits |= (uint64_t)tc_is_repeat(list->as.tuple.elems[first + i].type) << i;
    return bits;
}

/* What the type of an argument says about the packs inside the type of its parameter, as in `(repeat each T)`. */
static bool count_inside(TcContext *ctx, OpenPack *packs, uint32_t count, TcType *param, TcType *given) {
    bool named = false, ok = true;
    param = tc_unwrap_alias(ctx, tc_resolve(ctx, param));
    given = tc_unwrap_alias(ctx, tc_resolve(ctx, given));
    if (param->kind == TC_TY_OPTIONAL && given->kind != TC_TY_OPTIONAL) return count_inside(ctx, packs, count, param->as.inner, given);
    if (param->kind == TC_TY_TUPLE && !tc_is_repeat(param)) {
        const uint32_t n = param->as.tuple.count;
        const bool same = given->kind == TC_TY_TUPLE && given->exist == param->exist, none = tc_type_same(ctx, given, tc_mk_void(ctx));
        uint32_t at = 0;
        while (at < n && !tc_is_repeat(param->as.tuple.elems[at].type)) ++at;
        if (at == n) {
            for (uint32_t i = 0; same && ok && given->as.tuple.count == n && i < n; ++i)
                ok = count_inside(ctx, packs, count, param->as.tuple.elems[i].type, given->as.tuple.elems[i].type);
            return ok;
        }
        /* There is no tuple of one type. */
        if (!same) return n != 1u || count_named(ctx, packs, count, param->as.tuple.elems[at].type, none ? 0u : 1u, 0, &named);
        if (given->as.tuple.count + 1u < n) return false;
        const uint32_t takes = given->as.tuple.count + 1u - n;
        return count_named(ctx, packs, count, param->as.tuple.elems[at].type, takes, repeated_in(given, at, takes), &named);
    }
    if (param->kind != given->kind) return true;
    switch (param->kind) {
        case TC_TY_NOMINAL:
            if (param->as.nominal.type_def_idx != given->as.nominal.type_def_idx ||
                param->as.nominal.type_arg_count != given->as.nominal.type_arg_count) return true;
            for (uint32_t i = 0; ok && i < param->as.nominal.type_arg_count; ++i)
                ok = count_inside(ctx, packs, count, param->as.nominal.type_args[i], given->as.nominal.type_args[i]);
            return ok;
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: case TC_TY_METATYPE:
            return count_inside(ctx, packs, count, param->as.inner, given->as.inner);
        case TC_TY_FUNC: {
            const uint32_t pn = param->as.func.param_count, gn = given->as.func.param_count;
            uint32_t at = 0;
            while (at < pn && !tc_is_repeat(param->as.func.params[at].type)) ++at;
            if (at == pn) {
                for (uint32_t i = 0; ok && pn == gn && i < pn; ++i)
                    ok = count_inside(ctx, packs, count, param->as.func.params[i].type, given->as.func.params[i].type);
            } else {
                for (uint32_t i = at + 1u; i < pn; ++i)
                    if (tc_is_repeat(param->as.func.params[i].type)) return true;
                if (gn + 1u < pn) return false;
                const uint32_t takes = gn + 1u - pn;
                uint64_t repeated = 0;
                for (uint32_t i = 0; i < takes && i < 64u; ++i)
                    repeated |= (uint64_t)tc_is_repeat(given->as.func.params[at + i].type) << i;
                ok = count_named(ctx, packs, count, param->as.func.params[at].type, takes, repeated, &named);
                for (uint32_t i = 0; ok && i < at; ++i)
                    ok = count_inside(ctx, packs, count, param->as.func.params[i].type, given->as.func.params[i].type);
                for (uint32_t i = at + 1u; ok && i < pn; ++i)
                    ok = count_inside(ctx, packs, count, param->as.func.params[i].type, given->as.func.params[i + takes - 1u].type);
            }
            return ok && count_inside(ctx, packs, count, param->as.func.ret, given->as.func.ret);
        }
        default: return true;
    }
}

static bool names_uncounted(TcContext *ctx, TcType *type, const OpenPack *packs, uint32_t count) {
    for (uint32_t k = 0; k < count; ++k)
        if (!packs[k].counted && tc_names_param(ctx, type, packs[k].id, 0)) return true;
    return false;
}

static TcType *closure_pack_shape(TcContext *ctx, const AstExpr *expr) {
    if (!expr || expr->kind != EXPR_CLOSURE || !expr->as.closure.params_at.line) return NULL;
    const uint32_t n = expr->as.closure.param_count;
    TcFuncParam *ps = n ? TC_SCRATCH_N(ctx, TcFuncParam, n) : NULL;
    for (uint32_t i = 0; i < n; ++i) {
        const AstClosureParam *cp = &expr->as.closure.params[i];
        ps[i] = (TcFuncParam){.type = cp->type ? tc_resolve_ast_type(ctx, cp->type) : tc_mk_tvar(ctx, TC_LIT_NONE, false)};
    }
    TcType *ret = expr->as.closure.ret_type ? tc_resolve_ast_type(ctx, expr->as.closure.ret_type)
                                            : tc_mk_tvar(ctx, TC_LIT_NONE, false);
    return tc_mk_func(ctx, ps, n, ret, expr->as.closure.is_throws, expr->as.closure.is_async);
}

/* Every pack that `repeat P` names has as many elements as the parameter has arguments. */
static bool count_packs(TcContext *ctx, const TcSpecCand *cand, const uint32_t *map, const AstExpr *const *args, uint32_t arg_count,
                        OpenPack *packs, uint32_t count, TcType *expected) {
    for (uint32_t p = 0; p < cand->param_count; ++p) {
        if (!tc_is_repeat(cand->params[p].type)) continue;
        uint32_t n = 0;
        bool named = false;
        uint64_t repeated = 0;
        for (uint32_t i = 0; i < arg_count; ++i) {
            if (map[i] != p) continue;
            if (n < 64u && args[i] && args[i]->kind == EXPR_REPEAT) repeated |= UINT64_C(1) << n;
            ++n;
        }
        if (!count_named(ctx, packs, count, cand->params[p].type, n, repeated, &named)) return false;
        /* A pack from outside of the callee stays one parameter. */
        if (!named && (n != 1u || !repeated)) return false;
    }
    for (uint32_t i = 0; i < arg_count; ++i) {
        TcType *param = cand->params[map[i]].type;
        if (tc_is_repeat(param) || !args[i] || !names_uncounted(ctx, param, packs, count)) continue;
        TcType *given = args[i]->kind == EXPR_CLOSURE ? closure_pack_shape(ctx, args[i]) : tc_try_context(ctx, args[i], NULL);
        if (given && !count_inside(ctx, packs, count, param, given)) return false;
    }
    if (expected && cand->ret_type && names_uncounted(ctx, cand->ret_type, packs, count)) {
        TcType *exp = tc_unwrap_alias(ctx, tc_resolve(ctx, expected));
        if (exp->kind != TC_TY_VAR && exp->kind != TC_TY_ERROR && !tc_type_has_unknown(ctx, exp, 0) &&
            !count_inside(ctx, packs, count, cand->ret_type, exp))
            return false;
    }
    return true;
}

static bool is_opened_as(const struct TcOpenPacks *o, const TcSpecCand *cand, const OpenPack *packs, uint32_t count) {
    if (o->declared_params != cand->params || o->declared_gens != cand->gen_params || o->pack_count != count) return false;
    for (uint32_t i = 0; i < count; ++i)
        if (o->packs[i].id != packs[i].id || o->packs[i].count != packs[i].count || o->packs[i].counted != packs[i].counted ||
            o->packs[i].repeated != packs[i].repeated)
            return false;
    return true;
}

/* What stands in the pack for element `at` of the type `ty`. */
static TcType *in_pack(TcContext *ctx, const OpenPack *pack, uint32_t at, TcType *ty) {
    return pack->repeated >> at & 1u ? tc_mk_repeat(ctx, ty) : ty;
}

static TcType *element_of(TcContext *ctx, const struct TcOpenPacks *o, const OpenPack *pack, uint32_t at) {
    const TcGenParamInfo *e = &o->elems[pack->first + at];
    return in_pack(ctx, pack, at, tc_mk_gen(ctx, e->name, e->id));
}

static void name_elements(TcContext *ctx, struct TcOpenPacks *o, const TcSpecCand *cand) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < o->pack_count; ++i) n += o->packs[i].count;
    o->elems = ARENA_ALLOC_N(&ctx->arena, TcGenParamInfo, n + 1u);
    o->gens = ARENA_ALLOC_N(&ctx->arena, TcGenParamInfo, n + cand->gen_param_count + 1u);
    for (uint32_t i = 0; i < o->pack_count; ++i) {
        OpenPack *pack = &o->packs[i];
        const TcGenParamInfo *from = pack->owner ? cand->owner_gen_params : cand->gen_params;
        while (from->id != pack->id) ++from;
        pack->first = o->elem_count;
        for (uint32_t k = 0; k < pack->count; ++k) {
            TcGenParamInfo *e = &o->elems[o->elem_count++];
            *e = *from;
            e->id = ctx->next_gen_id++;
            e->is_pack = false;
        }
    }
    for (uint32_t i = 0; i < cand->gen_param_count; ++i) {
        if (!cand->gen_params[i].is_pack) {
            o->gens[o->gen_count++] = cand->gen_params[i];
            continue;
        }
        const OpenPack *pack = o->packs;
        while (pack->id != cand->gen_params[i].id) ++pack;
        for (uint32_t k = 0; k < pack->count; ++k) o->gens[o->gen_count++] = o->elems[pack->first + k];
    }
}

static void open_params(TcContext *ctx, struct TcOpenPacks *o, const TcSpecCand *cand) {
    TcSubst sub = {0};
    uint32_t room = cand->param_count;
    for (uint32_t i = 0; i < o->pack_count; ++i) {
        const OpenPack *pack = &o->packs[i];
        TcType **types = pack->count ? TC_SCRATCH_N(ctx, TcType *, pack->count) : NULL;
        for (uint32_t k = 0; k < pack->count; ++k) types[k] = element_of(ctx, o, pack, k);
        if (pack->counted) tc_subst_add(&sub, pack->id, tc_mk_pack(ctx, types, pack->count));
        room += pack->count * cand->param_count;
    }
    o->params = ARENA_ALLOC_N(&ctx->arena, TcFuncParamInfo, room + 1u);
    o->declared = ARENA_ALLOC_N(&ctx->arena, uint32_t, room + 1u);
    o->place = ARENA_ALLOC_N(&ctx->arena, uint32_t, room + 1u);
    for (uint32_t p = 0; p < cand->param_count; ++p) {
        TcType *own = cand->params[p].type, **types = &own;
        uint32_t some = 1;
        if (tc_is_repeat(own)) types = expand(ctx, own, &sub, 0, &some);
        for (uint32_t k = 0; k < some; ++k) {
            TcFuncParamInfo *to = &o->params[o->param_count];
            *to = cand->params[p];
            to->type = types[k];
            if (k) to->label = sv_empty();
            o->declared[o->param_count] = p;
            o->place[o->param_count++] = k;
        }
    }
}

static bool has_owner_pack_param(TcContext *ctx, const TcSpecCand *cand) {
    for (uint32_t i = 0; i < cand->owner_gen_param_count; ++i) {
        if (!cand->owner_gen_params[i].is_pack) continue;
        for (uint32_t p = 0; p < cand->param_count; ++p)
            if (tc_names_param(ctx, cand->params[p].type, cand->owner_gen_params[i].id, 0)) return true;
    }
    return false;
}

/* A member candidate may carry only a prefix of its receiver's arguments.
 * Complete the owner before deciding which parameters are packs. The nominal
 * type owns the full list, including fresh variables created for an init.
 * Never borrow the arguments of a different owner or replace substitutions
 * already made for this call. */
static void complete_owner(TcContext *ctx, TcSpecCand *cand) {
    uint32_t have = cand->owner_type_arg_count, need = cand->owner_gen_param_count;
    if (!cand->is_member || !have || have >= need || need > TC_MAX_SUBSTITUTIONS ||
        cand->owner_type_idx >= ctx->typedef_count || !cand->owner_type_args) return;
    const TcType *owner = cand->self_type;
    if (!owner || owner->kind != TC_TY_NOMINAL || owner->as.nominal.type_def_idx != cand->owner_type_idx ||
        owner->as.nominal.type_arg_count != need || !owner->as.nominal.type_args) return;
    const TcTypeDef *td = &ctx->typedefs[cand->owner_type_idx];
    if (td->gen_params != cand->owner_gen_params || td->gen_param_count != need) return;
    for (uint32_t i = 0; i < have; ++i)
        if (owner->as.nominal.type_args[i] != cand->owner_type_args[i]) return;
    cand->owner_type_args = owner->as.nominal.type_args;
    cand->owner_type_arg_count = need;
}

/* `map` names declared parameters before and opened ones after. */
bool tc_open_packs(TcContext *ctx, TcSpecCand *cand, uint32_t *map, const AstCallArg *arguments, uint32_t n,
                   const AstTrailingClosure *trailing, uint32_t args, TcType *expected) {
    /* Choosing a trailing-closure position can run a nested trial on the
     * same candidate. It leaves its own mapping (or none on failure).
     * Keep the active mapping through pack expansion and argument joining. */
    if (cand->mapping != map) {
        cand->mapping = map;
        cand->accepted = 0;
    }
    complete_owner(ctx, cand);
    if (!ctx->opts.image) return true;
    /* Only a pack takes `repeat x`. */
    for (uint32_t i = 0; i < args; ++i) {
        const AstExpr *value = i < n ? arguments[i].value : trailing[i - n].closure;
        if (value && value->kind == EXPR_REPEAT && !tc_is_repeat(cand->params[map[i]].type)) return false;
    }
    if (!tc_has_packs(cand) && !has_owner_pack_param(ctx, cand)) return true;
    const AstExpr **values = args ? TC_SCRATCH_N(ctx, const AstExpr *, args) : NULL;
    for (uint32_t i = 0; i < args; ++i) values[i] = i < n ? arguments[i].value : trailing[i - n].closure;
    uint32_t count, total = 0;
    OpenPack *packs = packs_of(ctx, cand, &count);
    for (uint32_t i = 0; i < cand->owner_gen_param_count && i < cand->owner_type_arg_count; ++i) {
        TcType *given = tc_resolve(ctx, cand->owner_type_args[i]);
        bool named = false;
        if (tc_is_pack(given))
            (void)count_named(ctx, packs, count, tc_mk_gen(ctx, cand->owner_gen_params[i].name, cand->owner_gen_params[i].id),
                              given->as.tuple.count, repeated_in(given, 0, given->as.tuple.count), &named);
    }
    if (!count_packs(ctx, cand, map, values, args, packs, count, expected)) return false;
    for (uint32_t i = 0; i < count; ++i) total += packs[i].count;
    if (total + count + cand->gen_param_count + cand->owner_gen_param_count > 64u) return false;
    const struct TcOpenPacks *o = ctx->open_packs;
    while (o && !is_opened_as(o, cand, packs, count)) o = o->next;
    if (!o) {
        struct TcOpenPacks *made = ARENA_ALLOC(&ctx->arena, struct TcOpenPacks);
        *made = (struct TcOpenPacks){.next = ctx->open_packs, .declared_params = cand->params, .declared_gens = cand->gen_params,
                                     .declared_param_count = cand->param_count, .declared_gen_count = cand->gen_param_count,
                                     .packs = packs, .pack_count = count};
        name_elements(ctx, made, cand);
        open_params(ctx, made, cand);
        o = ctx->open_packs = made;
    }
    uint32_t *seen = cand->param_count ? TC_SCRATCH_N(ctx, uint32_t, cand->param_count) : NULL;
    uint32_t *first = cand->param_count ? TC_SCRATCH_N(ctx, uint32_t, cand->param_count) : NULL;
    for (uint32_t i = 0; i < cand->param_count; ++i) seen[i] = 0;
    for (uint32_t i = o->param_count; i-- > 0;) first[o->declared[i]] = i;
    for (uint32_t i = 0; i < args; ++i) {
        const uint32_t p = map[i];
        map[i] = first[p] + (tc_is_repeat(cand->params[p].type) ? seen[p]++ : 0u);
    }
    cand->packs = o;
    cand->params = o->params;
    cand->param_count = o->param_count;
    cand->gen_params = o->gens;
    cand->gen_param_count = o->gen_count;
    return true;
}

/* What the packs themselves stand for, once every generic parameter has its type or variable. */
bool tc_bind_packs(TcContext *ctx, TcSpecCand *cand, TcSubst *sub) {
    const struct TcOpenPacks *o = cand->packs;
    for (uint32_t i = 0; o && i < o->pack_count; ++i) {
        const OpenPack *pack = &o->packs[i];
        TcType **types = pack->count ? TC_SCRATCH_N(ctx, TcType *, pack->count) : NULL;
        TcType *given = pack->owner ? tc_subst_lookup(sub, pack->id) : NULL;
        if (given) given = tc_resolve(ctx, given);
        if (!pack->counted) {
            /* Only an argument could say how many there are. */
            if (given && tc_is_pack(given)) continue;
            cand->saw_unknown = true;
            if (!given) tc_subst_add(sub, pack->id, tc_mk_unknown(ctx));
            continue;
        }
        if (tc_is_pack(given) && given->as.tuple.count != pack->count) return false;
        for (uint32_t k = 0; k < pack->count; ++k) {
            const uint32_t id = o->elems[pack->first + k].id;
            if (!pack->owner) {
                types[k] = in_pack(ctx, pack, k, tc_subst_lookup(sub, id));
                continue;
            }
            TcType *one = tc_is_pack(given) ? tc_resolve(ctx, given->as.tuple.elems[k].type) : tc_mk_tvar(ctx, TC_LIT_NONE, false);
            if (tc_is_pack(given) && tc_is_repeat(one) != (pack->repeated >> k & 1u)) return false;
            tc_subst_add(sub, id, pattern_of(one));
            types[k] = in_pack(ctx, pack, k, pattern_of(one));
        }
        if (!pack->owner) tc_subst_add(sub, pack->id, tc_mk_pack(ctx, types, pack->count));
        else if (!given) return false;
        else if (!tc_is_pack(given) && !tc_unify(ctx, given, tc_mk_pack(ctx, types, pack->count), NULL)) return false;
    }
    return true;
}

/* `where repeat each T: P` in the names of the declaration: they hide those of the elements. */
void tc_push_packs(TcContext *ctx, const TcSpecCand *cand) {
    const struct TcOpenPacks *o = cand->packs;
    for (uint32_t i = 0; o && i < o->declared_gen_count; ++i)
        if (o->declared_gens[i].is_pack) {
            TcGenParamInfo one = o->declared_gens[i];
            tc_push_gen_params(ctx, &one, 1);
        }
}

/* The elements as replacements for the packs. False: `ty` names none of them. */
bool tc_pack_elements(TcContext *ctx, const TcSpecCand *cand, TcType *a, TcType *b, TcSubst *out) {
    const struct TcOpenPacks *o = cand->packs;
    *out = (TcSubst){0};
    bool named = false;
    for (uint32_t i = 0; o && i < o->pack_count; ++i) {
        const OpenPack *pack = &o->packs[i];
        TcType **types = pack->count ? TC_SCRATCH_N(ctx, TcType *, pack->count) : NULL;
        for (uint32_t k = 0; k < pack->count; ++k) types[k] = element_of(ctx, o, pack, k);
        tc_subst_add(out, pack->id, pack->counted ? tc_mk_pack(ctx, types, pack->count) : tc_mk_unknown(ctx));
        named |= tc_names_param(ctx, a, pack->id, 0) || (b && tc_names_param(ctx, b, pack->id, 0));
    }
    return named;
}

uint32_t tc_longest_pack(const TcSpecCand *cand) {
    uint32_t most = 0;
    for (uint32_t i = 0; cand->packs && i < cand->packs->pack_count; ++i)
        if (cand->packs->packs[i].count > most) most = cand->packs->packs[i].count;
    return most;
}

/* Tells of the call in the parameters that are written. */
void tc_record_packs(TcContext *ctx, const TcSpecCand *cand, const TcSubst *sub, const uint32_t *map, TcCallResolution *call) {
    const struct TcOpenPacks *o = cand->packs;
    if (!o) return;
    uint32_t *to = ARENA_ALLOC_N(&ctx->arena, uint32_t, call->argument_count + 1u);
    uint32_t *place = ARENA_ALLOC_N(&ctx->arena, uint32_t, call->argument_count + 1u);
    for (uint32_t i = 0; i < call->argument_count; ++i) {
        to[i] = o->declared[map[i]];
        place[i] = o->place[map[i]];
    }
    TcType **types = ARENA_ALLOC_N(&ctx->arena, TcType *, o->declared_param_count + 1u);
    for (uint32_t i = 0; i < o->declared_param_count; ++i) types[i] = tc_subst(ctx, o->declared_params[i].type, sub, 0);
    call->argument_to_parameter = to;
    call->argument_in_pack = place;
    call->parameter_types = types;
    call->parameter_count = o->declared_param_count;
}

const TcGenParamInfo *tc_declared_gens(const TcSpecCand *cand, uint32_t *count) {
    *count = cand->packs ? cand->packs->declared_gen_count : cand->gen_param_count;
    return cand->packs ? cand->packs->declared_gens : cand->gen_params;
}
