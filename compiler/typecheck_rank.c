#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"

/* Which of two overloads that take the same arguments equally well is the better one. The rules
 * are those of the stock compiler: they compare the declarations, not the use. */

static uint32_t owner_of(const TcSpecCand *c) { return c->declared_in ? c->declared_in - 1u : TC_NO_INDEX; }

static bool in_protocol(const TcContext *ctx, const TcSpecCand *c) {
    uint32_t owner = owner_of(c);
    return owner != TC_NO_INDEX && ctx->typedefs[owner].kind == TC_NOM_PROTOCOL;
}

static bool refines(TcContext *ctx, uint32_t proto, uint32_t other) {
    if (proto == TC_NO_INDEX || other == TC_NO_INDEX) return false;
    const uint32_t *all;
    bool unknown;
    uint32_t count = tc_image_protocols(ctx, proto, &all, &unknown);
    for (uint32_t i = 0; i < count; ++i)
        if (all[i] == other) return true;
    return false;
}

static bool settled(TcContext *ctx, TcImageAnswer answer) {
    if (answer == TC_IMAGE_UNKNOWN) ctx->rank_unknown = true;
    return answer == TC_IMAGE_YES;
}

/* Whether everything the extension around b demands holds in the one around a. */
static bool extension_as_specialized(TcContext *ctx, const TcSpecCand *a, const TcSpecCand *b) {
    TcAside aside;
    const TcImageRules *of_a = tc_extension_rules(ctx, a), *of_b = tc_extension_rules(ctx, b);
    if (of_a->unknown) ctx->rank_unknown = true;
    tc_step_aside(ctx, &aside);
    ctx->cur_file = aside.file;
    tc_image_enter(ctx, owner_of(a), NULL, 0, of_a);
    TcSubst sub = {.self_type = ctx->cur_self_type};
    bool holds = settled(ctx, tc_image_requirements(ctx, of_b, &sub, true));
    tc_step_back(ctx, &aside);
    return holds;
}

/* ---- Types ---- */

/* What the parameters of b stand for when it gets the parameters of a. Called inside a. */
static void open_signature(TcContext *ctx, const TcSpecCand *a, const TcSpecCand *b, TcSubst *open) {
    TcType *self = ctx->cur_self_type;
    uint32_t from = owner_of(a), to = owner_of(b);
    if (to != TC_NO_INDEX) {
        const TcTypeDef *td = &ctx->typedefs[to];
        TcType *as = from == to ? self : td->kind == TC_NOM_CLASS && from != TC_NO_INDEX ? tc_as_superclass(ctx, self, to) : NULL;
        TcTypeArgs args;
        tc_extract_type_args(ctx, as, &args);
        td = &ctx->typedefs[to];
        for (uint32_t i = 0; i < td->gen_param_count; ++i)
            tc_subst_add(open, td->gen_params[i].id, i < args.count ? tc_body_type(ctx, args.items[i])
                                                                    : tc_mk_tvar(ctx, TC_LIT_NONE, false));
        /* An unrelated type leaves Self of b open: it says nothing about the parameters. */
        bool related = as || (td->kind == TC_NOM_PROTOCOL && from != TC_NO_INDEX && refines(ctx, from, to));
        open->self_type = related || !in_protocol(ctx, b) ? self : tc_mk_error(ctx);
    }
    for (uint32_t i = 0; i < b->gen_param_count; ++i)
        tc_subst_add(open, b->gen_params[i].id, tc_mk_tvar(ctx, TC_LIT_NONE, false));
}

static TcType *parameter_type(TcContext *ctx, const TcFuncParamInfo *p, const TcSubst *sub) {
    TcType *type = tc_unwrap_alias(ctx, tc_resolve(ctx, p->type));
    if (p->facts.autoclosure && type->kind == TC_TY_FUNC) type = type->as.func.ret;
    return tc_body_type(ctx, tc_subst(ctx, type, sub, 0));
}

static bool passes(TcContext *ctx, const TcFuncParamInfo *a, const TcFuncParamInfo *b, const TcSubst *own, TcSubst *open) {
    int32_t cost = 0;
    if (a->is_inout != b->is_inout) return false;
    /* A function that may not escape is not one that may. */
    if (a->facts.noescape && b->facts.escaping) return false;
    return tc_assignable(ctx, parameter_type(ctx, a, own), parameter_type(ctx, b, open), &cost) &&
           tc_bind_projections(ctx, open, false);
}

static bool takes_function(TcContext *ctx, const TcSpecCand *c) {
    return c->param_count && tc_unwrap_alias(ctx, tc_resolve(ctx, c->params[c->param_count - 1u].type))->kind == TC_TY_FUNC;
}

/* Hands the parameters of a to b in order. `fewer` is set when b has some that a lacks. */
static bool parameters_pass(TcContext *ctx, const TcSpecCand *a, const TcSpecCand *b, const TcSubst *own, TcSubst *open,
                            bool *fewer) {
    uint32_t na = a->param_count, nb = b->param_count, k = 0;
    if (na > nb) return false;
    bool last = takes_function(ctx, a) && takes_function(ctx, b), fits = true;
    if (last) --na, --nb;
    for (uint32_t i = 0; i < na; ++i, ++k) {
        while (k < nb && nb - k > na - i && b->params[k].has_default) ++k, *fewer = true;
        if (k == nb || (a->params[i].is_variadic && !b->params[k].is_variadic)) return false;
        if (b->params[k].is_variadic && !a->params[i].is_variadic) *fewer = true;
        fits = passes(ctx, &a->params[i], &b->params[k], own, open) && fits;
    }
    for (; k < nb; ++k) {
        if (!b->params[k].has_default && !b->params[k].is_variadic) return false;
        *fewer = true;
    }
    if (last) fits = passes(ctx, &a->params[na], &b->params[nb], own, open) && fits;
    return fits || *fewer;
}

/* Whether what the parameters of b stand for may be copied and may escape where b asks for it.
 * The parameters of the function itself only count with `all`: they decide last. */
static bool plain_enough(TcContext *ctx, const TcSpecCand *b, const TcImageRules *rules, const TcSubst *open, bool all) {
    const TcTypeDef *td = b->declared_in ? &ctx->typedefs[b->declared_in - 1u] : NULL;
    uint32_t outer = td ? td->gen_param_count : 0;
    const TcGenParamInfo *params = td ? td->gen_params : NULL;
    for (uint32_t i = 0; i < outer + (all ? b->gen_param_count : 0); ++i) {
        const TcGenParamInfo *g = i < outer ? &params[i] : &b->gen_params[i - outer];
        TcType *type = tc_subst_lookup(open, g->id);
        type = type ? tc_unwrap_alias(ctx, tc_resolve(ctx, type)) : NULL;
        if (!type || type->kind == TC_TY_VAR || type->kind == TC_TY_ERROR) continue;
        if (!settled(ctx, tc_image_plain(ctx, rules, tc_mk_gen(ctx, g->name, g->id), type))) return false;
    }
    return true;
}

/* A generic parameter inferred only from the contextual result stays
 * unbound when comparing inputs. Its protocols count in compare_bounds.
 * Any other unresolved requirement must still leave ranking undecided. */
static bool result_bounds_only(TcContext *ctx, const TcSpecCand *b, const TcImageRules *rules, TcSubst *open) {
    if (!b->is_wanted || !b->ret_type || !rules->count || rules->unknown) return false;
    bool saw = false;
    for (uint32_t i = 0; i < rules->count; ++i) {
        const TcImageRule *r = &rules->items[i];
        if (r->kind != SDK_REQ_CONFORMS || r->def == TC_NO_INDEX || !r->subject) return false;
        if (r->subject->kind != TC_TY_GEN_PARAM) {
            TcImageRules one = {.items = (TcImageRule *)r, .count = 1};
            if (tc_image_requirements(ctx, &one, open, true) == TC_IMAGE_YES) continue;
            return false;
        }
        uint32_t id = r->subject->as.gen_param.id;
        for (unsigned depth = 0; depth < 8 && id < ctx->gen_slot_cap && ctx->gen_slots[id].projection &&
                                 ctx->gen_slots[id].projection->base &&
                                 ctx->gen_slots[id].projection->base->kind == TC_TY_GEN_PARAM; ++depth)
            id = ctx->gen_slots[id].projection->base->as.gen_param.id;
        TcType *value = tc_subst_lookup(open, id);
        if (!value || tc_resolve(ctx, value)->kind != TC_TY_VAR || !tc_mentions_param(ctx, b->ret_type, id, 0)) {
            TcImageRules one = {.items = (TcImageRule *)r, .count = 1};
            if (tc_image_requirements(ctx, &one, open, true) == TC_IMAGE_YES) continue;
            return false;
        }
        bool local = false;
        for (uint32_t j = 0; j < b->gen_param_count; ++j)
            if (b->gen_params[j].id == id) local = true;
        if (!local) return false;
        for (uint32_t j = 0; j < b->param_count; ++j)
            if (tc_mentions_param(ctx, b->params[j].type, id, 0)) return false;
        saw = true;
    }
    return saw;
}

static bool signature_passes(TcContext *ctx, const TcSpecCand *a, const TcSpecCand *b, bool all) {
    TcSubst own = {.self_type = ctx->cur_self_type}, open = {0};
    const TcImageRules *rules = tc_candidate_rules(ctx, b);
    bool fewer = false;
    open_signature(ctx, a, b, &open);
    if (!tc_bind_projections(ctx, &open, false)) return false;
    bool fits = !rules || tc_image_requirements(ctx, rules, &open, false) != TC_IMAGE_NO;
    bool passed = parameters_pass(ctx, a, b, &own, &open, &fewer);
    if (fits && passed && (a->ref.kind == TC_REF_PROPERTY || a->ref.kind == TC_REF_VAR ||
                           (a->is_wanted && b->is_wanted && a->ret_type && b->ret_type))) {
        /* Passing a projected input such as R.Element need not bind R.
         * If only the result can supply it, using the competing result
         * here would erase R's protocol bounds before compare_bounds. */
        if (!fewer && a->is_wanted && a->gen_param_count == b->gen_param_count && rules && rules->count) {
            for (uint32_t i = 0; i < b->gen_param_count; ++i) {
                TcType *t = tc_subst_lookup(&open, b->gen_params[i].id);
                if (!t || tc_resolve(ctx, t)->kind != TC_TY_VAR) continue;
                if (result_bounds_only(ctx, b, rules, &open)) return false;
                break;
            }
        }
        int32_t cost = 0;
        passed = tc_assignable(ctx, tc_body_type(ctx, tc_subst(ctx, a->ret_type, &own, 0)),
                               tc_body_type(ctx, tc_subst(ctx, b->ret_type, &open, 0)), &cost);
    }
    if (!passed) return false;
    if (fewer) return true;
    if (!fits || !tc_bind_projections(ctx, &open, false) || !plain_enough(ctx, b, rules, &open, all)) return false;
    /* Self of an unrelated protocol satisfies what its own protocol says about it. */
    if (!rules || (open.self_type && open.self_type->kind == TC_TY_ERROR)) return true;
    TcImageAnswer answer = tc_image_requirements(ctx, rules, &open, true);
    if (answer == TC_IMAGE_UNKNOWN && result_bounds_only(ctx, b, rules, &open)) return false;
    return settled(ctx, answer);
}

static bool types_as_specialized(TcContext *ctx, const TcSpecCand *a, const TcSpecCand *b, bool all) {
    TcAside aside;
    const TcImageRules *rules = tc_candidate_rules(ctx, a);
    uint32_t mark = tc_trail_mark(ctx);
    bool strict = ctx->subtype_only;
    tc_step_aside(ctx, &aside);
    ctx->cur_file = aside.file;
    tc_image_enter(ctx, owner_of(a), a->gen_params, a->gen_param_count, rules);
    ctx->subtype_only = true;
    bool fits = signature_passes(ctx, a, b, all);
    ctx->subtype_only = strict;
    tc_step_back(ctx, &aside);
    tc_trail_rollback(ctx, mark);
    return fits;
}

/* ---- Declarations ---- */

static bool takes_pack(const TcSpecCand *c) { return c->from_pack || tc_has_packs(c); }

static bool as_specialized(TcContext *ctx, const TcSpecCand *a, const TcSpecCand *b) {
    if (a->is_generic != b->is_generic) return b->is_generic;
    if (takes_pack(a) != takes_pack(b)) return takes_pack(b);
    if (takes_pack(a)) return true;       /* which of two is better is not found out here */
    bool extension = a->default_protocol != 0;
    if (extension != (b->default_protocol != 0)) {
        /* A non-mutating extension method on a refining protocol shadows a mutating
         * requirement inherited from a super-protocol when called without mutation. */
        if (in_protocol(ctx, a) && in_protocol(ctx, b) && owner_of(a) != owner_of(b)) {
            if (extension && !a->is_mutating && b->is_mutating &&
                refines(ctx, owner_of(a), owner_of(b)) && !refines(ctx, owner_of(b), owner_of(a)) &&
                types_as_specialized(ctx, a, b, false))
                return true;
            if (!extension && a->is_mutating && !b->is_mutating &&
                refines(ctx, owner_of(b), owner_of(a)) && !refines(ctx, owner_of(a), owner_of(b)) &&
                types_as_specialized(ctx, b, a, false))
                return false;
        }
        return !extension;
    }
    if (extension) {
        bool x = extension_as_specialized(ctx, a, b), y = extension_as_specialized(ctx, b, a);
        if (x != y) return x;
    }
    bool protocol = in_protocol(ctx, a);
    if (protocol != in_protocol(ctx, b)) return !protocol;
    /* A requirement that a protocol states again stands for the one it refines. */
    if (protocol && !extension && owner_of(a) != owner_of(b)) {
        bool x = refines(ctx, owner_of(a), owner_of(b)), y = refines(ctx, owner_of(b), owner_of(a));
        if (x != y) return x;
    }
    return types_as_specialized(ctx, a, b, false);
}

/* Of two initializers with one signature the designated one is meant, then a convenience one, then one
 * that a C function or a class method implements. */
static unsigned init_order(const TcContext *ctx, const TcSpecCand *c) {
    SdkForeign foreign;
    if (c->image_id && sdk_foreign(ctx->opts.image, c->image_id, &foreign) &&
        (foreign.kind == SDK_FOREIGN_FUNCTION || (foreign.flags & SDK_FOREIGN_FACTORY))) return 2;
    return c->declaration && (c->declaration->mods & MOD_CONVENIENCE) ? 1 : 0;
}

/* Where the context wants a type, a member that gives T is better than one that gives T?, and so
 * is an initializer for T(x) anywhere. */
static int compare_results(TcContext *ctx, const TcSpecCand *a, const TcSpecCand *b) {
    if (!a->is_wanted || !(a->is_member || a->is_init) || !a->inst_ret || !b->inst_ret) return 0;
    /* The arguments of T can still be open in both. */
    if (a->is_init && b->is_init && a->owner_type_idx == b->owner_type_idx && a->is_failable_init != b->is_failable_init)
        return a->is_failable_init ? 1 : -1;
    TcType *p = tc_resolve(ctx, a->inst_ret), *q = tc_resolve(ctx, b->inst_ret);
    if (p->kind == TC_TY_OPTIONAL && tc_type_same(ctx, p->as.inner, q)) return 1;
    return q->kind == TC_TY_OPTIONAL && tc_type_same(ctx, q->as.inner, p) ? -1 : 0;
}

/* ---- What the call bound ---- */

/* The type with every variable replaced by what it is bound to, as the trial is undone. */
static TcType *settled_binding(TcContext *ctx, TcType *type) {
    TcSubst none = {.pairs = {{UINT32_MAX, type}}, .count = 1};
    type = tc_subst(ctx, type, &none, 0);
    return tc_type_has_variable(ctx, type, 0) || tc_type_has_unknown(ctx, type, 0) ? NULL : type;
}

void tc_keep_bindings(TcContext *ctx, TcSpecCand *cand, const TcSubst *sub) {
    uint32_t owner = cand->owner_type_arg_count, params = cand->constructs ? cand->param_count : 0;
    if (!sub->count) return;
    cand->bound_owner = ARENA_ALLOC_N(&ctx->arena, TcType *, owner + params + 1u);
    cand->bound_params = cand->bound_owner + owner;
    for (uint32_t i = 0; i < owner; ++i) cand->bound_owner[i] = settled_binding(ctx, cand->owner_type_args[i]);
    for (uint32_t i = 0; i < params; ++i) cand->bound_params[i] = settled_binding(ctx, tc_subst(ctx, cand->params[i].type, sub, 0));
}

/* Never is a subtype only of the protocols that it conforms to and of Any. */
static bool is_subtype(TcContext *ctx, TcType *a, TcType *b) {
    int32_t cost = 0;
    const TcType *from = tc_unwrap_alias(ctx, tc_resolve(ctx, a)), *to = tc_unwrap_alias(ctx, tc_resolve(ctx, b));
    if (from->kind == TC_TY_PRIM && from->as.prim == TC_PRIM_NEVER && to->kind != TC_TY_ANY &&
        !(to->kind == TC_TY_NOMINAL && to->as.nominal.type_def_idx < ctx->typedef_count &&
          ctx->typedefs[to->as.nominal.type_def_idx].kind == TC_NOM_PROTOCOL && tc_image_conforms_to(ctx, a, to->as.nominal.name))) return false;
    return tc_assignable(ctx, a, b, &cost);
}

/* Negative when only a converts to b as a subtype. */
static int compare_types(TcContext *ctx, TcType *a, TcType *b) {
    if (!a || !b || tc_type_same(ctx, a, b)) return 0;
    uint32_t mark = tc_trail_mark(ctx);
    bool x = is_subtype(ctx, a, b), y = is_subtype(ctx, b, a);
    tc_trail_rollback(ctx, mark);
    return x == y ? 0 : x ? -1 : 1;
}

/* The parameters of T(x) as one list: every one of the better has to be as good. */
static int compare_parameters(TcContext *ctx, const TcSpecCand *a, const TcSpecCand *b) {
    if (!a->constructs || !b->constructs || a->param_count != b->param_count) return 0;
    int better = 0;
    for (uint32_t i = 0; i < a->param_count; ++i) {
        const TcFuncParamInfo *p = &a->params[i], *q = &b->params[i];
        if (p->is_variadic != q->is_variadic || p->is_inout != q->is_inout) return 0;
        TcType *x = a->bound_params ? a->bound_params[i] : p->type, *y = b->bound_params ? b->bound_params[i] : q->type;
        if (!x && !y && tc_type_same(ctx, p->type, q->type)) continue;
        if (!x || !y) return 0;
        if (tc_type_same(ctx, x, y)) continue;
        int one = compare_types(ctx, x, y);
        if (!one || one == -better) return 0;
        better = one;
    }
    return better;
}

/* Where the use leaves a type to the overload, the one that binds a subtype is better. */
static int compare_bindings(TcContext *ctx, const TcSpecCand *a, const TcSpecCand *b) {
    int sum = compare_parameters(ctx, a, b);
    if (!a->bound_owner || !b->bound_owner || a->owner_type_idx != b->owner_type_idx) return sum;
    for (uint32_t i = 0; i < a->owner_type_arg_count && i < b->owner_type_arg_count; ++i) {
        TcType *x = a->bound_owner[i], *y = b->bound_owner[i];
        int order = compare_types(ctx, x, y);
        /* For the same open receiver argument, prefer a type with a known
         * shape over a bare type parameter, after comparing subtypes. */
        if (!order && x && y && tc_resolve(ctx, a->owner_type_args[i])->kind == TC_TY_VAR &&
            tc_type_same(ctx, a->owner_type_args[i], b->owner_type_args[i])) {
            bool u = tc_unwrap_alias(ctx, x)->kind == TC_TY_GEN_PARAM;
            bool v = tc_unwrap_alias(ctx, y)->kind == TC_TY_GEN_PARAM;
            if (u != v) order = u ? 1 : -1;
        }
        sum += order;
    }
    return sum;
}

/* The protocols a parameter of the declaration itself has to conform to, without those that others imply. */
static uint32_t protocols_asked(TcContext *ctx, const TcImageRules *rules, uint32_t id) {
    uint32_t count = 0;
    for (uint32_t i = 0; rules && i < rules->count; ++i) {
        const TcImageRule *r = &rules->items[i];
        if (r->kind != SDK_REQ_CONFORMS || !r->subject || r->def == TC_NO_INDEX ||
            r->subject->kind != TC_TY_GEN_PARAM || r->subject->as.gen_param.id != id) continue;
        bool implied = false;
        for (uint32_t j = 0; j < rules->count && !implied; ++j) {
            const TcImageRule *o = &rules->items[j];
            implied = o != r && o->kind == SDK_REQ_CONFORMS && o->subject && o->def != TC_NO_INDEX &&
                      tc_type_same(ctx, o->subject, r->subject) &&
                      (o->def == r->def ? j < i : refines(ctx, o->def, r->def));
        }
        count += !implied;
    }
    return count;
}

/* Between two that nothing else decides, the first parameter with more protocols does. */
static int compare_bounds(TcContext *ctx, const TcSpecCand *a, const TcSpecCand *b) {
    if (a->gen_param_count != b->gen_param_count) return 0;
    const TcImageRules *of_a = tc_candidate_rules(ctx, a), *of_b = tc_candidate_rules(ctx, b);
    for (uint32_t i = 0; i < a->gen_param_count; ++i) {
        uint32_t x = protocols_asked(ctx, of_a, a->gen_params[i].id), y = protocols_asked(ctx, of_b, b->gen_params[i].id);
        if (x != y) return x > y ? -1 : 1;
    }
    for (uint32_t i = 0; i < a->gen_param_count; ++i) {
        bool ca = false, cb = false;
        for (uint32_t k = 0; of_a && k < of_a->count; ++k)
            if (of_a->items[k].kind == SDK_REQ_CLASS_BOUND && of_a->items[k].subject &&
                of_a->items[k].subject->kind == TC_TY_GEN_PARAM &&
                of_a->items[k].subject->as.gen_param.id == a->gen_params[i].id) ca = true;
        for (uint32_t k = 0; of_b && k < of_b->count; ++k)
            if (of_b->items[k].kind == SDK_REQ_CLASS_BOUND && of_b->items[k].subject &&
                of_b->items[k].subject->kind == TC_TY_GEN_PARAM &&
                of_b->items[k].subject->as.gen_param.id == b->gen_params[i].id) cb = true;
        if (ca != cb) return ca ? -1 : 1;
    }
    return 0;
}

/* This module goes before the modules it imports, and those before a library: its own declaration hides an equal one. */
static uint32_t distance(const TcSpecCand *c) {
    return c->ref.origin == TC_ORIGIN_IMAGE ? 2u : c->ref.origin == TC_ORIGIN_MODULE ? 1u : 0u;
}

static bool ast_type_same_written(const AstType *a, const AstType *b) {
    while (a && a->kind == TYPE_ATTRIBUTED) a = a->as.attributed.inner;
    while (b && b->kind == TYPE_ATTRIBUTED) b = b->as.attributed.inner;
    if (!a || !b) return a == b;
    if (a->kind != b->kind) return false;
    switch (a->kind) {
        case TYPE_SELF: return true;
        case TYPE_NAMED:
            return sv_eq(a->as.named.name.name, b->as.named.name.name) &&
                   ast_type_same_written(a->as.named.base, b->as.named.base) &&
                   a->as.named.generic_arg_count == b->as.named.generic_arg_count;
        default: return false;
    }
}

static bool where_req_in(const AstGenericReq *r, const AstWhereClause *w) {
    for (uint32_t i = 0; w && i < w->req_count; ++i) {
        const AstGenericReq *o = &w->reqs[i];
        if (o->kind == r->kind && ast_type_same_written(o->lhs, r->lhs) && ast_type_same_written(o->rhs, r->rhs))
            return true;
    }
    return false;
}

static bool where_subsumes(const AstWhereClause *more, const AstWhereClause *less) {
    if (!more || !more->req_count || !less || more->req_count <= less->req_count) return false;
    for (uint32_t i = 0; i < less->req_count; ++i) {
        if (!where_req_in(&less->reqs[i], more)) return false;
    }
    return true;
}

int tc_compare_declarations(TcContext *ctx, const TcSpecCand *a, const TcSpecCand *b) {
    bool x = as_specialized(ctx, a, b), y = as_specialized(ctx, b, a);
    int results = compare_results(ctx, a, b);
    int bindings = compare_bindings(ctx, a, b);
    if (x != y) {
        int better = x ? -1 : 1;
        if (a->is_generic != b->is_generic && results == -better) return 0;
        return better + bindings;
    }
    if (results) return results;
    if (bindings) return bindings;
    if (x && a->gen_param_count && b->gen_param_count) {
        x = types_as_specialized(ctx, a, b, true), y = types_as_specialized(ctx, b, a, true);
        if (x != y) return x ? -1 : 1;
        x = true;
    }
    if (x && a->is_init && b->is_init) {
        unsigned first = init_order(ctx, a), second = init_order(ctx, b);
        if (first != second) return first < second ? -1 : 1;
    }
    if (x && a->constructs && b->constructs && a->param_count == b->param_count) {
        for (uint32_t i = 0; i < a->param_count; ++i) {
            if (!a->params[i].is_variadic || !b->params[i].is_variadic) continue;
            bool au = !a->params[i].label.len || sv_eq_cstr(a->params[i].label, "_");
            bool bu = !b->params[i].label.len || sv_eq_cstr(b->params[i].label, "_");
            if (au != bu) return au ? -1 : 1;
        }
    }
    /* Only where both take the same. */
    if (x && distance(a) != distance(b)) return distance(a) < distance(b) ? -1 : 1;
    if (x) return 0;
    int bounds = compare_bounds(ctx, a, b);
    if (bounds) return bounds;
    if (a->owner_type_idx == b->owner_type_idx) {
        const bool ca = a->extension_where && a->extension_where->req_count;
        const bool cb = b->extension_where && b->extension_where->req_count;
        if (ca != cb) return ca ? -1 : 1;
        if (ca && cb) {
            const bool ab = where_subsumes(a->extension_where, b->extension_where);
            const bool ba = where_subsumes(b->extension_where, a->extension_where);
            if (ab != ba) return ab ? -1 : 1;
        }
    }
    return 0;
}
