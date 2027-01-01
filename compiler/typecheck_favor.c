#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"

/* Which overloads of a call the stock compiler tries first.
 *
 * It does not compare all of them. From what the arguments are by themselves it picks some that look best, tries
 * these, and when one of them fits it never looks at the others, even if one of those would convert less or is the
 * only one without @_disfavoredOverload. So the choice of an overload has two steps: the favoured ones here, then the
 * comparison (typecheck_call.c, typecheck_rank.c) of those that are left.
 *
 * The rules were measured with -Xfrontend -debug-constraints, which prints the points and the favoured choices:
 * 1. f(...) for a function that is found by its name alone: when at most one overload has as many parameters as there
 *    are arguments, those that take this number with or without all defaults are favoured, whatever the types are.
 * 2. x.f(a), T(a): with one argument without a label the overload whose only parameter has just its type.
 * 3. Otherwise every argument gives points for its parameter, 10 for a type that passes as it is or as a subtype, 3 for
 *    a literal, none for what has no type of its own yet (a closure, `.member`, nil). The average counts, and the best are
 *    favoured. With nothing but literals only a parameter of the usual type of the literal gives any.
 *    One that a function reaches only by losing @Sendable in mode 6 is an error, so it does not count as fitting.
 * 4. Rule 3 is left out when an overload has T inside of another type, demands that two types are equal or gives a T!.
 */

typedef enum ArgKind { ARG_OPEN = 0, ARG_LITERAL, ARG_TYPED, ARG_UNSURE } ArgKind;

typedef struct Arg {
    ArgKind kind;
    TcType *type;         /* of a literal the usual one; NULL for a list or dictionary */
    TcTypeKind list;      /* TC_TY_ARRAY, TC_TY_DICT or 0 */
} Arg;

enum { DROPPED = -1 };

static TcType *plain(TcContext *ctx, TcType *type) { return tc_unwrap_alias(ctx, tc_resolve(ctx, type)); }

/* ---- What an argument is by itself ---- */

static bool is_arithmetic(StrView op) { return op.len == 1 && memchr("+-*/%", op.ptr[0], 5) != NULL; }

/* The usual type of a literal, also of arithmetic on nothing but literals. NULL for anything else. */
static TcType *usual_type(TcContext *ctx, const AstExpr *e, unsigned depth) {
    e = tc_unwrap_parens(e);
    if (!e || depth > 200u) return NULL;
    switch (e->kind) {
        case EXPR_INT: return tc_mk_int(ctx);
        case EXPR_FLOAT: return tc_mk_double(ctx);
        case EXPR_BOOL: return tc_mk_bool(ctx);
        case EXPR_STRING: case EXPR_STRING_INTERP: return tc_mk_string(ctx);
        case EXPR_POUND_EXPR:
            if (e->as.pound.macro || e->as.pound.expansion) return NULL;
            if (sv_eq_cstr(e->as.pound.name, "line") || sv_eq_cstr(e->as.pound.name, "column")) return tc_mk_int(ctx);
            return sv_eq_cstr(e->as.pound.name, "file") || sv_eq_cstr(e->as.pound.name, "fileID") ||
                   sv_eq_cstr(e->as.pound.name, "filePath") || sv_eq_cstr(e->as.pound.name, "function") ? tc_mk_string(ctx) : NULL;
        case EXPR_PREFIX: {
            if (!sv_eq_cstr(e->as.op_expr.op, "-") && !sv_eq_cstr(e->as.op_expr.op, "+")) return NULL;
            TcType *t = usual_type(ctx, e->as.op_expr.rhs, depth + 1u);
            return t && t->kind == TC_TY_PRIM && (t->as.prim == TC_PRIM_INT || t->as.prim == TC_PRIM_DOUBLE) ? t : NULL;
        }
        case EXPR_BINARY: {
            if (!is_arithmetic(e->as.op_expr.op)) return NULL;
            TcType *a = usual_type(ctx, e->as.op_expr.lhs, depth + 1u), *b = a ? usual_type(ctx, e->as.op_expr.rhs, depth + 1u) : NULL;
            if (!b || a->as.prim == TC_PRIM_BOOL || b->as.prim == TC_PRIM_BOOL) return NULL;
            if ((a->as.prim == TC_PRIM_STRING) != (b->as.prim == TC_PRIM_STRING)) return NULL;
            if (a->as.prim == TC_PRIM_STRING) return sv_eq_cstr(e->as.op_expr.op, "+") ? a : NULL;
            return a->as.prim == TC_PRIM_DOUBLE ? a : b;
        }
        default: return NULL;
    }
}

/* The type that a value has whatever it is passed to. */
static Arg typed_argument(TcContext *ctx, const AstExpr *e) {
    const bool silent = ctx->silent, failed = ctx->spec_had_error, vague = ctx->spec_vague;
    const int32_t cost = ctx->spec_cost;
    const uint32_t mark = tc_trail_mark(ctx), dots = ctx->dot_resolutions, overloads = ctx->overload_resolutions;
    ctx->silent = true;
    ctx->spec_had_error = false;
    ctx->open_result = NULL;
    TcType *t = plain(ctx, tc_check_expr(ctx, e, NULL, false));
    Arg arg = {.kind = ARG_TYPED, .type = t};
    bool optional = false;
    while (e->kind == EXPR_TRY || e->kind == EXPR_AWAIT || e->kind == EXPR_UNSAFE) {
        optional |= e->kind == EXPR_TRY && sv_eq_cstr(e->as.try_expr.qualifier, "?");
        e = tc_unwrap_parens(e->kind == EXPR_TRY ? e->as.try_expr.expr : e->as.unary.inner);
    }
    if (ctx->spec_had_error || tc_type_has_unknown(ctx, t, 0) || tc_is_c_typedef(ctx, t)) arg.kind = ARG_UNSURE;
    else if (ctx->open_result == e) {
        arg.kind = ctx->open_result_whole ? ARG_OPEN : ARG_UNSURE;
        arg.type = NULL;
        /* Generic results can still take context. For a join, try? also gives an optional
         * of the type inferred by the call alone. Save it before rolling back the trial. */
        if (arg.kind == ARG_OPEN && optional && t->kind == TC_TY_OPTIONAL) {
            TcType *inner = tc_literal_default(ctx, t->as.inner);
            if (!tc_type_has_variable(ctx, inner, 0)) arg.type = tc_mk_opt(ctx, tc_image_written_out(ctx, inner));
        }
    } else if (t->kind == TC_TY_VAR) {
        const TcLitKind usual = ctx->tvars[t->as.var.id].lit_kind;
        arg.type = usual == TC_LIT_INT ? tc_mk_int(ctx) : usual == TC_LIT_FLOAT ? tc_mk_double(ctx) : usual == TC_LIT_STRING ? tc_mk_string(ctx) : NULL;
        if (!arg.type) arg.kind = ARG_UNSURE;
    } else if (tc_type_has_variable(ctx, t, 0) || (t->kind == TC_TY_OPTIONAL && t->implicit_unwrap)) arg.kind = ARG_UNSURE;
    else arg.type = tc_image_written_out(ctx, t);
    tc_trail_rollback(ctx, mark);
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    ctx->spec_vague = vague;
    ctx->spec_cost = cost;
    ctx->dot_resolutions = dots;
    ctx->overload_resolutions = overloads;
    return arg;
}

static Arg read_argument(TcContext *ctx, const AstExpr *e) {
    e = tc_unwrap_parens(e);
    if (!e) return (Arg){.kind = ARG_UNSURE};
    TcType *usual = usual_type(ctx, e, 0);
    if (usual) return (Arg){.kind = ARG_LITERAL, .type = usual};
    switch (e->kind) {
        case EXPR_ARRAY: return (Arg){.kind = ARG_LITERAL, .list = TC_TY_ARRAY};
        case EXPR_DICT: return (Arg){.kind = ARG_LITERAL, .list = TC_TY_DICT};
        case EXPR_CLOSURE: case EXPR_NIL: case EXPR_KEYPATH: case EXPR_TERNARY: case EXPR_IF: case EXPR_SWITCH: case EXPR_REGEX:
            return (Arg){.kind = ARG_OPEN};
        case EXPR_INOUT: case EXPR_POUND_EXPR: case EXPR_REPEAT: case EXPR_EACH: case EXPR_DO: case EXPR_IF_CONFIG:
            return (Arg){.kind = ARG_UNSURE};
        default: return tc_awaits_context(e, 0) ? (Arg){.kind = ARG_OPEN} : typed_argument(ctx, e);
    }
}

/* ---- What an overload takes ---- */

static bool is_owner_parameter(TcContext *ctx, const TcSpecCand *c, const TcType *type) {
    for (uint32_t i = 0; i < c->owner_gen_param_count; ++i) if (c->owner_gen_params[i].id == type->as.gen_param.id) return true;
    return tc_image_is_self(ctx, type);
}

/* Whether a generic parameter stands in the type; with `c` only one of that declaration itself, or an associated type. */
static bool mentions_parameter(TcContext *ctx, TcType *type, const TcSpecCand *c) {
    type = plain(ctx, type);
    switch (type->kind) {
        case TC_TY_GEN_PARAM: return !c || !is_owner_parameter(ctx, c, type);
        case TC_TY_ERROR: case TC_TY_VAR: return true;
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: case TC_TY_METATYPE: return mentions_parameter(ctx, type->as.inner, c);
        case TC_TY_DICT: return mentions_parameter(ctx, type->as.dict.key, c) || mentions_parameter(ctx, type->as.dict.val, c);
        case TC_TY_TUPLE:
            for (uint32_t i = 0; i < type->as.tuple.count; ++i) if (mentions_parameter(ctx, type->as.tuple.elems[i].type, c)) return true;
            return false;
        case TC_TY_FUNC:
            for (uint32_t i = 0; i < type->as.func.param_count; ++i) if (mentions_parameter(ctx, type->as.func.params[i].type, c)) return true;
            return mentions_parameter(ctx, type->as.func.ret, c);
        case TC_TY_NOMINAL:
            for (uint32_t i = 0; i < type->as.nominal.type_arg_count; ++i)
                if (mentions_parameter(ctx, type->as.nominal.type_args[i], c)) return true;
            return false;
        default: return false;
    }
}

/* A generic parameter of the declaration or of the type around it, or Self; not an associated type of one. */
static bool is_parameter(TcContext *ctx, const TcSpecCand *c, TcType *type) {
    if (type->kind != TC_TY_GEN_PARAM) return false;
    for (uint32_t i = 0; i < c->gen_param_count; ++i) if (c->gen_params[i].id == type->as.gen_param.id) return true;
    return is_owner_parameter(ctx, c, type);
}

static TcType *parameter(TcContext *ctx, const TcFuncParamInfo *p) {
    TcType *type = plain(ctx, p->type);
    return p->facts.autoclosure && type->kind == TC_TY_FUNC ? plain(ctx, type->as.func.ret) : type;
}

/* Rule 4. */
static bool is_simple(TcContext *ctx, const TcSpecCand *c) {
    TcType *result = c->ret_type ? tc_resolve(ctx, c->ret_type) : NULL;
    if (result && result->kind == TC_TY_OPTIONAL && result->implicit_unwrap) return false;
    const TcImageRules *rules = tc_candidate_rules(ctx, c);
    for (uint32_t i = 0; rules && i < rules->count; ++i) if (rules->items[i].kind == SDK_REQ_SAME_TYPE) return false;
    if (rules && rules->unknown) return false;
    for (uint32_t i = 0; i < c->param_count; ++i) {
        TcType *type = plain(ctx, c->params[i].type);
        if (c->params[i].is_variadic ? mentions_parameter(ctx, type, NULL) : !is_parameter(ctx, c, type) && mentions_parameter(ctx, type, NULL)) return false;
    }
    return true;
}

static bool accepts(TcContext *ctx, TcType *type, TcType *want) {
    const uint32_t mark = tc_trail_mark(ctx);
    int32_t cost = 0;
    const bool fits = tc_assignable(ctx, type, want, &cost);
    tc_trail_rollback(ctx, mark);
    return fits;
}

/* Whether each rule about `param` holds when it is `type`. A rule about others too is not decided here. */
static bool satisfies(TcContext *ctx, const TcSpecCand *c, TcType *param, TcType *type) {
    const TcImageRules *rules = tc_candidate_rules(ctx, c);
    const bool self = tc_image_is_self(ctx, param);
    const uint32_t mark = tc_trail_mark(ctx);
    bool holds = true;
    for (uint32_t i = 0; rules && i < rules->count && holds; ++i) {
        TcImageRules one = {.items = &rules->items[i], .count = 1};
        TcSubst sub = {.self_type = self ? type : NULL};
        if (!self) tc_subst_add(&sub, param->as.gen_param.id, type);
        TcType *subject = tc_resolve(ctx, tc_subst(ctx, rules->items[i].subject, &sub, 0));
        if (mentions_parameter(ctx, subject, NULL) && !tc_type_same(ctx, subject, type)) continue;
        holds = tc_image_requirements(ctx, &one, &sub, true) != TC_IMAGE_NO;
    }
    tc_trail_rollback(ctx, mark);
    return holds;
}

static int points_of_type(TcContext *ctx, const TcSpecCand *c, TcType *type, TcType *want) {
    if (tc_type_same(ctx, type, want)) return 10;
    if (is_parameter(ctx, c, want)) return satisfies(ctx, c, want, type) ? 10 : DROPPED;
    if (type->kind == TC_TY_PRIM && want->kind == TC_TY_PRIM)
        return type->as.prim == TC_PRIM_CGFLOAT && want->as.prim == TC_PRIM_DOUBLE ? 9 : DROPPED;
    unsigned have = 0, asked = 0;
    while (type->kind == TC_TY_OPTIONAL) type = plain(ctx, type->as.inner), ++have;
    while (want->kind == TC_TY_OPTIONAL) want = plain(ctx, want->as.inner), ++asked;
    if (have || asked) return asked < have ? DROPPED : points_of_type(ctx, c, type, want);
    if (type->kind == TC_TY_TUPLE && want->kind == TC_TY_TUPLE) return type->as.tuple.count == want->as.tuple.count ? 10 : DROPPED;
    if (type->kind == TC_TY_ARRAY && tc_is_pointer_parameter(ctx, want)) {
        int32_t cost = 0;
        const uint32_t mark = tc_trail_mark(ctx);
        const bool passes = tc_pointer_argument(ctx, type, want, false, false, tc_is_of_header(ctx, c), &cost);
        tc_trail_rollback(ctx, mark);
        return passes ? 10 : DROPPED;
    }
    bool above = want->kind == TC_TY_ANY ||
                 (want->kind == TC_TY_METATYPE && type->kind == TC_TY_METATYPE && tc_is_existential(ctx, want->as.inner));
    if (want->kind == TC_TY_NOMINAL && !want->opaque && want->as.nominal.type_def_idx < ctx->typedef_count) {
        const TcTypeDef *td = &ctx->typedefs[want->as.nominal.type_def_idx];
        above |= td->kind == TC_NOM_PROTOCOL || td->kind == TC_NOM_CLASS || td->part_count;
    }
    return above && accepts(ctx, type, want) ? 10 : DROPPED;
}

static int points_of_literal(TcContext *ctx, const TcSpecCand *c, const Arg *a, TcType *want, bool only_literals) {
    if (a->list ? want->kind == a->list : tc_type_same(ctx, a->type, want)) return 3;
    if (only_literals) return DROPPED;
    TcType *any = tc_mk_any(ctx);
    TcType *type = a->type ? a->type : a->list == TC_TY_ARRAY ? tc_mk_array(ctx, any) : tc_mk_dict(ctx, tc_mk_string(ctx), any);
    if (is_parameter(ctx, c, want)) return satisfies(ctx, c, want, type) ? 3 : DROPPED;
    if (want->kind == TC_TY_ANY || (want->kind == TC_TY_NOMINAL && !want->opaque && want->as.nominal.type_def_idx < ctx->typedef_count &&
                                    ctx->typedefs[want->as.nominal.type_def_idx].kind == TC_NOM_PROTOCOL))
        return accepts(ctx, type, want) ? 3 : DROPPED;
    if (a->list || type->kind != TC_TY_PRIM || (type->as.prim != TC_PRIM_INT && type->as.prim != TC_PRIM_DOUBLE)) return DROPPED;
    return want->kind != TC_TY_OPTIONAL &&
           tc_check_type_conforms(ctx, want, sv_from_cstr(type->as.prim == TC_PRIM_INT ? "ExpressibleByIntegerLiteral" : "ExpressibleByFloatLiteral"), 0)
           ? 3 : DROPPED;
}

/* ---- Points ---- */

typedef struct Points { int sum; uint32_t count; } Points;

/* Rule 3. The sum is negative for an overload that is out of question. */
static Points points(TcContext *ctx, const TcSpecCand *c, const Arg *args, uint32_t count, bool only_literals) {
    Points p = {0, 0}, none = {DROPPED, 1};
    for (uint32_t k = 0; k < c->param_count; ++k) {
        uint32_t used = 0, at = 0;
        for (uint32_t i = 0; i < count; ++i) if (c->mapping[i] == k) at = i, ++used;
        if (used > 1) return none;
        if (!used) continue;
        ++p.count;
        const TcFuncParamInfo *param = &c->params[k];
        const Arg *a = &args[at];
        if (a->kind == ARG_OPEN || param->is_variadic) continue;
        if (param->is_inout) return none;
        TcType *want = parameter(ctx, param), *inner = want;
        while (inner->kind == TC_TY_OPTIONAL) inner = plain(ctx, inner->as.inner);
        if (inner->kind == TC_TY_FUNC) continue;
        const int one = a->kind == ARG_LITERAL ? points_of_literal(ctx, c, a, want, only_literals) : points_of_type(ctx, c, a->type, want);
        if (one < 0) return none;
        p.sum += one;
    }
    return p.count ? p : none;
}

/* The arguments found their parameters, so the labels and the number are right. */
static bool takes_part(const TcSpecCand *c) {
    return c->mapping && (!c->fail_reason || (strcmp(c->fail_reason, "arity") && strcmp(c->fail_reason, "label")));
}

/* Rule 1. False when it does not apply. */
static bool favor_by_count(const TcSpecCand *cands, uint32_t count, uint32_t total, bool *favored) {
    uint32_t exact = 0;
    for (uint32_t i = 0; i < count; ++i) exact += takes_part(&cands[i]) && cands[i].param_count == total;
    if (exact > 1) return false;
    bool any = false;
    for (uint32_t i = 0; i < count; ++i) {
        const TcSpecCand *c = &cands[i];
        uint32_t needed = 0;
        for (uint32_t k = 0; k < c->param_count; ++k) needed += !c->params[k].has_default;
        favored[i] = takes_part(c) && !c->is_disfavored && !c->may_be_missing && (c->param_count == total || needed == total);
        any |= favored[i];
    }
    return any;
}

/* Rule 2. */
static void favor_same_type(TcContext *ctx, const TcSpecCand *cands, uint32_t count, const AstExpr *value, bool *favored) {
    const Arg arg = read_argument(ctx, value);
    if (!arg.type || (arg.kind != ARG_LITERAL && arg.kind != ARG_TYPED)) return;
    for (uint32_t i = 0; i < count; ++i) {
        const TcSpecCand *c = &cands[i];
        if (!takes_part(c) || c->is_disfavored || c->may_be_missing || c->param_count != 1 || c->params[0].is_variadic || c->params[0].is_inout) continue;
        TcType *want = parameter(ctx, &c->params[0]);
        favored[i] = !mentions_parameter(ctx, want, NULL) && tc_type_same(ctx, arg.type, want);
    }
}

static void favor_best(TcContext *ctx, const TcSpecCand *cands, uint32_t count, const AstCallArg *args, uint32_t arg_count,
                       uint32_t total, bool *favored) {
    for (uint32_t i = 0; i < count; ++i) if (takes_part(&cands[i]) && !cands[i].may_be_missing && !is_simple(ctx, &cands[i])) return;
    Arg *read = TC_SCRATCH_N(ctx, Arg, total + 1u);
    bool only_literals = true, some = false;
    for (uint32_t i = 0; i < total; ++i) {
        read[i] = i < arg_count ? read_argument(ctx, args[i].value) : (Arg){.kind = ARG_OPEN};
        if (read[i].kind == ARG_UNSURE) return;
        only_literals &= read[i].kind != ARG_TYPED;
        some |= read[i].kind != ARG_OPEN;
    }
    if (!some) return;
    Points best = {0, 1}, *all = TC_SCRATCH_N(ctx, Points, count);
    for (uint32_t i = 0; i < count; ++i) {
        all[i] = takes_part(&cands[i]) && !cands[i].may_be_missing ? points(ctx, &cands[i], read, total, only_literals) : (Points){DROPPED, 1};
        if ((int64_t)all[i].sum * best.count > (int64_t)best.sum * all[i].count) best = all[i];
    }
    for (uint32_t i = 0; best.sum > 0 && i < count; ++i) favored[i] = (int64_t)all[i].sum * best.count == (int64_t)best.sum * all[i].count;
}

/* ---- For the choice of T, see settle_place in typecheck_call.c ---- */

bool tc_has_closed_type(TcContext *ctx, const AstExpr *arg) { return read_argument(ctx, arg).kind == ARG_TYPED; }
bool tc_has_open_type(TcContext *ctx, const AstExpr *arg) { return read_argument(ctx, arg).kind == ARG_OPEN; }

TcType *tc_type_alone(TcContext *ctx, const AstExpr *arg, bool *literal) {
    const Arg a = read_argument(ctx, arg);
    *literal = a.kind == ARG_LITERAL && !a.list;
    if (a.type && a.kind != ARG_UNSURE) return a.type;
    if (a.kind != ARG_LITERAL || a.list != TC_TY_ARRAY) return NULL;
    /* A list of values of one type. */
    arg = tc_unwrap_parens(arg);
    TcType *each = NULL;
    for (uint32_t i = 0; i < arg->as.array.elem_count; ++i) {
        bool inner;
        TcType *one = tc_type_alone(ctx, arg->as.array.elems[i], &inner);
        if (!one || (each && !tc_type_same(ctx, each, one))) return NULL;
        each = one;
    }
    return each ? tc_mk_array(ctx, each) : NULL;
}

/* ---- @Sendable ---- */

static bool sendable_is_checked(const TcContext *ctx) { return !ctx->opts.language_mode || ctx->opts.language_mode >= 6u; }

/* From mode 6 on the name of a function is @Sendable itself, for a method if its base is. A name of which it is not known
 * whether it means a variable or a function counts as such a function. */
static bool is_plain_function(TcContext *ctx, const AstExpr *e) {
    if (e->kind == EXPR_IDENT) return tc_lookup_var_only(ctx, e->as.ident.name) != NULL;
    if (e->kind != EXPR_MEMBER || !e->as.member.base) return e->kind != EXPR_MEMBER && e->kind != EXPR_IMPLICIT_MEMBER;
    const Arg base = typed_argument(ctx, tc_unwrap_parens(e->as.member.base));
    if (base.kind != ARG_TYPED || base.type->kind == TC_TY_METATYPE) return false;
    const uint32_t tid = tc_get_type_def_for_type(ctx, base.type);
    TcMemberDef found;
    if (tid == TC_NO_INDEX || !tc_collect_members_rec(ctx, tid, e->as.member.member.name, false, true, &found, 1, 0)) return false;
    return found.kind == TC_MEM_VAR || found.kind == TC_MEM_LET || !tc_image_conforms_to(ctx, base.type, sv_from_cstr("Sendable"));
}

static const TcType *function_in(TcContext *ctx, TcType *type) {
    type = plain(ctx, type);
    while (type->kind == TC_TY_OPTIONAL) type = plain(ctx, type->as.inner);
    return type->kind == TC_TY_FUNC ? type : NULL;
}

/* In mode 6 a function of a global actor is @Sendable too. */
static bool is_sendable(const TcContext *ctx, const TcType *fn) {
    return fn->as.func.is_sendable || (sendable_is_checked(ctx) && (fn->as.func.is_main_actor || fn->as.func.global_actor));
}

bool tc_loses_sendable(TcContext *ctx, const AstExpr *arg, TcType *given, TcType *want) {
    arg = tc_unwrap_parens(arg);
    TcType *list = plain(ctx, want);
    if (arg->kind == EXPR_ARRAY && list->kind == TC_TY_ARRAY) {
        const TcType *each = function_in(ctx, list->as.inner);
        for (uint32_t i = 0; each && is_sendable(ctx, each) && i < arg->as.array.elem_count; ++i) {
            const Arg one = read_argument(ctx, arg->as.array.elems[i]);
            if (one.kind == ARG_TYPED && tc_loses_sendable(ctx, arg->as.array.elems[i], one.type, list->as.inner)) return true;
        }
        return false;
    }
    const TcType *to = function_in(ctx, want), *from = to && is_sendable(ctx, to) ? function_in(ctx, given) : NULL;
    if (!from || is_sendable(ctx, from)) return false;
    return arg->kind != EXPR_CLOSURE && (!sendable_is_checked(ctx) || is_plain_function(ctx, arg));
}

uint32_t tc_disfavor(const TcContext *ctx, const TcSpecCand *c) {
    return c->is_disfavored + (sendable_is_checked(ctx) && c->lost_sendable ? 1000u : c->lost_sendable);
}

/* For a call with no arguments the context may be the only thing that binds
 * its generic parameter. When all viable signatures are () -> T in the same
 * declaration context, prefer a proven bound on T over an unconstrained T. */
static uint32_t favor_bound_result(TcContext *ctx, TcSpecCand *cands, uint32_t count) {
    const TcSpecCand *first = NULL;
    TcSpecCand *bound = NULL;
    for (uint32_t i = 0; i < count; ++i) {
        TcSpecCand *c = &cands[i];
        if (!c->fits) continue;
        if (!c->is_wanted || c->is_init || c->is_from_sdk || c->param_count || c->gen_param_count != 1 ||
            c->rules_open || c->unproven || c->guessed || c->is_disfavored || c->may_be_missing ||
            (c->extension_where && c->extension_where->req_count) || c->conformance_where) return 0;
        if (!first) first = c;
        if (c->declared_in != first->declared_in || c->default_protocol != first->default_protocol ||
            c->ref.origin != first->ref.origin || c->is_throws != first->is_throws ||
            c->is_mutating != first->is_mutating || c->cost != first->cost) return 0;
        TcType *result = c->ret_type ? plain(ctx, c->ret_type) : NULL;
        if (!result || result->kind != TC_TY_GEN_PARAM || result->as.gen_param.id != c->gen_params[0].id) return 0;
        const TcImageRules *rules = tc_candidate_rules(ctx, c);
        if (rules && rules->unknown) return 0;
        for (uint32_t j = 0; rules && j < rules->count; ++j) {
            const TcImageRule *r = &rules->items[j];
            if (r->kind != SDK_REQ_CONFORMS || !r->subject || r->def == TC_NO_INDEX) return 0;
            if (tc_image_is_self(ctx, r->subject) && r->def + 1u == c->declared_in) continue;
            if (!tc_type_same(ctx, r->subject, result) || (bound && bound != c)) return 0;
            bound = c;
        }
    }
    if (!bound) return 0;
    for (uint32_t i = 0; i < count; ++i) cands[i].fits = &cands[i] == bound;
    return 1;
}

/* A nonthrowing callback can satisfy a throwing parameter. Count that
 * promotion for overloads in the same context, but do not
 * let it outrank an extension on a more specific protocol. The regular
 * comparison still decides between the declarations on a tie. */
static bool callback_promotion(TcContext *ctx, const TcSpecCand *a, const TcSpecCand *b, const AstCallArg *args,
                               uint32_t arg_count, uint32_t total, int32_t effect) {
    bool promoted = false;
    for (uint32_t k = 0; k < total; ++k) {
        uint32_t i = a->mapping[k];
        if (i >= total || i != b->mapping[k]) return false;
        const TcFuncParamInfo *p = &a->params[i], *q = &b->params[i];
        if (p->is_inout != q->is_inout || p->is_variadic || q->is_variadic) return false;
        TcType *into = parameter(ctx, p), *other = parameter(ctx, q);
        if (tc_type_same(ctx, into, other)) continue;
        if (promoted || p->facts.autoclosure || q->facts.autoclosure ||
            into->kind != TC_TY_FUNC || other->kind != TC_TY_FUNC ||
            !into->as.func.is_throws || other->as.func.is_throws ||
            into->as.func.is_async != other->as.func.is_async ||
            into->as.func.param_count != other->as.func.param_count) return false;
        /* A reference is converted first against its expected type and again
         * as the argument. A closure literal is checked only as the argument. */
        if (a->cost - b->cost != effect) {
            const AstExpr *arg = k < arg_count ? tc_unwrap_parens(args[k].value) : NULL;
            if (!arg || (arg->kind != EXPR_IDENT && arg->kind != EXPR_MEMBER) || a->cost - b->cost != 2 * effect)
                return false;
        }
        promoted = true;
    }
    return promoted;
}

static bool known_extension(const TcSpecCand *c, uint32_t total) {
    return c->default_protocol && !c->not_known && !c->saw_unknown && !c->is_disfavored &&
           !c->is_value && !c->from_pack && !tc_has_packs(c) && c->mapping && c->param_count == total;
}

static void favor_refined_callback(TcContext *ctx, TcSpecCand *cands, uint32_t count, const AstCallArg *args,
                                   uint32_t arg_count, uint32_t total) {
    const int32_t effect = tc_conversion_cost(ctx, TC_CONV_ANY, 1);
    if (effect <= 0) return;
    for (uint32_t i = 0; i < count; ++i) {
        TcSpecCand *a = &cands[i];
        if (!a->fits || a->cost < effect || !known_extension(a, total)) continue;
        for (uint32_t j = 0; j < count; ++j) {
            const TcSpecCand *b = &cands[j];
            if (!b->fits || a->is_async != b->is_async || a->default_protocol == b->default_protocol ||
                b->cost < 0 || b->cost >= a->cost || !known_extension(b, total) ||
                !callback_promotion(ctx, a, b, args, arg_count, total, effect)) continue;
            const uint32_t *parents;
            bool unknown;
            uint32_t n = tc_image_protocols(ctx, a->default_protocol - 1u, &parents, &unknown);
            for (uint32_t k = 0; k < n; ++k)
                if (parents[k] + 1u == b->default_protocol) {
                    a->cost = b->cost;
                    break;
                }
            if (a->cost == b->cost) break;
        }
    }
}

static bool param_expects_escaping(TcContext *ctx, const TcFuncParamInfo *p, bool *is_func) {
    if (is_func) *is_func = false;
    if (p->facts.autoclosure || p->is_variadic) return false;
    const TcType *t = p->type ? plain(ctx, p->type) : NULL;
    if (t && t->kind == TC_TY_FUNC) {
        if (is_func) *is_func = true;
        return p->facts.escaping || t->as.func.is_escaping ||
               t->as.func.convention != TC_CONVENTION_SWIFT;
    }
    return p->facts.escaping;
}

/* Passing a non-escaping function parameter cannot satisfy an '@escaping' parameter,
 * so drop '@escaping' overloads whenever a non-escaping overload of the same asyncness fits. */
static uint32_t drop_escaping_overloads(TcContext *ctx, TcSpecCand *cands, uint32_t count,
                                        const AstCallArg *args, uint32_t arg_count) {
    bool dropped = false;
    for (uint32_t k = 0; k < arg_count; ++k) {
        const AstExpr *arg = tc_unwrap_parens(args[k].value);
        if (!arg || arg->kind != EXPR_IDENT) continue;
        const TcSymbol *sym = tc_lookup_var_only(ctx, arg->as.ident.name);
        if (!sym || !sym->param || sym->param->is_variadic) continue;
        const TcType *st = sym->type ? plain(ctx, sym->type) : NULL;
        if (!st || st->kind != TC_TY_FUNC || st->as.func.is_escaping ||
            st->as.func.convention != TC_CONVENTION_SWIFT) continue;
        for (uint32_t async = 0; async < 2; ++async) {
            bool has_nonesc = false, has_esc = false;
            for (uint32_t i = 0; i < count; ++i) {
                const TcSpecCand *c = &cands[i];
                if (!c->fits || (uint32_t)c->is_async != async || !c->mapping || c->mapping[k] >= c->param_count) continue;
                bool is_func = false;
                if (param_expects_escaping(ctx, &c->params[c->mapping[k]], &is_func)) has_esc = true;
                else if (is_func) has_nonesc = true;
            }
            if (!has_nonesc || !has_esc) continue;
            for (uint32_t i = 0; i < count; ++i) {
                TcSpecCand *c = &cands[i];
                if (!c->fits || (uint32_t)c->is_async != async || !c->mapping || c->mapping[k] >= c->param_count) continue;
                if (param_expects_escaping(ctx, &c->params[c->mapping[k]], NULL)) {
                    c->fits = false;
                    dropped = true;
                }
            }
        }
    }
    if (!dropped) return 0;
    uint32_t left = 0;
    for (uint32_t i = 0; i < count; ++i) left += cands[i].fits;
    return left;
}

uint32_t tc_keep_favored(TcContext *ctx, TcSpecCand *cands, uint32_t count, const AstCallArg *args, uint32_t arg_count,
                         uint32_t trailer_count, bool subscript) {
    const uint32_t total = arg_count + trailer_count;
    const uint32_t after_escape = arg_count ? drop_escaping_overloads(ctx, cands, count, args, arg_count) : 0;
    if (after_escape == 1) return 1;
    if (total) favor_refined_callback(ctx, cands, count, args, arg_count, total);
    uint32_t fitting = 0, kept = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const TcSpecCand *c = &cands[i];
        fitting += c->fits;
        /* What is not known of one of them could favour it; `await` decides before all of this. */
        if (c->is_async != cands[0].is_async || c->not_known || c->saw_unknown || c->from_pack || tc_has_packs(c) || c->is_value) return after_escape;
    }
    if (fitting < 2) return after_escape;
    if (!total) return favor_bound_result(ctx, cands, count);
    bool *favored = TC_SCRATCH_N(ctx, bool, count);
    memset(favored, 0, count * sizeof(*favored));
    const bool member = cands[0].is_member || cands[0].is_init || cands[0].is_enum_case;
    if (!member && !subscript && favor_by_count(cands, count, total, favored)) { /* nothing else is asked */ }
    else if (member && !subscript && total == 1 && (!arg_count || !args[0].label.len)) {
        if (arg_count) favor_same_type(ctx, cands, count, args[0].value, favored);
    } else favor_best(ctx, cands, count, args, arg_count, total, favored);
    for (uint32_t i = 0; i < count; ++i) kept += cands[i].fits && favored[i] && !(cands[i].lost_sendable && sendable_is_checked(ctx));
    for (uint32_t i = 0; kept && i < count; ++i) cands[i].fits &= favored[i];
    return kept ? kept : after_escape;
}

void tc_note_open_result(TcContext *ctx, const TcSpecCand *c, bool open_owner) {
    TcType *result = c->is_init || !c->ret_type ? NULL : tc_resolve(ctx, c->ret_type);
    const bool whole = result && result->kind == TC_TY_GEN_PARAM && is_parameter(ctx, c, result) && !is_owner_parameter(ctx, c, result);
    if (whole || (c->is_init ? open_owner : result && c->gen_param_count && mentions_parameter(ctx, result, c))) {
        ctx->open_result = ctx->current_expr;
        ctx->open_result_whole = whole;
    } else if (ctx->open_result == ctx->current_expr) ctx->open_result = NULL;
}
