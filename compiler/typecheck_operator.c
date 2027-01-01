#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"

/* Operators and literals. */

/* Wave-21D: parse decimal, 0x, 0b, 0o Swift integer literal with '_' separators */
bool tc_parse_swift_int_lit(StrView sv, uint64_t *out_abs, bool *out_overflow) {
    *out_abs = 0;
    *out_overflow = false;
    if (!sv.ptr || sv.len == 0) return false;
    uint32_t i = 0;
    uint64_t base = 10;
    if (sv.len >= 2 && sv.ptr[0] == '0') {
        if (sv.ptr[1] == 'x' || sv.ptr[1] == 'X') { base = 16; i = 2; }
        else if (sv.ptr[1] == 'b' || sv.ptr[1] == 'B') { base = 2; i = 2; }
        else if (sv.ptr[1] == 'o' || sv.ptr[1] == 'O') { base = 8; i = 2; }
    }
    if (i >= sv.len) return false;
    uint64_t val = 0;
    bool any = false, ovf = false;
    for (; i < sv.len; i++) {
        char c = sv.ptr[i];
        if (c == '_') continue;
        uint64_t d = 0;
        if (c >= '0' && c <= '9') d = (uint64_t)(c - '0');
        else if (base == 16 && c >= 'a' && c <= 'f') d = (uint64_t)(c - 'a' + 10);
        else if (base == 16 && c >= 'A' && c <= 'F') d = (uint64_t)(c - 'A' + 10);
        else return false;
        if (d >= base) return false;
        any = true;
        if (val > (UINT64_MAX - d) / base) {
            ovf = true;
        } else {
            val = val * base + d;
        }
    }
    if (!any) return false;
    *out_abs = val;
    *out_overflow = ovf;
    return true;
}

bool tc_int_lit_fits_prim(uint64_t abs_val, bool neg, bool ovf, TcPrimKind pk) {
    if (ovf) return false;
    if (!abs_val) neg = false;
    switch (pk) {
        case TC_PRIM_INT8:
            return neg ? (abs_val <= 128ULL) : (abs_val <= 127ULL);
        case TC_PRIM_INT16:
            return neg ? (abs_val <= 32768ULL) : (abs_val <= 32767ULL);
        case TC_PRIM_INT32:
            return neg ? (abs_val <= 2147483648ULL) : (abs_val <= 2147483647ULL);
        case TC_PRIM_INT:
        case TC_PRIM_INT64:
            return neg ? (abs_val <= 9223372036854775808ULL) : (abs_val <= 9223372036854775807ULL);
        case TC_PRIM_UINT8:
            return !neg && (abs_val <= 255ULL);
        case TC_PRIM_UINT16:
            return !neg && (abs_val <= 65535ULL);
        case TC_PRIM_UINT32:
            return !neg && (abs_val <= 4294967295ULL);
        case TC_PRIM_UINT:
        case TC_PRIM_UINT64:
            return !neg;
        default:
            return true;
    }
}

void tc_record_deferred_lit(TcContext *ctx, uint32_t var_id, SrcLoc loc) {
    if (ctx->silent) return;
    tc_grow((void **)&ctx->deferred_lits, &ctx->deferred_cap,
            sizeof(TcDeferredLit), ctx->deferred_count + 1u);
    ctx->deferred_lits[ctx->deferred_count].var_id = var_id;
    ctx->deferred_lits[ctx->deferred_count].loc = loc;
    ctx->deferred_lits[ctx->deferred_count].file = ctx->cur_file;
    ctx->deferred_lits[ctx->deferred_count].tree = NULL;
    ctx->deferred_lits[ctx->deferred_count].string = NULL;
    ctx->deferred_count++;
}

static unsigned literal_family(const AstExpr *expr) {
    if (!expr) return 0;
    switch (expr->kind) {
        case EXPR_INT: return FAMILY_INT;
        case EXPR_FLOAT: return FAMILY_FLOAT;
        case EXPR_STRING: case EXPR_STRING_INTERP: return FAMILY_STRING;
        case EXPR_BOOL: return FAMILY_BOOL;
        case EXPR_NIL: return FAMILY_NIL;
        case EXPR_ARRAY: return FAMILY_ARRAY;
        default: return 0;
    }
}

static bool is_array_literal_chain(const AstExpr *e) {
    while (e && e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1) e = e->as.tuple.elems[0].value;
    if (!e) return false;
    if (e->kind == EXPR_ARRAY) return true;
    return e->kind == EXPR_BINARY && sv_eq_cstr(e->as.op_expr.op, "+") &&
           is_array_literal_chain(e->as.op_expr.lhs) && is_array_literal_chain(e->as.op_expr.rhs);
}

void tc_seed_sequence_literals(TcContext *ctx, const TcSpecCand *cand, const TcSubst *sub,
                               const AstCallArg *args, const uint32_t *map, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        const AstExpr *array = args[i].value;
        if (!array || !is_array_literal_chain(array)) continue;
        TcType *param = cand->params[map[i]].type;
        if (!param || param->kind != TC_TY_GEN_PARAM) continue;
        uint32_t id = param->as.gen_param.id;
        TcType *seq = tc_resolve(ctx, tc_subst_lookup(sub, id));
        if (!seq || seq->kind != TC_TY_VAR) continue;
        TcType *elem = NULL;
        for (TcProjection *p = ctx->projections[id % 4096u]; p; p = p->next) {
            if (p->base_id == id && sv_eq_cstr(p->member, "Element")) {
                elem = tc_resolve(ctx, tc_subst_lookup(sub, p->type->as.gen_param.id));
                break;
            }
        }
        if (!elem) continue;
        if (elem->kind == TC_TY_VAR) {
            if (array->kind != EXPR_ARRAY) continue;
            unsigned kinds = 0;
            for (uint32_t j = 0; j < count; ++j) {
                TcType *other = cand->params[map[j]].type;
                if (j != i && other && other->kind == TC_TY_GEN_PARAM &&
                    tc_resolve(ctx, tc_subst_lookup(sub, other->as.gen_param.id)) == elem)
                    kinds |= literal_family(args[j].value);
            }
            if (!kinds) continue;
            bool known = true;
            for (uint32_t j = 0; j < array->as.array.elem_count; ++j) {
                unsigned kind = literal_family(array->as.array.elems[j]);
                if (!kind) { known = false; break; }
                kinds |= kind;
            }
            if (!known) continue;
            unsigned values = kinds & ~(unsigned)FAMILY_NIL;
            TcType *hint = NULL;
            if (values == (FAMILY_INT | FAMILY_FLOAT)) hint = tc_mk_double(ctx);
            else if (values & (values - 1u)) hint = tc_mk_any(ctx);
            if (kinds & FAMILY_NIL) {
                if (values == FAMILY_INT) hint = tc_mk_int(ctx);
                if (values == FAMILY_FLOAT) hint = tc_mk_double(ctx);
                if (values == FAMILY_STRING) hint = tc_mk_string(ctx);
                if (values == FAMILY_BOOL) hint = tc_mk_bool(ctx);
                if (!hint) continue;
                hint = tc_mk_opt(ctx, hint);
            }
            if (hint && !tc_unify(ctx, elem, hint, NULL)) continue;
        }
        (void)tc_unify(ctx, seq, tc_mk_array(ctx, elem), NULL);
    }
}

bool tc_type_needs_strict_proto_check(TcContext *ctx, TcType *ty, uint32_t depth) {
    if (!ty || depth > 16u) return false;
    ty = tc_unwrap_alias(ctx, tc_resolve(ctx, ty));
    switch (ty->kind) {
        case TC_TY_ERROR:
        case TC_TY_VAR:
        case TC_TY_GEN_PARAM:
        case TC_TY_ANY:
        case TC_TY_METATYPE:
            return false;
        case TC_TY_FUNC:
        case TC_TY_PRIM:
            return true;
        case TC_TY_OPTIONAL:
        case TC_TY_ARRAY:
        case TC_TY_SET:
            return tc_type_needs_strict_proto_check(ctx, ty->as.inner, depth + 1u);
        case TC_TY_DICT:
            return tc_type_needs_strict_proto_check(ctx, ty->as.dict.key, depth + 1u) ||
                   tc_type_needs_strict_proto_check(ctx, ty->as.dict.val, depth + 1u);
        case TC_TY_TUPLE:
            for (uint32_t i = 0; i < ty->as.tuple.count; i++) {
                if (tc_type_needs_strict_proto_check(ctx, ty->as.tuple.elems[i].type, depth + 1u)) {
                    return true;
                }
            }
            return false;
        case TC_TY_NOMINAL: {
            uint32_t tid = tc_get_type_def_for_type(ctx, ty);
            if (tid == TC_NO_INDEX) return false;
            TcTypeDef *td = &ctx->typedefs[tid];
            if (td->is_from_sdk || td->kind == TC_NOM_PROTOCOL) return false;
            if (td->is_builtin) {
                for (uint32_t i = 0; i < ty->as.nominal.type_arg_count; i++) {
                    if (tc_type_needs_strict_proto_check(ctx, ty->as.nominal.type_args[i], depth + 1u)) {
                        return true;
                    }
                }
                return false;
            }
            return true;
        }
        default:
            return false;
    }
}

static bool is_lit_adaptable_expr(const AstExpr *e) {
    if (!e) return false;
    if (e->kind == EXPR_INT || e->kind == EXPR_FLOAT || e->kind == EXPR_NIL ||
        e->kind == EXPR_BINARY || e->kind == EXPR_TERNARY) return true;
    if (e->kind == EXPR_PREFIX && e->as.op_expr.rhs) {
        return is_lit_adaptable_expr(e->as.op_expr.rhs);
    }
    if (e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1 &&
        e->as.tuple.elems[0].label.len == 0) {
        return is_lit_adaptable_expr(e->as.tuple.elems[0].value);
    }
    return tc_expr_starts_with_implicit_member(e);
}

static bool is_simple_lit_or_imp(const AstExpr *e) {
    if (!e) return false;
    if (e->kind == EXPR_INT || e->kind == EXPR_FLOAT || e->kind == EXPR_NIL) return true;
    if (e->kind == EXPR_PREFIX && e->as.op_expr.rhs) return is_simple_lit_or_imp(e->as.op_expr.rhs);
    if (e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1 &&
        e->as.tuple.elems[0].label.len == 0) {
        return is_simple_lit_or_imp(e->as.tuple.elems[0].value);
    }
    return tc_expr_starts_with_implicit_member(e);
}

static const AstExpr *numeric_ungroup(const AstExpr *e) {
    while (e && e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1 &&
           !e->as.tuple.elems[0].label.len)
        e = e->as.tuple.elems[0].value;
    return e;
}

static TcLitKind numeric_literal_tree(const AstExpr *e);

bool tc_is_literal_range(const AstExpr *e) {
    e = numeric_ungroup(e);
    return e && e->kind == EXPR_BINARY && numeric_literal_tree(e->as.op_expr.lhs) != TC_LIT_NONE &&
           numeric_literal_tree(e->as.op_expr.rhs) != TC_LIT_NONE;
}

/* 440 - 2 takes its type from the other arguments of max(440 - 2, width). */
bool tc_is_literal_arithmetic(const AstExpr *e) {
    e = numeric_ungroup(e);
    return e && e->kind == EXPR_BINARY && numeric_literal_tree(e) != TC_LIT_NONE;
}

/* An arithmetic subtree made entirely from literals has no fixed operand
 * type. Solve (2 * 3) in its sibling's type, but never reinterpret the
 * Int in (count * 3) just because the other operand is floating point. */
static TcLitKind numeric_literal_tree(const AstExpr *e) {
    e = numeric_ungroup(e);
    if (!e) return TC_LIT_NONE;
    if (e->kind == EXPR_INT) return TC_LIT_INT;
    if (e->kind == EXPR_FLOAT) return TC_LIT_FLOAT;
    if (e->kind == EXPR_PREFIX && (sv_eq_cstr(e->as.op_expr.op, "-") ||
                                  sv_eq_cstr(e->as.op_expr.op, "+")))
        return numeric_literal_tree(e->as.op_expr.rhs);
    const AstExpr *left, *right;
    if (e->kind == EXPR_BINARY) {
        StrView op = e->as.op_expr.op;
        /* The width of 1 << 5 is as open as that of 1; the count has a type of its own. */
        if (sv_eq_cstr(op, "<<") || sv_eq_cstr(op, ">>"))
            return numeric_literal_tree(e->as.op_expr.lhs) == TC_LIT_INT ? TC_LIT_INT : TC_LIT_NONE;
        if (!sv_eq_cstr(op, "+") && !sv_eq_cstr(op, "-") &&
            !sv_eq_cstr(op, "*") && !sv_eq_cstr(op, "/")) return TC_LIT_NONE;
        left = e->as.op_expr.lhs;
        right = e->as.op_expr.rhs;
    } else if (e->kind == EXPR_TERNARY) {
        left = e->as.ternary.then_expr;
        right = e->as.ternary.else_expr;
    } else return TC_LIT_NONE;
    TcLitKind a = numeric_literal_tree(left);
    if (a == TC_LIT_NONE) return TC_LIT_NONE;
    TcLitKind b = numeric_literal_tree(right);
    if (b == TC_LIT_NONE) return TC_LIT_NONE;
    return a == TC_LIT_FLOAT || b == TC_LIT_FLOAT ? TC_LIT_FLOAT : TC_LIT_INT;
}

TcType *tc_check_expr_with_hint(TcContext *ctx, const AstExpr *e, TcType *hint) {
    hint = hint ? tc_unwrap_alias(ctx, tc_resolve(ctx, hint)) : NULL;
    if (!hint || hint->kind == TC_TY_ERROR || hint->kind == TC_TY_VAR) {
        return tc_check_expr(ctx, e, tc_leftover_context(ctx, e, hint), false);
    }
    if (is_simple_lit_or_imp(e) ||
        (hint->kind == TC_TY_PRIM && tc_prim_is_numeric(hint->as.prim) &&
         numeric_literal_tree(e) != TC_LIT_NONE)) {
        return tc_check_expr(ctx, e, hint, false);
    }
    /* A compound expression containing other typed operands may require
     * independent overload resolution if its sibling's hint fails. */
    uint32_t mk = tc_trail_mark(ctx);
    bool sav_s = ctx->silent, sav_e = ctx->spec_had_error;
    int32_t sav_c = ctx->spec_cost;
    uint32_t sav_d = ctx->dot_resolutions, sav_o = ctx->overload_resolutions;
    ctx->silent = true;
    ctx->spec_had_error = false;
    ctx->spec_cost = 0;
    TcType *probe = tc_check_expr(ctx, e, hint, false);
    bool ok = probe && !ctx->spec_had_error;
    if (ok && sav_s) {
        /* Already inside a trial: checking again would give the same result, and would double the
         * work at every level of `a + b + c + ...`. */
        ctx->spec_had_error = sav_e;
        ctx->spec_cost += sav_c;
        return probe;
    }
    tc_trail_rollback(ctx, mk);
    ctx->silent = sav_s;
    ctx->spec_had_error = sav_e;
    ctx->spec_cost = sav_c;
    ctx->dot_resolutions = sav_d;
    ctx->overload_resolutions = sav_o;
    return tc_check_expr(ctx, e, ok ? hint : NULL, false);
}

bool tc_gen_param_satisfies_proto(TcContext *ctx, TcType *ty, const char *proto) {
    ty = tc_unwrap_alias(ctx, tc_resolve(ctx, ty));
    if (ty->kind != TC_TY_GEN_PARAM) return false;
    StrView psv = sv_from_cstr(proto);
    if (ctx->opts.image) return tc_image_conforms_to(ctx, ty, psv);
    for (uint32_t i = ctx->active_gen_count; i > 0; --i) {
        if (ctx->active_gens[i - 1].id == ty->as.gen_param.id) {
            if (tc_entails_bound(ctx, ctx->active_gens[i - 1].constraint, psv)) return true;
            break;
        }
    }
    /* A member such as T.Words has the bounds that the protocols state for it. */
    return ctx->opts.image && tc_image_conforms_to(ctx, ty, psv);
}

static bool is_cgfloat_double_pair(TcType *lt, TcType *rt) {
    if (lt->kind != TC_TY_PRIM || rt->kind != TC_TY_PRIM) return false;
    return (lt->as.prim == TC_PRIM_CGFLOAT && rt->as.prim == TC_PRIM_DOUBLE) ||
           (lt->as.prim == TC_PRIM_DOUBLE && rt->as.prim == TC_PRIM_CGFLOAT);
}

/* Whether a type parameter or a known type has this library protocol. */
static bool operand_conforms(TcContext *ctx, TcType *ty, const char *protocol) {
    ty = tc_unwrap_alias(ctx, tc_resolve(ctx, ty));
    if (ty->kind == TC_TY_GEN_PARAM) return tc_gen_param_satisfies_proto(ctx, ty, protocol);
    return (ty->kind == TC_TY_PRIM || ty->kind == TC_TY_NOMINAL) &&
           tc_check_type_conforms(ctx, ty, sv_from_cstr(protocol), 0);
}

/* An operand of a library type: the table leaves out some operators, such as those of the vectors. */
static bool library_operand(TcContext *ctx, TcType *ty) {
    uint32_t tid = ty && ty->kind == TC_TY_NOMINAL ? tc_get_type_def_for_type(ctx, ty) : TC_NO_INDEX;
    return tid < ctx->typedef_count && ctx->typedefs[tid].is_from_sdk && !ctx->typedefs[tid].ast_decl;
}

/* Active scalar overload counts in Swift 6.4.4 when just one operand
 * has a known floating type. Narrower choices are solved first. The
 * two orientations differ because some overloads fix only one side. */
static unsigned floating_choices(StrView op, bool known_rhs) {
    if (sv_eq_cstr(op, "+")) return known_rhs ? 9 : 6;
    if (sv_eq_cstr(op, "-")) return known_rhs ? 9 : 5;
    if (sv_eq_cstr(op, "*")) return known_rhs ? 7 : 6;
    if (sv_eq_cstr(op, "/")) return known_rhs ? 6 : 5;
    return 0;
}

/* Whether arithmetic holds only literals and shorthand members, with a decimal
 * literal among them: `30.0 * .pi / 180` is a Double when nothing else decides. */
static bool decimal_with_shorthand(const AstExpr *e, bool *decimal) {
    e = numeric_ungroup(e);
    if (!e) return false;
    if (e->kind == EXPR_FLOAT) *decimal = true;
    if (e->kind == EXPR_FLOAT || e->kind == EXPR_INT || e->kind == EXPR_IMPLICIT_MEMBER) return true;
    if (e->kind == EXPR_PREFIX) return e->as.op_expr.rhs && decimal_with_shorthand(e->as.op_expr.rhs, decimal);
    return e->kind == EXPR_BINARY && floating_choices(e->as.op_expr.op, false) &&
           decimal_with_shorthand(e->as.op_expr.lhs, decimal) && decimal_with_shorthand(e->as.op_expr.rhs, decimal);
}

/* An array literal with an element that cannot name its own type. */
static bool open_array_literal(const AstExpr *e) {
    e = numeric_ungroup(e);
    if (!e || e->kind != EXPR_ARRAY) return false;
    if (!e->as.array.elem_count || tc_awaits_context(e, 0)) return true;
    for (uint32_t i = 0; i < e->as.array.elem_count; ++i)
        if (e->as.array.elems[i]->kind == EXPR_NIL) return true;
    return false;
}

static bool holds_nil(const AstExpr *e) {
    e = numeric_ungroup(e);
    for (uint32_t i = 0; i < e->as.array.elem_count; ++i)
        if (e->as.array.elems[i]->kind == EXPR_NIL) return true;
    return false;
}

static bool takes_elements(TcContext *ctx, TcType *ty);

/* `[nil] + years` and `[.first] + rest`: the literal takes its element type from
 * the context or the other array. NULL when that does not settle it. */
static TcType *append_to_literal(TcContext *ctx, const AstExpr *lhs, const AstExpr *rhs, TcType *context) {
    bool left = open_array_literal(lhs);
    if (left == open_array_literal(rhs)) return NULL;
    const AstExpr *literal = left ? lhs : rhs, *other = left ? rhs : lhs;
    TcType *want = context && context->kind == TC_TY_ARRAY && tc_result_awaits_context(other) ? context : NULL;
    TcType *rest = tc_unwrap_alias(ctx, tc_resolve(ctx, tc_check_expr(ctx, other, want, false)));
    if (rest->kind == TC_TY_NOMINAL && takes_elements(ctx, rest)) {
        /* list.dropLast() + [.init()] is a slice, or what the context asks for. */
        TcType *element = tc_iteration_element(ctx, rest), *asked = context ? tc_iteration_element(ctx, context) : NULL;
        if (!element || holds_nil(literal) || tc_type_has_unknown(ctx, element, 0) || tc_type_has_variable(ctx, element, 0)) return NULL;
        (void)tc_check_expr(ctx, literal, tc_mk_array(ctx, element), false);
        return asked && takes_elements(ctx, context) && tc_type_same(ctx, asked, element) ? context : rest;
    }
    TcType *whole = context && context->kind == TC_TY_ARRAY ? context : rest;
    if (whole->kind != TC_TY_ARRAY || tc_type_has_variable(ctx, whole, 0)) return NULL;
    if (whole == rest && holds_nil(literal) &&
        tc_unwrap_alias(ctx, tc_resolve(ctx, whole->as.inner))->kind != TC_TY_OPTIONAL)
        whole = tc_mk_array(ctx, tc_mk_opt(ctx, whole->as.inner));
    uint32_t mark = tc_trail_mark(ctx);
    int32_t cost = 0;
    if (!tc_assignable(ctx, rest, whole, &cost)) {
        tc_trail_rollback(ctx, mark);
        return NULL;
    }
    (void)tc_check_expr(ctx, literal, whole, false);
    ctx->spec_cost += cost;
    return whole;
}

/* An array whose elements are boxes, such as [any Shape]. */
static bool holds_boxes(TcContext *ctx, TcType *array) {
    array = tc_unwrap_alias(ctx, tc_resolve(ctx, array));
    if (array->kind != TC_TY_ARRAY) return false;
    TcType *box = tc_unwrap_alias(ctx, tc_resolve(ctx, array->as.inner));
    uint32_t tid = box->kind == TC_TY_NOMINAL && !box->opaque ? tc_get_type_def_for_type(ctx, box) : TC_NO_INDEX;
    return box->kind == TC_TY_ANY || (tid != TC_NO_INDEX && ctx->typedefs[tid].kind == TC_NOM_PROTOCOL);
}

/* Keep track of the widest pending choice on a chain of scalar
 * arithmetic. A decimal literal, explicit conversion or function
 * result fixes Double early. A trailing integer literal does not. */
static unsigned floating_operand_choices(const AstExpr *e, bool is_double) {
    unsigned pending = 0;
    e = numeric_ungroup(e);
    /* Conditional branches are joined after their enclosing operator. */
    if (e && e->kind == EXPR_TERNARY) return UINT32_MAX;
    while (e && e->kind == EXPR_BINARY) {
        const AstExpr *lhs = numeric_ungroup(e->as.op_expr.lhs);
        const AstExpr *rhs = numeric_ungroup(e->as.op_expr.rhs);
        TcLitKind right = numeric_literal_tree(rhs);
        bool reversed = right == TC_LIT_NONE && numeric_literal_tree(lhs) != TC_LIT_NONE;
        if (is_double && (reversed || right == TC_LIT_FLOAT)) return 0;
        if (right != TC_LIT_NONE || reversed) {
            unsigned choices = floating_choices(e->as.op_expr.op, reversed);
            if (!choices) return 0;
            if (choices > pending) pending = choices;
        } else if (!rhs || (rhs->kind != EXPR_IDENT && rhs->kind != EXPR_MEMBER)) return 0;
        e = reversed ? rhs : lhs;
    }
    if (!e) return 0;
    if (is_double && e->kind != EXPR_IDENT && e->kind != EXPR_MEMBER &&
        e->kind != EXPR_PREFIX) return 0;
    if (!is_double && e->kind == EXPR_PREFIX) return UINT32_MAX;
    return pending;
}

/* Once both operands are fixed, the cheaper bridge is CGFloat to
 * Double. Otherwise the outer operator may bind to CGFloat before the
 * Double subtree finishes. Equal-width choices use preorder (outer,
 * left, right). This only breaks ties between already floating types. */
static TcType *mixed_arithmetic_result(TcContext *ctx, const AstExpr *expr,
                                       TcType *lt, TcType *rt, TcType *context) {
    if (context && context->kind == TC_TY_PRIM && context->as.prim == TC_PRIM_DOUBLE)
        return tc_mk_double(ctx);
    bool d_left = lt->as.prim == TC_PRIM_DOUBLE;
    const AstExpr *lhs = expr->as.op_expr.lhs, *rhs = expr->as.op_expr.rhs;
    unsigned d = floating_operand_choices(d_left ? lhs : rhs, true);
    if (d && floating_choices(expr->as.op_expr.op, d_left) <= d) {
        unsigned g = floating_operand_choices(d_left ? rhs : lhs, false);
        if (g < d || (g == d && !d_left)) return d_left ? rt : lt;
    }
    return tc_mk_double(ctx);
}

static void add_unique_op_cand(TcContext *ctx, TcSpecCand *out, uint32_t *count,
                               uint32_t max_out, TcSpecCand cand) {
    if (*count >= max_out) return;
    if (cand.declaration) {
        for (uint32_t i = 0; i < *count; i++) {
            if (out[i].declaration == cand.declaration) return;
        }
    }
    /* Swift operator functions are always invoked without argument labels. */
    if (cand.param_count > 0 && cand.params) {
        TcFuncParamInfo *ps = tc_alloc_params(ctx, cand.param_count);
        memcpy(ps, cand.params, sizeof(TcFuncParamInfo) * cand.param_count);
        for (uint32_t i = 0; i < cand.param_count; i++) {
            ps[i].label = sv_from_cstr("_");
        }
        cand.params = ps;
    }
    out[(*count)++] = cand;
}

static uint32_t collect_operator_cands(TcContext *ctx, StrView op, TcType *lt, TcType *rt,
                                       TcSpecCand *out, uint32_t max_out) {
    uint32_t nc = 0;
    const char *op_cstr = tc_sv_to_cstr(&ctx->arena, op);

    TcSymbol *fs[TC_MAX_OVERLOAD_CANDS];
    uint32_t nf = tc_lookup_funcs(ctx, op, fs, TC_MAX_OVERLOAD_CANDS);
    for (uint32_t i = 0; i < nf && nc < max_out; i++) {
        add_unique_op_cand(ctx, out, &nc, max_out, tc_sym_to_cand(fs[i], op_cstr));
    }

    uint32_t tids[2] = { TC_NO_INDEX, TC_NO_INDEX };
    TcType *tys[2] = { lt, rt };
    for (int side = 0; side < 2; side++) {
        TcType *st = tys[side] ? tc_unwrap_alias(ctx, tc_resolve(ctx, tys[side])) : NULL;
        if (!st || st->kind == TC_TY_VAR || st->kind == TC_TY_ERROR) continue;
        uint32_t tid = tc_get_type_def_for_type(ctx, st);
        if (tid == TC_NO_INDEX || tid == tids[0]) continue;
        tids[side] = tid;
        TcMemberDef ms[TC_MAX_OVERLOAD_CANDS];
        uint32_t nm = tc_collect_members_rec(ctx, tid, op, true, false, ms, TC_MAX_OVERLOAD_CANDS, 0);
        for (uint32_t i = 0; i < nm && nc < max_out; i++) {
            if (ms[i].kind == TC_MEM_FUNC) {
                add_unique_op_cand(ctx, out, &nc, max_out, tc_member_to_cand(ctx, &ms[i], st, tid, op_cstr));
            }
        }
    }
    return nc;
}

/* Where Scalar == Float, Scalar.Storage is Float.Storage. */
static TcType *member_of_equal(TcContext *ctx, TcType *ty) {
    uint32_t id = ty->as.gen_param.id;
    const TcProjection *p = id < ctx->gen_slot_cap ? ctx->gen_slots[id].projection : NULL;
    if (!p) return NULL;
    TcType *old = (TcType *)(uintptr_t)p->base, *base = tc_apply_body_eqs(ctx, old);
    TcType *member = base != old ? tc_project_type(ctx, base, p->member) : NULL;
    return member && member->kind != TC_TY_ERROR ? tc_resolve(ctx, member) : NULL;
}

TcType *tc_apply_body_eqs(TcContext *ctx, TcType *ty) {
    if (!ty || ctx->body_eq_count == 0) return ty;
    ty = tc_resolve(ctx, ty);
    if (ty->kind == TC_TY_METATYPE) {
        TcType *inner = tc_apply_body_eqs(ctx, ty->as.inner);
        return inner != ty->as.inner ? tc_mk_meta(ctx, inner) : ty;
    }
    /* A.Item == B.Item, B.Item == C.Item has one representative. */
    for (uint32_t n = 0; n < ctx->body_eq_count && ty->kind == TC_TY_GEN_PARAM; ++n) {
        uint32_t i = ctx->body_eq_count;
        while (i && ctx->body_eqs[i - 1].gen_id != ty->as.gen_param.id) --i;
        TcType *next = i ? tc_resolve(ctx, ctx->body_eqs[i - 1].replacement) : member_of_equal(ctx, ty);
        if (!next) break;
        ty = next;
    }
    return ty;
}

/* The operand types of a checked operator, or NULL where one is unknown. */
static TcType *operand_type(TcContext *ctx, const AstExpr *e, TcType *type) {
    if (e->kind == EXPR_NIL) {
        StrView nil = sv_from_cstr("_OptionalNilComparisonType");
        return tc_mk_nominal(ctx, sv_from_cstr("Swift"), nil, NULL, 0, tc_find_typedef_idx(ctx, nil));
    }
    type = tc_literal_default(ctx, type);
    return type->kind == TC_TY_ERROR || type->kind == TC_TY_VAR ? NULL : type;
}

/* The declaration of an operator on plain standard types, such as Int + Int,
 * is the same at every use in a file. */
struct TcOperatorMemo {
    char op[4];
    uint32_t file, imports;
    uint32_t types;                /* both operands and the result, a byte each; 0 for a free slot */
    TcDeclRef ref;
    const SourceFile *const *prec_files;
    const SourceFile *prec_first;
    size_t prec_count;
};
#define TC_OPERATOR_SLOTS 512u

static struct TcOperatorMemo *operator_slot(TcContext *ctx, StrView op, TcType *a, TcType *b, TcType *result,
                                            struct TcOperatorMemo *key) {
    result = tc_resolve(ctx, result);
    if (op.len > sizeof(key->op) || a->kind != TC_TY_PRIM || (b && b->kind != TC_TY_PRIM) ||
        result->kind != TC_TY_PRIM) return NULL;
    memset(key, 0, sizeof(*key));
    memcpy(key->op, op.ptr, op.len);
    key->file = ctx->cur_file;
    key->imports = tc_import_key(ctx);
    key->types = ((uint32_t)a->as.prim + 1u) | (b ? (uint32_t)b->as.prim + 1u : 0u) << 8 |
                 ((uint32_t)result->as.prim + 1u) << 16;
    if (!ctx->operator_memo)
        ctx->operator_memo = ARENA_ALLOC_N(&ctx->arena, struct TcOperatorMemo, TC_OPERATOR_SLOTS + 1u);
    uint32_t h = sv_hash(op) ^ key->types * 2654435761u;
    return &ctx->operator_memo[(h ^ h >> 15) % TC_OPERATOR_SLOTS];
}

/* The rules above know the result of an operator on standard types. Name
 * the function that computes it: one of this module, or the library's. */
void tc_record_operator(TcContext *ctx, const AstExpr *expr, TcType *result) {
    if (ctx->silent || tc_expr_decl(ctx, expr)) return;
    /* A tree of literals gets its operators with its type. */
    TcType *open = tc_resolve(ctx, result);
    if (tc_image(ctx) && open->kind == TC_TY_VAR && (ctx->tvars[open->as.var.id].lit_kind == TC_LIT_INT ||
                                                    ctx->tvars[open->as.var.id].lit_kind == TC_LIT_FLOAT)) return;
    StrView op = expr->as.op_expr.op;
    const AstExpr *sides[2] = {expr->as.op_expr.lhs, expr->as.op_expr.rhs};
    uint32_t n = 0, arity = 0;
    TcFuncParam ps[2] = {{0}, {0}};
    for (uint32_t i = 0; i < 2; ++i) {
        if (!sides[i]) continue;
        TcType *t = tc_expr_type(ctx, sides[i]);
        if (t) t = operand_type(ctx, sides[i], tc_force_implicit(ctx, t));
        if (!t) goto named;
        ps[arity++].type = t;
    }
    if (!arity) goto named;
    result = tc_literal_default(ctx, result);
    TcType *second = arity == 2 ? ps[1].type : NULL;
    struct TcOperatorMemo key, *slot = operator_slot(ctx, op, ps[0].type, second, result, &key);
    if (slot && slot->types == key.types && slot->file == key.file && slot->imports == key.imports &&
        !memcmp(slot->op, key.op, sizeof(key.op))) {
        tc_record_decl(ctx, expr, slot->ref);
        return;
    }
    TcFuncParam *kept = ARENA_ALLOC_N(&ctx->arena, TcFuncParam, arity);
    memcpy(kept, ps, sizeof(*kept) * arity);
    TcType *want = tc_mk_func(ctx, kept, arity, result, true, true);
    TcSpecCand *cands = TC_SCRATCH_N(ctx, TcSpecCand, TC_MAX_OVERLOAD_CANDS);
    n = collect_operator_cands(ctx, op, ps[0].type, second, cands, TC_MAX_OVERLOAD_CANDS);
    uint32_t best = tc_pick_function(ctx, cands, n, false, true, want);
    if (best == TC_NO_INDEX) {
        n = tc_library_operators(ctx, tc_sv_to_cstr(&ctx->arena, op), ps[0].type, second, cands, TC_MAX_OVERLOAD_CANDS);
        best = tc_pick_function(ctx, cands, n, false, true, want);
    }
    if (best != TC_NO_INDEX) {
        if (slot) {
            *slot = key;
            slot->ref = cands[best].ref;
        }
        tc_record_decl(ctx, expr, cands[best].ref);
        return;
    }
named:
    tc_record_decl(ctx, expr, tc_named_ref(TC_REF_OPERATOR, op));
}

bool tc_has_operator_cands(TcContext *ctx, StrView op, TcType *lt, TcType *rt) {
    TcSpecCand *scs = TC_SCRATCH_N(ctx, TcSpecCand, TC_MAX_OVERLOAD_CANDS);
    return collect_operator_cands(ctx, op, lt, rt, scs, TC_MAX_OVERLOAD_CANDS) > 0;
}

/* Remember an operand whose type is known whatever the operator is. */
static void settle(TcContext *ctx, TcSettled *s, uint32_t side, const AstExpr *e, TcType *type) {
    if (tc_awaits_context(e, 0) || numeric_literal_tree(e) != TC_LIT_NONE ||
        tc_type_has_unknown(ctx, type, 0) || tc_type_has_variable(ctx, type, 0)) return;
    s->expr[side] = e;
    s->type[side] = type;
}

/* A type that names a parameter of some library signature: whatever gave
 * it was known only in outline. */
static bool leaks_parameter(TcContext *ctx, TcType *ty, unsigned depth) {
    ty = tc_resolve(ctx, ty);
    if (depth > 8u) return false;
    if (ty->kind == TC_TY_OPTIONAL || ty->kind == TC_TY_ARRAY || ty->kind == TC_TY_SET)
        return leaks_parameter(ctx, ty->as.inner, depth + 1u);
    if (ty->kind == TC_TY_NOMINAL) {
        for (uint32_t i = 0; i < ty->as.nominal.type_arg_count; ++i)
            if (leaks_parameter(ctx, ty->as.nominal.type_args[i], depth + 1u)) return true;
        return false;
    }
    if (ty->kind != TC_TY_GEN_PARAM) return false;
    StrView root = ty->as.gen_param.name;
    for (uint32_t i = 0; i < root.len; ++i) if (root.ptr[i] == '.') root.len = i;
    if (sv_eq_cstr(root, "Self") || sv_starts_with_cstr(root, "some ")) return false;
    uint32_t id;
    return !tc_lookup_active_gen(ctx, root, &id);
}

/* A type parameter of the declaration around this code whose bounds are all
 * known here. A dependent member can have more of them in a library. */
static bool written_parameter(TcContext *ctx, const TcType *ty) {
    for (uint32_t i = ctx->active_gen_count; i; --i) {
        const TcGenParamInfo *g = &ctx->active_gens[i - 1u];
        if (g->id != ty->as.gen_param.id) continue;
        return !memchr(g->name.ptr, '.', g->name.len) &&
               (!g->constraint || tc_bound_typedef(ctx, g->constraint) != TC_NO_INDEX);
    }
    return false;
}

/* (a, b) < (c, d): tuples of up to six elements that compare in turn. */
static bool tuples_compare(TcContext *ctx, TcType *a, TcType *b, const char *protocol) {
    if (a->kind != TC_TY_TUPLE || b->kind != TC_TY_TUPLE || a->as.tuple.count != b->as.tuple.count ||
        a->as.tuple.count < 2 || a->as.tuple.count > 6) return false;
    for (uint32_t i = 0; i < a->as.tuple.count; ++i) {
        TcType *x = a->as.tuple.elems[i].type, *y = b->as.tuple.elems[i].type;
        int32_t cost = 0;
        if (!tc_unify(ctx, x, y, &cost)) return false;
        x = tc_unwrap_alias(ctx, tc_resolve(ctx, x));
        if (x->kind == TC_TY_VAR || x->kind == TC_TY_ERROR) continue;
        if (x->kind == TC_TY_GEN_PARAM ? !tc_gen_param_satisfies_proto(ctx, x, protocol)
                                       : !tc_check_type_conforms(ctx, x, sv_from_cstr(protocol), 0)) return false;
    }
    return true;
}

static TcType *call_operator(TcContext *ctx, StrView op, TcSpecCand *cands, uint32_t n, const AstExpr *first,
                             const AstExpr *second, const TcSettled *settled, TcType *expected, SrcLoc loc) {
    AstCallArg pair[2] = {{sv_empty(), (AstExpr *)first, first->loc}};
    if (second) pair[1] = (AstCallArg){sv_empty(), (AstExpr *)second, second->loc};
    const TcSettled *outer = ctx->settled;
    ctx->settled = settled;
    TcType *result = tc_resolve_overload_call(ctx, tc_sv_to_cstr(&ctx->arena, op), cands, n, pair,
                                              second ? 2 : 1, NULL, 0, expected, loc);
    ctx->settled = outer;
    return result;
}

static TcType *try_resolve_operator_cands(TcContext *ctx, StrView op,
                                          const AstExpr *lhs_e, const AstExpr *rhs_e,
                                          TcType *lt, TcType *rt, TcType *expected, SrcLoc loc) {
    TcSpecCand *scs = TC_SCRATCH_N(ctx, TcSpecCand, TC_MAX_OVERLOAD_CANDS);
    uint32_t nf = collect_operator_cands(ctx, op, lt, rt, scs, TC_MAX_OVERLOAD_CANDS);
    bool scalars = lt && rt && lt->kind == TC_TY_PRIM && rt->kind == TC_TY_PRIM &&
                   tc_prim_is_numeric(lt->as.prim) && tc_prim_is_numeric(rt->as.prim);
    if (lt && rt && !scalars) {
        const char *name = tc_sv_to_cstr(&ctx->arena, op);
        nf += tc_library_operators(ctx, name, lt, rt, scs + nf, TC_MAX_OVERLOAD_CANDS - nf);
    }
    /* A library overload that gives Never only explains why not to use it. */
    uint32_t kept = 0;
    for (uint32_t i = 0; i < nf; ++i) {
        TcType *made = scs[i].is_from_sdk && scs[i].ret_type ? tc_resolve(ctx, scs[i].ret_type) : NULL;
        if (!made || made->kind != TC_TY_PRIM || made->as.prim != TC_PRIM_NEVER) scs[kept++] = scs[i];
    }
    nf = kept;
    if (nf == 0) return NULL;
    TcSettled settled = {{NULL, NULL}, {NULL, NULL}};
    if (lt && rt) {
        settle(ctx, &settled, 0, lhs_e, lt);
        settle(ctx, &settled, 1, rhs_e, rt);
    }
    return call_operator(ctx, op, scs, nf, lhs_e, rhs_e, &settled, expected, loc);
}

/* `.now() + 6` where a time is wanted: the library declares the sum of a time and a number. */
static TcType *library_shorthand(TcContext *ctx, const AstExpr *expr, TcType *owner, TcType *expected) {
    const AstExpr *lhs = expr->as.op_expr.lhs, *rhs = expr->as.op_expr.rhs;
    TcSpecCand *cands = TC_SCRATCH_N(ctx, TcSpecCand, TC_MAX_OVERLOAD_CANDS);
    uint32_t n = tc_library_operators(ctx, tc_sv_to_cstr(&ctx->arena, expr->as.op_expr.op), owner, owner, cands,
                                      TC_MAX_OVERLOAD_CANDS), kept = 0;
    AstCallArg pair[2] = {{sv_empty(), (AstExpr *)lhs, lhs->loc}, {sv_empty(), (AstExpr *)rhs, rhs->loc}};
    for (uint32_t i = 0; i < n; ++i)
        if (!cands[i].gen_param_count && tc_match_and_check_candidate(ctx, &cands[i], pair, 2, NULL, 0, expected))
            cands[kept++] = cands[i];
    TcSettled none = {{NULL, NULL}, {NULL, NULL}};
    return kept ? call_operator(ctx, expr->as.op_expr.op, cands, kept, lhs, rhs, &none, expected, expr->loc) : NULL;
}

/* The operand of an operator that this module or a library declares. What
 * it is decides which types can declare the operator. */
static TcType *check_operand(TcContext *ctx, const AstExpr *e, TcSettled *settled, uint32_t side) {
    if (!e || e->kind == EXPR_CLOSURE || e->kind == EXPR_NIL || e->kind == EXPR_KEYPATH ||
        numeric_literal_tree(e) != TC_LIT_NONE || tc_awaits_context(e, 0)) return NULL;
    uint32_t mark = tc_trail_mark(ctx), dots = ctx->dot_resolutions, overloads = ctx->overload_resolutions;
    bool silent = ctx->silent, failed = ctx->spec_had_error;
    int32_t cost = ctx->spec_cost;
    ctx->silent = true;
    ctx->spec_had_error = false;
    TcType *t = tc_force_implicit(ctx, tc_check_expr(ctx, e, NULL, false));
    bool known = !ctx->spec_had_error && !tc_type_has_unknown(ctx, t, 0) && !tc_type_has_variable(ctx, t, 0);
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    if (!silent || !known) {
        tc_trail_rollback(ctx, mark);
        ctx->spec_cost = cost;
        ctx->dot_resolutions = dots;
        ctx->overload_resolutions = overloads;
    }
    if (!known) return t->kind == TC_TY_ERROR || t->kind == TC_TY_VAR ? NULL : t;
    if (!silent) t = tc_force_implicit(ctx, tc_check_expr(ctx, e, NULL, false));
    settle(ctx, settled, side, e, t);
    return t;
}

/* Keep the overloads for this many operands, written before or after them. */
static uint32_t with_arity(TcSpecCand *cands, uint32_t n, uint32_t arity, uint64_t other_fixity) {
    uint32_t kept = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const AstDecl *d = cands[i].declaration;
        if (cands[i].param_count == arity && !(d && (d->mods & other_fixity))) cands[kept++] = cands[i];
    }
    return kept;
}

/* `Amount(raw: 1)` of a generic type whose arguments the call itself does not tell. */
static bool open_construction(TcContext *ctx, const AstExpr *e) {
    while (e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1) e = e->as.tuple.elems[0].value;
    if (e->kind != EXPR_CALL || e->as.call.callee->kind != EXPR_IDENT) return false;
    TcNameRef ref;
    if (!tc_lookup_type(ctx, e->as.call.callee->as.ident.name, &ref) || ref.tid >= ctx->typedef_count ||
        !ctx->typedefs[ref.tid].ast_decl || !ctx->typedefs[ref.tid].gen_param_count) return false;
    uint32_t mark = tc_trail_mark(ctx), dots = ctx->dot_resolutions, overloads = ctx->overload_resolutions;
    bool silent = ctx->silent, failed = ctx->spec_had_error;
    int32_t cost = ctx->spec_cost;
    ctx->silent = true;
    ctx->spec_had_error = false;
    (void)tc_check_expr(ctx, e, NULL, false);
    bool open = ctx->spec_had_error;
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    ctx->spec_cost = cost;
    ctx->dot_resolutions = dots;
    ctx->overload_resolutions = overloads;
    tc_trail_rollback(ctx, mark);
    return open;
}

/* An operator of this module between a value and such a construction, which takes the value's
 * arguments from the signature. A comparison that a conformance supplies is one of a type with
 * itself. NULL if there is neither. */
static TcType *with_open_construction(TcContext *ctx, const AstExpr *expr, TcType *expected) {
    const AstExpr *lhs = expr->as.op_expr.lhs, *rhs = expr->as.op_expr.rhs;
    if (!open_construction(ctx, lhs) && !open_construction(ctx, rhs)) return NULL;
    TcSettled settled = {{NULL, NULL}, {NULL, NULL}};
    TcType *a = check_operand(ctx, lhs, &settled, 0), *b = check_operand(ctx, rhs, &settled, 1);
    if (!a == !b) return NULL;
    TcSpecCand *cands = TC_SCRATCH_N(ctx, TcSpecCand, TC_MAX_OVERLOAD_CANDS);
    uint32_t n = with_arity(cands, collect_operator_cands(ctx, expr->as.op_expr.op, a, b, cands, TC_MAX_OVERLOAD_CANDS),
                            2, MOD_PREFIX | MOD_POSTFIX);
    if (n) return call_operator(ctx, expr->as.op_expr.op, cands, n, lhs, rhs, &settled, expected, expr->loc);
    StrView op = expr->as.op_expr.op;
    bool equal = sv_eq_cstr(op, "==") || sv_eq_cstr(op, "!=");
    if ((!equal && !sv_eq_cstr(op, ">") && !sv_eq_cstr(op, ">=") && !sv_eq_cstr(op, "<=")) ||
        !tc_check_type_conforms(ctx, a ? a : b, sv_from_cstr(equal ? "Equatable" : "Comparable"), 0)) return NULL;
    TcType *other = tc_check_expr(ctx, a ? rhs : lhs, a ? a : b, false);
    int32_t cost = 0;
    if (!tc_assignable(ctx, other, a ? a : b, &cost)) return NULL;
    ctx->spec_cost += cost;
    return tc_mk_bool(ctx);
}

/* An operator without a rule of its own. */
static TcType *declared_operator(TcContext *ctx, const AstExpr *expr, TcType *expected) {
    StrView op = expr->as.op_expr.op;
    const AstExpr *first = expr->as.op_expr.lhs ? expr->as.op_expr.lhs : expr->as.op_expr.rhs;
    const AstExpr *second = expr->as.op_expr.lhs ? expr->as.op_expr.rhs : NULL;
    TcSettled settled = {{NULL, NULL}, {NULL, NULL}};
    TcType *a = check_operand(ctx, first, &settled, 0), *b = check_operand(ctx, second, &settled, 1);
    TcSpecCand *cands = TC_SCRATCH_N(ctx, TcSpecCand, TC_MAX_OVERLOAD_CANDS);
    uint32_t n = collect_operator_cands(ctx, op, a, b, cands, TC_MAX_OVERLOAD_CANDS);
    uint64_t other = second ? MOD_PREFIX | MOD_POSTFIX : expr->kind == EXPR_PREFIX ? MOD_POSTFIX : MOD_PREFIX;
    n = with_arity(cands, n, second ? 2 : 1, other);
    if (a) n += tc_library_operators(ctx, tc_sv_to_cstr(&ctx->arena, op), a, second ? b ? b : a : NULL,
                                     cands + n, TC_MAX_OVERLOAD_CANDS - n);
    if (n) return call_operator(ctx, op, cands, n, first, second, &settled, expected, expr->loc);
    if (!a || (second && !b) || tc_name_may_be_imported(ctx, op) || library_operand(ctx, a)) return tc_mk_unknown(ctx);
    if (second)
        tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                     "binary operator '%.*s' cannot be applied to operands of type '%s' and '%s'",
                     (int)op.len, op.ptr, tc_ty_str(ctx, a), tc_ty_str(ctx, b));
    else
        tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                     "unary operator '%.*s' cannot be applied to an operand of type '%s'",
                     (int)op.len, op.ptr, tc_ty_str(ctx, a));
    return tc_mk_error(ctx);
}

static TcType *partial_range(TcContext *ctx, const AstExpr *expr, TcType *expected) {
    bool from = expr->kind == EXPR_POSTFIX;
    TcType *context = expected ? tc_unwrap_alias(ctx, tc_resolve(ctx, expected)) : NULL;
    if (context && context->kind == TC_TY_OPTIONAL) context = tc_unwrap_alias(ctx, tc_resolve(ctx, context->as.inner));
    TcType *hint = tc_binary_range_bound(ctx, context);
    /* An index or a pattern gives the type of the bound itself. */
    if (!hint && context && (context->kind == TC_TY_PRIM || context->kind == TC_TY_NOMINAL)) hint = context;
    TcType *bound = tc_check_expr_with_hint(ctx, from ? expr->as.op_expr.lhs : expr->as.op_expr.rhs, hint);
    bound = tc_force_implicit(ctx, bound);
    if (bound->kind == TC_TY_ERROR) return bound;
    StrView name = sv_from_cstr(from ? "PartialRangeFrom" : sv_eq_cstr(expr->as.op_expr.op, "...")
                                ? "PartialRangeThrough" : "PartialRangeUpTo");
    return tc_mk_nominal(ctx, sv_from_cstr("Swift"), name, &bound, 1, tc_find_typedef_idx(ctx, name));
}

/* What the operand of a sign has to be: the operator returns the type it takes, so an optional is
 * wrapped around the result, and so is an existential. */
static TcType *sign_context(TcContext *ctx, TcType *expected) {
    TcType *ty = expected ? tc_unwrap_alias(ctx, tc_resolve(ctx, expected)) : NULL;
    while (ty && ty->kind == TC_TY_OPTIONAL) ty = tc_unwrap_alias(ctx, tc_resolve(ctx, ty->as.inner));
    if (ty && ty->kind == TC_TY_NOMINAL && ty->as.nominal.type_def_idx < ctx->typedef_count &&
        ctx->typedefs[ty->as.nominal.type_def_idx].kind == TC_NOM_PROTOCOL) return NULL;
    return ty && ty->kind == TC_TY_ANY ? NULL : ty;
}

/* A prefix or postfix operator with an operand. */
TcType *tc_check_unary_op(TcContext *ctx, const AstExpr *expr, TcType *expected) {
    TcType *solved = tc_image_operator(ctx, expr, expected);
    if (solved) return solved;
    StrView op = expr->as.op_expr.op;
    bool prefix = expr->kind == EXPR_PREFIX;
    if (sv_eq_cstr(op, "...") || (prefix && sv_eq_cstr(op, "..<"))) return partial_range(ctx, expr, expected);
    bool sign = sv_eq_cstr(op, "-") || sv_eq_cstr(op, "+"), flip = sv_eq_cstr(op, "~"), not = sv_eq_cstr(op, "!");
    if (!prefix || (!sign && !flip && !not)) return declared_operator(ctx, expr, expected);
    const AstExpr *operand = expr->as.op_expr.rhs;
    TcType *t = tc_check_expr(ctx, operand, not ? NULL : sign_context(ctx, expected), false);
    t = tc_force_implicit(ctx, t);
    if (t->kind == TC_TY_ERROR) return tc_mk_error(ctx);
    if (not) {
        uint32_t mark = tc_trail_mark(ctx);
        int32_t cost = 0;
        if (tc_assignable(ctx, t, tc_mk_bool(ctx), &cost)) return tc_mk_bool(ctx);
        tc_trail_rollback(ctx, mark);
    } else if (t->kind == TC_TY_VAR) {
        TcLitKind lit = ctx->tvars[t->as.var.id].lit_kind;
        if (lit == TC_LIT_INT || (lit == TC_LIT_FLOAT && sign)) return t;
        /* The operand comes from something that is itself known in part. */
        if (lit == TC_LIT_NONE) return tc_mk_unknown(ctx);
    } else if (t->kind == TC_TY_PRIM) {
        bool is_unsigned = t->as.prim >= TC_PRIM_UINT && t->as.prim <= TC_PRIM_UINT64;
        if (sign ? tc_prim_is_numeric(t->as.prim) && !(sv_eq_cstr(op, "-") && is_unsigned)
                 : tc_prim_is_int(t->as.prim)) return t;
    } else if (t->kind == TC_TY_GEN_PARAM) {
        static const char *const bounds[] = {"BinaryInteger", "SignedNumeric", "SignedInteger", "FloatingPoint",
                                             "BinaryFloatingPoint", "AdditiveArithmetic"};
        uint32_t first = sv_eq_cstr(op, "-"), last = flip ? 1 : first ? 5 : 6;
        for (uint32_t i = first; i < last; ++i)
            if (tc_gen_param_satisfies_proto(ctx, t, bounds[i])) return t;
    }
    TcSpecCand *cands = TC_SCRATCH_N(ctx, TcSpecCand, TC_MAX_OVERLOAD_CANDS);
    uint32_t n = with_arity(cands, collect_operator_cands(ctx, op, t, NULL, cands, TC_MAX_OVERLOAD_CANDS), 1, MOD_POSTFIX);
    n += tc_library_operators(ctx, tc_sv_to_cstr(&ctx->arena, op), t, NULL, cands + n, TC_MAX_OVERLOAD_CANDS - n);
    TcSettled settled = {{NULL, NULL}, {NULL, NULL}};
    settle(ctx, &settled, 0, operand, t);
    if (n) return call_operator(ctx, op, cands, n, operand, NULL, &settled, expected, expr->loc);
    if (sign && operand->kind == EXPR_FLOAT &&
        tc_check_type_conforms(ctx, t, sv_from_cstr("ExpressibleByFloatLiteral"), 0))
        return t;
    if (not)
        tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                     "cannot convert value of type '%s' to expected argument type 'Bool'", tc_ty_str(ctx, t));
    else
        tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                     "unary operator '%.*s' cannot be applied to an operand of type '%s'",
                     (int)op.len, op.ptr, tc_ty_str(ctx, t));
    return tc_mk_error(ctx);
}

/* `target op= value` with an operator declared for the target's type.
 * False when there is none and the standard rules apply. */
TcType *tc_assign_with_operator(TcContext *ctx, const AstExpr *expr, TcType *target, const AstDecl **selected) {
    if (target->kind == TC_TY_ERROR || target->kind == TC_TY_VAR) {
        if (tc_image(ctx)) tc_check_compound_place(ctx, expr);
        return NULL;
    }
    TcType *got = tc_image_assignment(ctx, expr, target, selected);
    if (got) return got;
    StrView op = expr->as.op_expr.op;
    const AstExpr *value = expr->as.op_expr.rhs;
    TcSpecCand *cands = TC_SCRATCH_N(ctx, TcSpecCand, TC_MAX_OVERLOAD_CANDS);
    uint32_t n = with_arity(cands, collect_operator_cands(ctx, op, target, NULL, cands, TC_MAX_OVERLOAD_CANDS), 2, 0);
    TcSettled settled = {{NULL, NULL}, {NULL, NULL}};
    settle(ctx, &settled, 0, expr->as.op_expr.lhs, target);
    if (target->kind == TC_TY_PRIM) {
        /* The standard operators of these types have rules. */
        if (!n) return NULL;
    } else {
        TcType *given = check_operand(ctx, value, &settled, 1);
        uint32_t own = n;
        n += tc_library_operators(ctx, tc_sv_to_cstr(&ctx->arena, op), target, given ? given : target, cands + n,
                                  TC_MAX_OVERLOAD_CANDS - n);
        for (uint32_t i = own; !given && i < n;) {
            if (cands[i].gen_param_count) cands[i] = cands[--n];
            else ++i;
        }
    }
    AstCallArg pair[2] = {{sv_empty(), expr->as.op_expr.lhs, expr->loc}, {sv_empty(), expr->as.op_expr.rhs, value->loc}};
    const TcSettled *outer = ctx->settled;
    ctx->settled = &settled;
    bool fits = target->kind != TC_TY_PRIM;
    for (uint32_t i = 0; i < n && !fits; ++i)
        fits = tc_match_and_check_candidate(ctx, &cands[i], pair, 2, NULL, 0, NULL);
    ctx->settled = outer;
    if (!n || !fits) return NULL;
    got = call_operator(ctx, op, cands, n, expr->as.op_expr.lhs, value, &settled, NULL, expr->loc);
    *selected = tc_resolved_overload(ctx, expr);
    return got ? got : tc_mk_void(ctx);
}

static bool open_operand(TcContext *ctx, const TcType *ty) {
    return ty->kind == TC_TY_VAR && ctx->tvars[ty->as.var.id].lit_kind == TC_LIT_NONE && !ctx->tvars[ty->as.var.id].constraint;
}

/* `pointer + 8`: the library's pointers move by their stride. The table leaves these operators
 * out, but lists advanced(by:), which they are defined by. */
static TcType *moved_pointer(TcContext *ctx, StrView op, TcType *lt, TcType *rt) {
    uint32_t tid = lt->kind == TC_TY_NOMINAL ? tc_get_type_def_for_type(ctx, lt) : TC_NO_INDEX;
    if (tid >= ctx->typedef_count || ctx->typedefs[tid].ast_decl || !sv_eq_cstr(ctx->typedefs[tid].module, "Swift")) return NULL;
    bool minus = sv_eq_cstr(op, "-");
    if (!minus && !sv_eq_cstr(op, "+")) return NULL;
    TcMemberDef ms[4];
    uint32_t n = tc_collect_members_rec(ctx, tid, sv_from_cstr("advanced"), false, true, ms, 4, 0);
    for (uint32_t i = 0; i < n; ++i) {
        if (ms[i].kind != TC_MEM_FUNC || ms[i].param_count != 1 || !sv_eq_cstr(ms[i].params[0].label, "by")) continue;
        TcType *stride = tc_unwrap_alias(ctx, tc_resolve(ctx, ms[i].params[0].type));
        int32_t cost = 0;
        uint32_t mark = tc_trail_mark(ctx);
        if (minus && tc_type_same(ctx, lt, rt)) return stride;
        if (tc_assignable(ctx, rt, stride, &cost)) return lt;
        tc_trail_rollback(ctx, mark);
    }
    return NULL;
}

/* A collection that others can be appended to. */
static bool takes_elements(TcContext *ctx, TcType *ty) {
    if (ty->kind == TC_TY_ARRAY) return true;
    if (ty->kind == TC_TY_PRIM) return ty->as.prim == TC_PRIM_STRING || ty->as.prim == TC_PRIM_SUBSTRING;
    return ty->kind == TC_TY_NOMINAL && ty->as.nominal.type_def_idx < ctx->typedef_count &&
           (tc_nominal_is_subtype_of(ctx, ty->as.nominal.type_def_idx, sv_from_cstr("RangeReplaceableCollection"), 0) ||
            tc_check_type_conforms(ctx, ty, sv_from_cstr("RangeReplaceableCollection"), 0));
}

/* Whether a literal among the operands of a sum can take the type that the sum should have. */
static bool sum_has_literal(const AstExpr *e) {
    e = numeric_ungroup(e);
    if (e && e->kind == EXPR_BINARY && sv_eq_cstr(e->as.op_expr.op, "+"))
        return sum_has_literal(e->as.op_expr.lhs) || sum_has_literal(e->as.op_expr.rhs);
    return e && (e->kind == EXPR_STRING || e->kind == EXPR_STRING_INTERP || e->kind == EXPR_ARRAY);
}

/* `list + 4...6`: the collection that can grow keeps its type, the left one if both can. */
TcType *tc_joined_sequences(TcContext *ctx, TcType *a, TcType *b) {
    a = tc_unwrap_alias(ctx, tc_resolve(ctx, a));
    b = tc_unwrap_alias(ctx, tc_resolve(ctx, b));
    bool left = takes_elements(ctx, a);
    if (!left && !takes_elements(ctx, b)) return NULL;
    TcType *x = tc_iteration_element(ctx, a), *y = tc_iteration_element(ctx, b);
    if (!x || !y || tc_resolve(ctx, x)->kind == TC_TY_ERROR || tc_resolve(ctx, y)->kind == TC_TY_ERROR) return NULL;
    uint32_t mark = tc_trail_mark(ctx);
    if (tc_unify(ctx, x, y, NULL)) return left ? a : b;
    tc_trail_rollback(ctx, mark);
    return NULL;
}

static TcType *binary_range_type(TcContext *ctx, StrView op, TcType *bound) {
    StrView name = sv_from_cstr(sv_eq_cstr(op, "..<") ? "Range" : "ClosedRange");
    return tc_mk_nominal(ctx, sv_from_cstr("Swift"), name, &bound, 1, tc_find_typedef_idx(ctx, name));
}

TcType *tc_binary_range_bound(TcContext *ctx, TcType *range) {
    if (range && range->kind == TC_TY_NOMINAL && range->as.nominal.type_arg_count == 1 &&
        (sv_eq_cstr(range->as.nominal.name, "Range") ||
         sv_eq_cstr(range->as.nominal.name, "ClosedRange") ||
         sv_eq_cstr(range->as.nominal.name, "PartialRangeFrom") ||
         sv_eq_cstr(range->as.nominal.name, "PartialRangeThrough") ||
         sv_eq_cstr(range->as.nominal.name, "PartialRangeUpTo")))
        return tc_unwrap_alias(ctx, tc_resolve(ctx, range->as.nominal.type_args[0]));
    return NULL;
}

/* `.none` after ?? is a case of the payload when that type has one. */
static bool has_own_case(TcContext *ctx, TcType *payload, const AstExpr *shorthand) {
    const AstExpr *e = numeric_ungroup(shorthand);
    if (e && e->kind == EXPR_CALL) e = e->as.call.callee;
    uint32_t tid = payload->kind == TC_TY_NOMINAL ? payload->as.nominal.type_def_idx : TC_NO_INDEX;
    TcMemberDef found;
    return e && e->kind == EXPR_IMPLICIT_MEMBER && tid < ctx->typedef_count &&
           tc_collect_members_rec(ctx, tid, e->as.ident.name, true, false, &found, 1, 0) > 0;
}

/* Whether some operand names its own type, as `height` does in `height + .six + .half`. */
static bool names_own_type(const AstExpr *e) {
    e = numeric_ungroup(e);
    if (!e || e->kind == EXPR_INT || e->kind == EXPR_FLOAT || e->kind == EXPR_NIL) return false;
    if (e->kind == EXPR_BINARY) return names_own_type(e->as.op_expr.lhs) || names_own_type(e->as.op_expr.rhs);
    if (e->kind == EXPR_PREFIX) return names_own_type(e->as.op_expr.rhs);
    if (e->kind == EXPR_TERNARY) return names_own_type(e->as.ternary.then_expr) || names_own_type(e->as.ternary.else_expr);
    return !tc_awaits_context(e, 0);
}

/* A literal other than a number that a type of its own can be written as. */
static bool open_literal(const AstExpr *e) {
    e = numeric_ungroup(e);
    return e && (e->kind == EXPR_BOOL || e->kind == EXPR_ARRAY || e->kind == EXPR_DICT || e->kind == EXPR_STRING_INTERP);
}

/* Text literals alone or joined by operators. */
static bool joins_text(const AstExpr *e) {
    e = numeric_ungroup(e);
    if (e && e->kind == EXPR_BINARY) return joins_text(e->as.op_expr.lhs) && joins_text(e->as.op_expr.rhs);
    return e && e->kind == EXPR_STRING;
}

TcType *tc_check_binary_op(TcContext *ctx, const AstExpr *expr, TcType *expected) {
    const AstExpr *op_l = numeric_ungroup(expr->as.op_expr.lhs);
    const AstExpr *op_r = numeric_ungroup(expr->as.op_expr.rhs);
    if (sv_eq_cstr(expr->as.op_expr.op, "+") && expected && ctx->outer_call && op_l && op_r &&
        (op_l->kind == EXPR_ARRAY || op_r->kind == EXPR_ARRAY)) {
        TcType *open = tc_resolve(ctx, expected);
        if (open->kind == TC_TY_VAR && ctx->tvars[open->as.var.id].lit_kind == TC_LIT_NONE) {
            uint32_t mark = tc_trail_mark(ctx);
            TcType *made = tc_mk_array(ctx, tc_mk_tvar(ctx, TC_LIT_NONE, false));
            if (tc_ask_outer_call(ctx, expected, made)) {
                TcType *cand = tc_resolve(ctx, made);
                TcType *try_l = cand->kind == TC_TY_ARRAY ? tc_try_context(ctx, op_l, cand) : NULL;
                TcType *try_r = try_l && try_l->kind != TC_TY_ERROR ? tc_try_context(ctx, op_r, cand) : NULL;
                if (try_r && try_r->kind != TC_TY_ERROR) expected = cand;
                else tc_trail_rollback(ctx, mark);
            } else tc_trail_rollback(ctx, mark);
        }
    }
    /* Free module-declared operators returning a function type (e.g. KeyPath predicate builders
     * like `\.count > 0` or `\.loc == .path || \.loc == .query`) need the contextual function type
     * to infer generic root types before operands are checked. */
    if (expected && op_l && op_r) {
        TcType *exp_fn = tc_unwrap_alias(ctx, tc_resolve(ctx, expected));
        while (exp_fn && exp_fn->kind == TC_TY_OPTIONAL)
            exp_fn = tc_unwrap_alias(ctx, tc_resolve(ctx, exp_fn->as.inner));
        if (exp_fn && exp_fn->kind == TC_TY_FUNC) {
            TcSpecCand *scs = TC_SCRATCH_N(ctx, TcSpecCand, TC_MAX_OVERLOAD_CANDS);
            uint32_t nf = collect_operator_cands(ctx, expr->as.op_expr.op, NULL, NULL, scs, TC_MAX_OVERLOAD_CANDS);
            uint32_t kept = 0;
            for (uint32_t i = 0; i < nf; ++i) {
                const AstDecl *d = scs[i].declaration;
                TcType *rt = scs[i].ret_type ? tc_unwrap_alias(ctx, tc_resolve(ctx, scs[i].ret_type)) : NULL;
                if (!scs[i].is_from_sdk && scs[i].param_count == 2 &&
                    !(d && (d->mods & (MOD_PREFIX | MOD_POSTFIX))) &&
                    rt && rt->kind == TC_TY_FUNC) {
                    scs[kept++] = scs[i];
                }
            }
            if (kept) {
                TcSettled none = {{NULL, NULL}, {NULL, NULL}};
                const AstExpr *prev_expr = ctx->current_expr;
                uint32_t mark = tc_trail_mark(ctx), dots = ctx->dot_resolutions, overloads = ctx->overload_resolutions;
                bool prev_silent = ctx->silent, prev_failed = ctx->spec_had_error;
                int32_t prev_cost = ctx->spec_cost;
                ctx->silent = true;
                ctx->spec_had_error = false;
                ctx->current_expr = expr;
                TcType *probe = call_operator(ctx, expr->as.op_expr.op, scs, kept, op_l, op_r, &none, exp_fn, expr->loc);
                bool ok = probe && !ctx->spec_had_error && probe->kind != TC_TY_ERROR && !tc_type_has_unknown(ctx, probe, 0);
                ctx->silent = prev_silent;
                ctx->spec_had_error = prev_failed;
                ctx->current_expr = prev_expr;
                if (ok) {
                    if (prev_silent) return probe;
                    tc_trail_rollback(ctx, mark);
                    ctx->dot_resolutions = dots;
                    ctx->overload_resolutions = overloads;
                    ctx->spec_cost = prev_cost;
                    ctx->current_expr = expr;
                    TcType *res = call_operator(ctx, expr->as.op_expr.op, scs, kept, op_l, op_r, &none, exp_fn, expr->loc);
                    ctx->current_expr = prev_expr;
                    if (res && res->kind != TC_TY_ERROR) {
                        tc_set_expr_type(ctx, expr, res);
                        return res;
                    }
                } else {
                    tc_trail_rollback(ctx, mark);
                    ctx->dot_resolutions = dots;
                    ctx->overload_resolutions = overloads;
                    ctx->spec_cost = prev_cost;
                }
            }
        }
    }
    TcType *solved = tc_image_operator(ctx, expr, expected);
    if (solved) return solved;
    StrView op = expr->as.op_expr.op;
    const AstExpr *lhs_e = expr->as.op_expr.lhs;
    const AstExpr *rhs_e = expr->as.op_expr.rhs;

    bool is_nil_coalesce = sv_eq_cstr(op, "??");
    if (!tc_is_builtin_binary_op_name(op) && !is_nil_coalesce && !sv_eq_cstr(op, "...") && !sv_eq_cstr(op, "..<") &&
        !sv_eq_cstr(op, "===") && !sv_eq_cstr(op, "!==")) return declared_operator(ctx, expr, expected);
    if (!is_nil_coalesce && (solved = with_open_construction(ctx, expr, expected))) return solved;
    bool is_eq = sv_eq_cstr(op, "==") || sv_eq_cstr(op, "!=");
    bool is_cmp = sv_eq_cstr(op, "<") || sv_eq_cstr(op, "<=") ||
                  sv_eq_cstr(op, ">") || sv_eq_cstr(op, ">=");
    bool is_range = sv_eq_cstr(op, "..<") || sv_eq_cstr(op, "...");
    bool is_pat_match = sv_eq_cstr(op, "~=");
    bool is_shift = sv_eq_cstr(op, "<<") || sv_eq_cstr(op, ">>") ||
                    sv_eq_cstr(op, "&<<") || sv_eq_cstr(op, "&>>");
    bool l_imp = tc_expr_starts_with_implicit_member(lhs_e);
    bool r_imp = tc_expr_starts_with_implicit_member(rhs_e);
    bool l_adapt = is_lit_adaptable_expr(lhs_e);
    bool r_adapt = is_lit_adaptable_expr(rhs_e);

    /* Two compound operands can appear equally adaptable. Prefer the
     * typed subtree as the anchor; otherwise a decimal literal supplies
     * the default floating type for the whole literal expression. */
    TcType *context = expected ? tc_apply_body_eqs(ctx, tc_unwrap_alias(ctx, tc_resolve(ctx, expected))) : NULL;
    if (context && context->kind == TC_TY_OPTIONAL)
        context = tc_unwrap_alias(ctx, tc_resolve(ctx, context->as.inner));
    if (is_range) context = tc_binary_range_bound(ctx, context);
    if (sv_eq_cstr(op, "&&") || sv_eq_cstr(op, "||")) context = tc_mk_bool(ctx);
    TcType *literal_hint = NULL;
    if (l_adapt && r_adapt && !is_nil_coalesce && !is_pat_match && !is_shift && !l_imp && !r_imp) {
        TcLitKind left = numeric_literal_tree(lhs_e);
        TcLitKind right = numeric_literal_tree(rhs_e);
        if (left != TC_LIT_NONE && right != TC_LIT_NONE) {
            if (!is_eq && !is_cmp && context && context->kind == TC_TY_PRIM &&
                tc_prim_is_numeric(context->as.prim))
                literal_hint = context;
            else if (!is_eq && !is_cmp && !is_range && context && context->kind == TC_TY_NOMINAL &&
                     tc_has_operator_cands(ctx, op, context, context))
                literal_hint = context; /* 2 + 0.5 of a type that literals can write and that declares + */
            else if (left == TC_LIT_FLOAT || right == TC_LIT_FLOAT)
                literal_hint = tc_mk_double(ctx);
        } else {
            /* 2.5 * .pi / 180: the shorthand is looked up in the type of
             * the whole expression, or in Double beside a decimal literal. */
            bool shorthand = tc_awaits_context(left != TC_LIT_NONE ? rhs_e : lhs_e, 0);
            TcType *whole = is_eq || is_cmp || is_range ? NULL : context;
            if (whole && (whole->kind != TC_TY_PRIM || !tc_prim_is_float(whole->as.prim))) whole = NULL;
            if (shorthand && (left != TC_LIT_NONE || right != TC_LIT_NONE))
                literal_hint = whole ? whole : left == TC_LIT_FLOAT || right == TC_LIT_FLOAT ? tc_mk_double(ctx) : NULL;
            if (!literal_hint && left != TC_LIT_NONE) r_adapt = shorthand;
            else if (!literal_hint && right != TC_LIT_NONE) l_adapt = shorthand;
        }
    }
    /* (a + b) == .zero: a compound operand of its own type gives the
     * shorthand on the other side its base. */
    if (l_adapt && r_adapt && !is_nil_coalesce && tc_awaits_context(lhs_e, 0) != tc_awaits_context(rhs_e, 0)) {
        if (tc_awaits_context(rhs_e, 0) && lhs_e->kind != EXPR_NIL &&
            numeric_literal_tree(lhs_e) == TC_LIT_NONE) l_adapt = false;
        else if (tc_awaits_context(lhs_e, 0) && rhs_e->kind != EXPR_NIL &&
                 numeric_literal_tree(rhs_e) == TC_LIT_NONE) r_adapt = false;
    }

    /* In a + .b + .c the sum on the left finds its type in a, and gives it to .c. */
    if (l_adapt && r_adapt && !literal_hint && !is_nil_coalesce && !is_shift &&
        (tc_awaits_context(lhs_e, 0) || tc_awaits_context(rhs_e, 0)) &&
        names_own_type(lhs_e) != names_own_type(rhs_e)) {
        if (names_own_type(lhs_e)) l_adapt = false;
        else r_adapt = false;
    }
    if ((is_eq || is_cmp) && !l_adapt && !r_adapt && open_literal(lhs_e) != open_literal(rhs_e)) {
        if (open_literal(lhs_e)) l_adapt = true;
        else r_adapt = true;
    }

    if ((is_eq || is_cmp) && l_imp != r_imp && !literal_hint) {
        /* 0.0 == .nan */
        TcLitKind other = numeric_literal_tree(l_imp ? rhs_e : lhs_e);
        if (other != TC_LIT_NONE) literal_hint = other == TC_LIT_FLOAT ? tc_mk_double(ctx) : tc_mk_int(ctx);
    }
    if (l_adapt && r_adapt && !literal_hint && floating_choices(op, false) &&
        (!context || context->kind == TC_TY_VAR)) {
        bool decimal = false;
        if (decimal_with_shorthand(expr, &decimal) && decimal) literal_hint = tc_mk_double(ctx);
    }
    /* "0." + "5" of a type that text can write and that declares +. */
    if (!literal_hint && !is_eq && !is_cmp && !is_range && !is_nil_coalesce && context && context->kind == TC_TY_NOMINAL &&
        joins_text(lhs_e) && joins_text(rhs_e) &&
        tc_check_type_conforms(ctx, context, sv_from_cstr("ExpressibleByStringLiteral"), 0) &&
        tc_has_operator_cands(ctx, op, context, context)) literal_hint = context;
    if (sv_eq_cstr(op, "+")) {
        TcType *appended = append_to_literal(ctx, lhs_e, rhs_e, context);
        if (appended) return appended;
    }

    TcType *lt = NULL;
    TcType *rt = NULL;

    /* An overloaded operator may accept two different operand types.
     * Use its declared parameters to resolve shorthand operands before
     * assuming that either side has the type of its sibling. */
    if (!is_nil_coalesce && (l_imp || r_imp) && expected) {
        TcType *owner = tc_unwrap_alias(ctx, tc_resolve(ctx, expected));
        if (owner->kind == TC_TY_OPTIONAL)
            owner = tc_unwrap_alias(ctx, tc_resolve(ctx, owner->as.inner));
        if (owner->kind == TC_TY_NOMINAL) {
            TcType *resolved = try_resolve_operator_cands(ctx, op, lhs_e, rhs_e, owner, NULL,
                                                          expected, expr->loc);
            if (!resolved) resolved = library_shorthand(ctx, expr, owner, expected);
            if (resolved) return resolved;
        }
    }

    if (is_nil_coalesce) {
        TcType *result = expected ? tc_unwrap_alias(ctx, tc_resolve(ctx, expected)) : NULL;
        if (result && result->kind == TC_TY_VAR) result = NULL;
        TcType *lhs_hint = result ? tc_flatten_opt(ctx, result) : NULL;
        bool needs_lhs = l_imp || lhs_e->kind == EXPR_NIL || tc_expr_has_optional_chain(ctx, lhs_e) ||
                         tc_result_awaits_context(lhs_e);
        if (needs_lhs && !lhs_hint && !r_imp && rhs_e->kind != EXPR_NIL) {
            /* Resolve a result-overloaded optional call from its fallback. */
            rt = tc_check_expr(ctx, rhs_e, NULL, false);
            lhs_hint = tc_flatten_opt(ctx, tc_unwrap_alias(ctx, tc_resolve(ctx, rt)));
            /* In a?.place ?? (x: 0, y: 0) the numbers take their type from the place. */
            const AstExpr *pair = numeric_ungroup(rhs_e);
            if (pair && pair->kind == EXPR_TUPLE && !l_imp && !tc_result_awaits_context(lhs_e)) lhs_hint = rt = NULL;
        }
        lt = tc_check_expr(ctx, lhs_e, needs_lhs ? lhs_hint : NULL, false);
        lt = tc_unwrap_alias(ctx, tc_resolve(ctx, lt));
        if (result && !needs_lhs && lt->kind == TC_TY_OPTIONAL && lhs_e->kind == EXPR_CALL) {
            /* `x.map { [$0] } ?? []` can make a slice if one is wanted. */
            uint32_t mark = tc_trail_mark(ctx);
            int32_t cost = 0;
            bool open = tc_type_is_open(ctx, lt), fits = tc_assignable(ctx, lt, lhs_hint, &cost);
            /* `x.map(Result.success)` leaves the kind of failure to the context. */
            if (!open || !fits) tc_trail_rollback(ctx, mark);
            TcType *wanted = fits ? NULL : tc_try_context(ctx, lhs_e, lhs_hint);
            if (wanted && wanted->kind != TC_TY_ERROR)
                lt = tc_unwrap_alias(ctx, tc_resolve(ctx, tc_check_expr(ctx, lhs_e, lhs_hint, false)));
        }
        if (!rt) {
            TcType *hint = lt;
            if (lt->kind == TC_TY_OPTIONAL) {
                /* A double optional can consume a nil fallback at the
                 * payload level. A single optional needs the lifting
                 * overload when the fallback itself is an optional case. */
                TcType *payload = tc_unwrap_alias(ctx, tc_resolve(ctx, lt->as.inner));
                if (payload->kind == TC_TY_OPTIONAL ||
                    (rhs_e->kind != EXPR_NIL && (!tc_expr_is_optional_implicit_case(rhs_e) ||
                                                 has_own_case(ctx, payload, rhs_e))))
                    hint = payload;
            }
            if (hint->kind == TC_TY_ERROR || hint->kind == TC_TY_VAR)
                hint = result ? result : tc_leftover_context(ctx, rhs_e, hint);
            /* The fallback can be an optional itself. */
            bool either = lt->kind == TC_TY_OPTIONAL && hint != lt && hint != result && rhs_e->kind != EXPR_CLOSURE;
            /* In a.map { .init($0) } ?? b.map { .init($0) } the second one is as optional as the first. */
            if (either && tc_result_awaits_context(rhs_e)) {
                TcType *plain = tc_try_context(ctx, rhs_e, hint), *lifted = NULL;
                if (!plain || (rhs_e->kind == EXPR_CALL && tc_type_has_unknown(ctx, plain, 0))) lifted = tc_try_context(ctx, rhs_e, lt);
                if (lifted && (!plain || !tc_type_has_unknown(ctx, lifted, 0))) {
                    hint = lt;
                    either = false;
                }
            }
            rt = either ? tc_check_expr_with_hint(ctx, rhs_e, hint) : tc_check_expr(ctx, rhs_e, hint, false);
        }
    } else if (is_shift) {
        /* BinaryInteger shift counts are independent of the result width. */
        bool integer = context && context->kind == TC_TY_PRIM && tc_prim_is_int(context->as.prim);
        lt = tc_check_expr(ctx, lhs_e, integer ? context : NULL, false);
        rt = tc_check_expr(ctx, rhs_e, NULL, false);
    } else if (literal_hint) {
        lt = tc_check_expr(ctx, lhs_e, literal_hint, false);
        rt = tc_check_expr(ctx, rhs_e, literal_hint, false);
    } else if (sv_eq_cstr(op, "+") && context && context->kind == TC_TY_ARRAY &&
               (tc_result_awaits_context(lhs_e) || tc_result_awaits_context(rhs_e))) {
        /* Both parts of a joined array have its elements. */
        lt = tc_check_expr(ctx, lhs_e, tc_result_awaits_context(lhs_e) ? context : NULL, false);
        rt = tc_check_expr(ctx, rhs_e, tc_result_awaits_context(rhs_e) ? context : NULL, false);
    } else if (is_eq || is_cmp || is_range || is_pat_match) {
        if (!l_adapt && r_adapt) {
            lt = tc_check_expr(ctx, lhs_e, NULL, false);
            lt = tc_unwrap_alias(ctx, tc_resolve(ctx, lt));
            TcType *bound = is_pat_match ? tc_binary_range_bound(ctx, lt) : NULL;
            rt = tc_check_expr_with_hint(ctx, rhs_e, bound ? bound : lt);
        } else if (l_adapt && !r_adapt) {
            rt = tc_check_expr(ctx, rhs_e, NULL, false);
            rt = tc_unwrap_alias(ctx, tc_resolve(ctx, rt));
            if (is_pat_match) {
                const AstExpr *pat = numeric_ungroup(lhs_e);
                TcType *hint = NULL;
                if (pat && pat->kind == EXPR_BINARY &&
                    (sv_eq_cstr(pat->as.op_expr.op, "...") || sv_eq_cstr(pat->as.op_expr.op, "..<")))
                    hint = binary_range_type(ctx, pat->as.op_expr.op, rt);
                lt = tc_check_expr(ctx, lhs_e, hint, false);
            } else lt = tc_check_expr_with_hint(ctx, lhs_e, rt);
        } else if (is_range && context) {
            lt = tc_check_expr(ctx, lhs_e, context, false);
            rt = tc_check_expr(ctx, rhs_e, context, false);
        } else {
            lt = tc_check_expr(ctx, lhs_e, NULL, false);
            if (is_pat_match) {
                TcType *lres = tc_unwrap_alias(ctx, tc_resolve(ctx, lt));
                TcType *bound = tc_binary_range_bound(ctx, lres);
                rt = tc_check_expr_with_hint(ctx, rhs_e, bound ? bound : lres);
            } else {
                rt = tc_check_expr(ctx, rhs_e, NULL, false);
                if (is_eq) {
                    TcType *lr = tc_unwrap_alias(ctx, tc_resolve(ctx, lt));
                    TcType *rr = tc_unwrap_alias(ctx, tc_resolve(ctx, rt));
                    if (tc_type_has_unknown(ctx, lr, 0) &&
                        rr->kind != TC_TY_ERROR && rr->kind != TC_TY_VAR && !tc_type_has_unknown(ctx, rr, 0)) {
                        TcType *retried = tc_try_context(ctx, lhs_e, rr);
                        if (retried && retried->kind != TC_TY_ERROR && !tc_type_has_unknown(ctx, retried, 0))
                            lt = tc_check_expr(ctx, lhs_e, rr, false);
                    }
                }
            }
        }
    } else if (!l_adapt && r_adapt) {
        lt = tc_check_expr(ctx, lhs_e, NULL, false);
        lt = tc_apply_body_eqs(ctx, tc_unwrap_alias(ctx, tc_resolve(ctx, lt)));
        rt = tc_check_expr_with_hint(ctx, rhs_e, lt);
    } else if (l_adapt && !r_adapt) {
        rt = tc_check_expr(ctx, rhs_e, NULL, false);
        rt = tc_apply_body_eqs(ctx, tc_unwrap_alias(ctx, tc_resolve(ctx, rt)));
        lt = tc_check_expr_with_hint(ctx, lhs_e, rt);
    } else if (sv_eq_cstr(op, "+") &&
               (numeric_ungroup(lhs_e)->kind == EXPR_ARRAY) != (numeric_ungroup(rhs_e)->kind == EXPR_ARRAY)) {
        /* In shapes + [circle] the literal holds what `shapes` holds, if those are boxes. */
        bool left = numeric_ungroup(lhs_e)->kind == EXPR_ARRAY;
        const AstExpr *rest = left ? rhs_e : lhs_e, *array = left ? lhs_e : rhs_e;
        TcType *whole = tc_check_expr(ctx, rest, tc_leftover_context(ctx, rest, context), false);
        TcType *literal = holds_boxes(ctx, whole)
                        ? tc_check_expr_with_hint(ctx, array, tc_resolve(ctx, whole))
                        : tc_check_expr(ctx, array, tc_leftover_context(ctx, array, context), false);
        lt = left ? literal : whole;
        rt = left ? whole : literal;
    } else if (sv_eq_cstr(op, "&&") || sv_eq_cstr(op, "||")) {
        /* `ok && fail()` with a generic result asks for a Bool on either side. */
        lt = tc_check_expr_with_hint(ctx, lhs_e, context);
        rt = tc_check_expr_with_hint(ctx, rhs_e, context);
    } else {
        TcType *op_hint = l_adapt && r_adapt && context && context->kind == TC_TY_PRIM &&
                          tc_prim_is_numeric(context->as.prim) ? context : NULL;
        lt = op_hint ? tc_check_expr_with_hint(ctx, lhs_e, op_hint)
                     : tc_check_expr(ctx, lhs_e, tc_leftover_context(ctx, lhs_e, context), false);
        rt = op_hint ? tc_check_expr_with_hint(ctx, rhs_e, op_hint)
                     : tc_check_expr(ctx, rhs_e, tc_leftover_context(ctx, rhs_e, context), false);
    }

    lt = tc_apply_body_eqs(ctx, tc_unwrap_alias(ctx, tc_resolve(ctx, lt)));
    rt = tc_apply_body_eqs(ctx, tc_unwrap_alias(ctx, tc_resolve(ctx, rt)));

    /* An optional is kept only where the operator can take one. */
    if (!is_nil_coalesce && rhs_e->kind != EXPR_NIL && lhs_e->kind != EXPR_NIL) {
        if (!is_eq || rt->kind != TC_TY_OPTIONAL || rt->implicit_unwrap) lt = tc_force_implicit(ctx, lt);
        if (!is_eq || lt->kind != TC_TY_OPTIONAL) rt = tc_force_implicit(ctx, rt);
    }

    if (lt->kind == TC_TY_ERROR || rt->kind == TC_TY_ERROR) {
        /* The unknown side would have given nil or [] its type. */
        TcType *known = lt->kind == TC_TY_ERROR ? rt : lt;
        if (known->kind == TC_TY_VAR) ctx->tvars[known->as.var.id].open = true;
        return is_eq && (lhs_e->kind == EXPR_NIL || rhs_e->kind == EXPR_NIL) ? tc_mk_bool(ctx) : tc_mk_error(ctx);
    }

    if (leaks_parameter(ctx, lt, 0) || leaks_parameter(ctx, rt, 0) ||
        (!is_nil_coalesce && (tc_is_c_typedef(ctx, lt) || tc_is_c_typedef(ctx, rt)))) {
        TcType *unknown = tc_mk_unknown(ctx);
        return is_eq || is_cmp ? tc_mk_bool(ctx) : unknown;
    }

    /* Two operands of open type fit every overload, so none is chosen for them. */
    if (!is_nil_coalesce && !is_pat_match && open_operand(ctx, lt) && open_operand(ctx, rt)) {
        TcType *unknown = tc_mk_unknown(ctx);
        return is_eq || is_cmp || sv_eq_cstr(op, "&&") || sv_eq_cstr(op, "||") ? tc_mk_bool(ctx) : unknown;
    }

    /* Mixed integer widths are comparable, but a Range still has one
     * Bound type, and arithmetic still requires matching operand types. */
    if ((is_cmp || is_eq) && lt->kind == TC_TY_PRIM && rt->kind == TC_TY_PRIM &&
        tc_prim_is_int(lt->as.prim) && tc_prim_is_int(rt->as.prim))
        return tc_mk_bool(ctx);

    /* Logical &&, || */
    if (sv_eq_cstr(op, "&&") || sv_eq_cstr(op, "||")) {
        int32_t c = 0;
        if (!tc_assignable(ctx, lt, tc_mk_bool(ctx), &c) || !tc_assignable(ctx, rt, tc_mk_bool(ctx), &c)) {
            tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                         "binary operator '%.*s' cannot be applied to operands of type '%s' and '%s'",
                         (int)op.len, op.ptr, tc_ty_str(ctx, lt), tc_ty_str(ctx, rt));
            return tc_mk_error(ctx);
        }
        return tc_mk_bool(ctx);
    }

    /* Nil-coalescing ?? */
    if (sv_eq_cstr(op, "??")) {
        if (lt->kind == TC_TY_VAR && ctx->tvars[lt->as.var.id].lit_kind == TC_LIT_NIL) {
            return rt;
        }
        if (lt->kind != TC_TY_OPTIONAL) {
            /* Swift accepts a redundant fallback on a nonoptional value
             * through optional promotion, provided its type agrees. */
            int32_t cost = 0;
            if (tc_assignable(ctx, rt, lt, &cost)) return lt;
            tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                         "cannot convert fallback of type '%s' to '%s'", tc_ty_str(ctx, rt), tc_ty_str(ctx, lt));
            return tc_mk_error(ctx);
        }
        TcType *inner = lt->as.inner;
        uint32_t mk = tc_trail_mark(ctx);
        int32_t c = 0;
        /* Any? ?? Any? is an Any? unless the context wants an Any: an optional is put into an
         * Any only where nothing else fits. */
        TcType *held = tc_unwrap_alias(ctx, tc_resolve(ctx, inner));
        TcType *wanted = expected ? tc_unwrap_alias(ctx, tc_resolve(ctx, expected)) : NULL;
        if (wanted && wanted->kind == TC_TY_VAR) wanted = NULL;
        if (rt->kind == TC_TY_OPTIONAL && held->kind == TC_TY_ANY &&
            (!wanted || wanted->kind == TC_TY_OPTIONAL) &&
            tc_unwrap_alias(ctx, tc_resolve(ctx, rt->as.inner))->kind == TC_TY_ANY) return rt;
        TcType *chosen = NULL;
        if (tc_assignable(ctx, rt, inner, &c)) {
            chosen = tc_join_marks(ctx, inner, inner, rt);
        } else {
            tc_trail_rollback(ctx, mk);
        }
        if (!chosen && rt->kind == TC_TY_OPTIONAL) {
            mk = tc_trail_mark(ctx);
            c = 0;
            if (tc_assignable(ctx, inner, rt->as.inner, &c)) {
                chosen = tc_join_marks(ctx, rt, lt, rt);
            } else {
                tc_trail_rollback(ctx, mk);
            }
            if (chosen && wanted && wanted->kind == TC_TY_OPTIONAL && !tc_type_same(ctx, chosen, wanted)) {
                uint32_t wmk = tc_trail_mark(ctx);
                int32_t wc = 0;
                if (tc_assignable(ctx, inner, wanted->as.inner, &wc) &&
                    tc_assignable(ctx, rt->as.inner, wanted->as.inner, &wc))
                    chosen = wanted;
                else
                    tc_trail_rollback(ctx, wmk);
            }
        }
        if (!chosen) {
            /* Nearest common supertype / existential of both operands first; fall back to context. */
            TcType *joined = tc_join_branches(ctx, inner, rt);
            if (joined) {
                chosen = joined;
            } else if (wanted) {
                mk = tc_trail_mark(ctx);
                c = 0;
                if (tc_assignable(ctx, inner, wanted, &c) && tc_assignable(ctx, rt, wanted, &c))
                    chosen = wanted;
                else
                    tc_trail_rollback(ctx, mk);
            }
        }
        if (!chosen) {
            tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                         "binary operator '?\?' cannot be applied to operands of type '%s' and '%s'",
                         tc_ty_str(ctx, lt), tc_ty_str(ctx, rt));
            return tc_mk_error(ctx);
        }
        /* Propagate widened coalesce type back to a generic LHS call (e.g. `next.map { $0 } ?? base`). */
        const AstExpr *call_lhs = tc_unwrap_parens(lhs_e);
        while (call_lhs && (call_lhs->kind == EXPR_TRY || call_lhs->kind == EXPR_AWAIT))
            call_lhs = tc_unwrap_parens(call_lhs->kind == EXPR_TRY ? call_lhs->as.try_expr.expr : call_lhs->as.unary.inner);
        TcType *lhs_want = rt->kind == TC_TY_OPTIONAL && chosen->kind == TC_TY_OPTIONAL ? chosen : tc_mk_opt(ctx, chosen);
        if (call_lhs && call_lhs->kind == EXPR_CALL && !tc_type_same(ctx, lt, lhs_want)) {
            TcType *retried = tc_try_context(ctx, lhs_e, lhs_want);
            if (retried && retried->kind != TC_TY_ERROR && !tc_type_has_unknown(ctx, retried, 0))
                (void)tc_check_expr(ctx, lhs_e, lhs_want, false);
        }
        return chosen;
    }

    /* Identity ===, !== */
    if (sv_eq_cstr(op, "===") || sv_eq_cstr(op, "!==")) {
        return tc_mk_bool(ctx);
    }

    /* Pattern matching operator ~= */
    if (is_pat_match) {
        TcType *bound = tc_binary_range_bound(ctx, lt);
        if (bound) {
            uint32_t mk = tc_trail_mark(ctx);
            int32_t c = 0;
            if (tc_assignable(ctx, rt, bound, &c) || is_cgfloat_double_pair(bound, rt)) {
                return tc_mk_bool(ctx);
            }
            tc_trail_rollback(ctx, mk);
        }
        {
            TcType *ovr = try_resolve_operator_cands(ctx, op, lhs_e, rhs_e, lt, rt, expected, expr->loc);
            if (ovr) return ovr;
        }
        if (lt->kind == TC_TY_OPTIONAL) {
            uint32_t mk = tc_trail_mark(ctx);
            int32_t c = 0;
            if (tc_assignable(ctx, rt, lt, &c) || tc_assignable(ctx, rt, lt->as.inner, &c)) {
                return tc_mk_bool(ctx);
            }
            tc_trail_rollback(ctx, mk);
        }
        {
            uint32_t mk = tc_trail_mark(ctx);
            int32_t c = 0;
            bool ok = tc_assignable(ctx, rt, lt, &c);
            if (!ok) { tc_trail_rollback(ctx, mk); mk = tc_trail_mark(ctx); c = 0; ok = tc_assignable(ctx, lt, rt, &c); }
            if (ok) {
                TcType *chk = tc_unwrap_alias(ctx, tc_resolve(ctx, lt));
                if (chk->kind == TC_TY_VAR) chk = tc_unwrap_alias(ctx, tc_resolve(ctx, rt));
                if (!tc_type_needs_strict_proto_check(ctx, chk, 0) ||
                    tc_check_type_conforms(ctx, chk, sv_from_cstr("Equatable"), 0)) {
                    return tc_mk_bool(ctx);
                }
            }
            tc_trail_rollback(ctx, mk);
        }
        tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                     "binary operator '~=' cannot be applied to operands of type '%s' and '%s'",
                     tc_ty_str(ctx, lt), tc_ty_str(ctx, rt));
        return tc_mk_error(ctx);
    }

    /* Equality ==, != */
    if (is_eq && tc_metatype_operand(ctx, lt) && tc_metatype_operand(ctx, rt)) return tc_mk_bool(ctx);
    if (is_eq) {
        bool lhs_is_nil = (lhs_e->kind == EXPR_NIL) ||
                          (lt->kind == TC_TY_VAR && ctx->tvars[lt->as.var.id].lit_kind == TC_LIT_NIL);
        bool rhs_is_nil = (rhs_e->kind == EXPR_NIL) ||
                          (rt->kind == TC_TY_VAR && ctx->tvars[rt->as.var.id].lit_kind == TC_LIT_NIL);
        uint32_t mk = tc_trail_mark(ctx);
        int32_t c = 0;
        bool compat = tc_assignable(ctx, lt, rt, &c);
        if (!compat) {
            tc_trail_rollback(ctx, mk);
            mk = tc_trail_mark(ctx);
            c = 0;
            compat = tc_assignable(ctx, rt, lt, &c);
        }
        if (compat) {
            if (!lhs_is_nil && !rhs_is_nil) {
                TcType *chk_ty = tc_unwrap_alias(ctx, tc_resolve(ctx, lt));
                if (chk_ty->kind == TC_TY_VAR) chk_ty = tc_unwrap_alias(ctx, tc_resolve(ctx, rt));
                /* Optional comparison with .none skips Equatable requirement */
                bool rhs_is_none = tc_expr_is_optional_implicit_case(rhs_e) &&
                                   rhs_e->kind == EXPR_IMPLICIT_MEMBER &&
                                   sv_eq_cstr(rhs_e->as.ident.name, "none");
                bool lhs_is_none = tc_expr_is_optional_implicit_case(lhs_e) &&
                                   lhs_e->kind == EXPR_IMPLICIT_MEMBER &&
                                   sv_eq_cstr(lhs_e->as.ident.name, "none");
                if (!lhs_is_none && !rhs_is_none &&
                    (chk_ty->kind == TC_TY_GEN_PARAM
                         ? written_parameter(ctx, chk_ty) && !tc_gen_param_satisfies_proto(ctx, chk_ty, "Equatable")
                         : tc_type_needs_strict_proto_check(ctx, chk_ty, 0) &&
                           !tc_check_type_conforms(ctx, chk_ty, sv_from_cstr("Equatable"), 0) &&
                           !tc_inherits_from_library(ctx, chk_ty, sv_from_cstr("Equatable")))) {
                    /* Allow custom free or static operator == */
                    if (!tc_has_operator_cands(ctx, op, lt, rt)) {
                        tc_trail_rollback(ctx, mk);
                        tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                                     "binary operator '%.*s' cannot be applied to two '%s' operands",
                                     (int)op.len, op.ptr, tc_ty_str(ctx, chk_ty));
                        return tc_mk_error(ctx);
                    }
                }
            }
            return tc_mk_bool(ctx);
        }
        tc_trail_rollback(ctx, mk);
        if ((operand_conforms(ctx, lt, "BinaryInteger") && operand_conforms(ctx, rt, "BinaryInteger")) ||
            (operand_conforms(ctx, lt, "StringProtocol") && operand_conforms(ctx, rt, "StringProtocol")))
            return tc_mk_bool(ctx);
        /* Check user-defined free or static operator function == / != */
        {
            TcType *ovr = try_resolve_operator_cands(ctx, op, lhs_e, rhs_e, lt, rt, expected, expr->loc);
            if (ovr) return ovr;
        }
        tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                     "binary operator '%.*s' cannot be applied to operands of type '%s' and '%s'",
                     (int)op.len, op.ptr, tc_ty_str(ctx, lt), tc_ty_str(ctx, rt));
        return tc_mk_error(ctx);
    }

    /* Comparison <, <=, >, >= and Ranges ..<, ... */
    if (is_cmp || is_range) {
        /* Try concrete comparable types with backtracking */
        TcPrimKind candidates[] = {
            TC_PRIM_INT, TC_PRIM_DOUBLE, TC_PRIM_FLOAT, TC_PRIM_CGFLOAT,
            TC_PRIM_INT64, TC_PRIM_INT32, TC_PRIM_INT16, TC_PRIM_INT8,
            TC_PRIM_UINT, TC_PRIM_UINT64, TC_PRIM_UINT32, TC_PRIM_UINT16, TC_PRIM_UINT8,
            TC_PRIM_STRING, TC_PRIM_CHARACTER
        };
        int32_t best_c = INT32_MAX;
        TcPrimKind best_p = TC_PRIM_INT;
        bool found = false;
        for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
            uint32_t mk = tc_trail_mark(ctx);
            int32_t c = 0;
            TcType *ct = tc_mk_prim(ctx, candidates[i]);
            if (tc_unify(ctx, lt, ct, &c) && tc_unify(ctx, rt, ct, &c)) {
                if (c < best_c) { best_c = c; best_p = candidates[i]; found = true; }
            }
            tc_trail_rollback(ctx, mk);
        }
        if (found) {
            int32_t c = 0;
            TcType *ct = tc_mk_prim(ctx, best_p);
            (void)tc_unify(ctx, lt, ct, &c);
            (void)tc_unify(ctx, rt, ct, &c);
            if (is_cmp) return tc_mk_bool(ctx);
            return binary_range_type(ctx, op, ct);
        }
        /* SE-0307: CGFloat <-> Double cross-comparison & range */
        if (is_cgfloat_double_pair(lt, rt)) {
            if (is_cmp) return tc_mk_bool(ctx);
            TcType *dt = tc_mk_double(ctx);
            return binary_range_type(ctx, op, dt);
        }
        if (is_range && lt->kind == TC_TY_PRIM && rt->kind == TC_TY_PRIM && lt->as.prim == rt->as.prim &&
            lt->as.prim == TC_PRIM_SUBSTRING) return binary_range_type(ctx, op, lt);
        /* Generic parameter conforming to Comparable */
        if (lt->kind == TC_TY_GEN_PARAM && rt->kind == TC_TY_GEN_PARAM &&
            lt->as.gen_param.id == rt->as.gen_param.id &&
            tc_gen_param_satisfies_proto(ctx, lt, "Comparable")) {
            if (is_cmp) return tc_mk_bool(ctx);
            return binary_range_type(ctx, op, lt);
        }
        /* Integers of any two types compare, and so do two kinds of text. */
        if (is_cmp && ((operand_conforms(ctx, lt, "BinaryInteger") && operand_conforms(ctx, rt, "BinaryInteger")) ||
                       (operand_conforms(ctx, lt, "StringProtocol") && operand_conforms(ctx, rt, "StringProtocol"))))
            return tc_mk_bool(ctx);
        /* Allow unifying identical types conforming to Comparable */
        uint32_t mk = tc_trail_mark(ctx);
        int32_t c = 0;
        if (tc_unify(ctx, lt, rt, &c) && tc_resolve(ctx, lt)->kind == TC_TY_NOMINAL) {
            TcType *bt = tc_unwrap_alias(ctx, tc_resolve(ctx, lt));
            if (tc_type_needs_strict_proto_check(ctx, bt, 0) &&
                !tc_check_type_conforms(ctx, bt, sv_from_cstr("Comparable"), 0)) {
                if (!tc_has_operator_cands(ctx, op, lt, rt)) {
                    tc_trail_rollback(ctx, mk);
                    tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                                 "binary operator '%.*s' cannot be applied to two '%s' operands",
                                 (int)op.len, op.ptr, tc_ty_str(ctx, bt));
                    return tc_mk_error(ctx);
                }
            }
            if (is_cmp) return tc_mk_bool(ctx);
            return binary_range_type(ctx, op, bt);
        }
        tc_trail_rollback(ctx, mk);
        if (is_cmp && tuples_compare(ctx, lt, rt, "Comparable")) return tc_mk_bool(ctx);
        tc_trail_rollback(ctx, mk);
        /* Custom free or static operator overloads for <, <=, >, >=, ..<, ... */
        {
            TcType *ovr = try_resolve_operator_cands(ctx, op, lhs_e, rhs_e, lt, rt, expected, expr->loc);
            if (ovr) return ovr;
        }
        tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                     "binary operator '%.*s' cannot be applied to operands of type '%s' and '%s'",
                     (int)op.len, op.ptr, tc_ty_str(ctx, lt), tc_ty_str(ctx, rt));
        return tc_mk_error(ctx);
    }

    /* Shift operators <<, >>, &<<, &>> (Swift allows mixed BinaryInteger widths; result is LHS type) */
    if (is_shift) {
        bool lhs_int = (lt->kind == TC_TY_PRIM && tc_prim_is_int(lt->as.prim)) ||
                       (lt->kind == TC_TY_VAR && ctx->tvars[lt->as.var.id].lit_kind == TC_LIT_INT);
        bool rhs_int = (rt->kind == TC_TY_PRIM && tc_prim_is_int(rt->as.prim)) ||
                       (rt->kind == TC_TY_VAR && ctx->tvars[rt->as.var.id].lit_kind == TC_LIT_INT);
        /* The masking shifts need a fixed width, the others any integer. */
        lhs_int = lhs_int || operand_conforms(ctx, lt, op.ptr[0] == '&' ? "FixedWidthInteger" : "BinaryInteger");
        rhs_int = rhs_int || operand_conforms(ctx, rt, "BinaryInteger");
        if (lhs_int && rhs_int) {
            /* Prefer contextual expected int type if LHS is an int literal */
            if (lt->kind == TC_TY_VAR) {
                if (expected) {
                    TcType *re = tc_unwrap_alias(ctx, tc_resolve(ctx, expected));
                    if (re->kind == TC_TY_PRIM && tc_prim_is_int(re->as.prim)) {
                        int32_t c = 0;
                        (void)tc_unify(ctx, lt, re, &c);
                        return re;
                    }
                    /* No other number can be shifted: Double(1 << 3) converts an Int. */
                    if (re->kind == TC_TY_PRIM || re->kind == TC_TY_VAR) {
                        int32_t c = 0;
                        (void)tc_unify(ctx, lt, tc_mk_int(ctx), &c);
                        return tc_mk_int(ctx);
                    }
                }
                return lt;
            }
            return lt;
        }
        TcType *declared = try_resolve_operator_cands(ctx, op, lhs_e, rhs_e, lt, rt, expected, expr->loc);
        if (declared) return declared;
        if (library_operand(ctx, lt)) return tc_mk_unknown(ctx);
        tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                     "binary operator '%.*s' cannot be applied to operands of type '%s' and '%s'",
                     (int)op.len, op.ptr, tc_ty_str(ctx, lt), tc_ty_str(ctx, rt));
        return tc_mk_error(ctx);
    }

    /* Arithmetic +, -, *, /, %, wrapping &+, &-, &*, &/, &%, bitwise &, |, ^ */
    bool is_add = sv_eq_cstr(op, "+");
    bool is_arith = is_add || sv_eq_cstr(op, "-") || sv_eq_cstr(op, "*") || sv_eq_cstr(op, "/");
    bool is_int_only = sv_eq_cstr(op, "%") || sv_eq_cstr(op, "&") || sv_eq_cstr(op, "|") ||
                       sv_eq_cstr(op, "^") || sv_eq_cstr(op, "&+") || sv_eq_cstr(op, "&-") ||
                       sv_eq_cstr(op, "&*") || sv_eq_cstr(op, "&/") || sv_eq_cstr(op, "&%");

    TcType *moved = is_arith ? moved_pointer(ctx, op, lt, rt) : NULL;
    if (moved) return moved;
    if (is_arith || is_int_only) {
        /* String / Array concatenation for + */
        if (is_add) {
            uint32_t mk = tc_trail_mark(ctx);
            int32_t c = 0;
            if (tc_unify(ctx, lt, tc_mk_string(ctx), &c) && tc_unify(ctx, rt, tc_mk_string(ctx), &c)) {
                return tc_mk_string(ctx);
            }
            tc_trail_rollback(ctx, mk);
            if ((lt->kind == TC_TY_ARRAY || rt->kind == TC_TY_ARRAY) && lt->kind != TC_TY_NOMINAL && rt->kind != TC_TY_NOMINAL) {
                mk = tc_trail_mark(ctx);
                c = 0;
                TcType *elem = tc_mk_tvar(ctx, TC_LIT_NONE, false);
                TcType *arr = tc_mk_array(ctx, elem);
                if (tc_unify(ctx, lt, arr, &c) && tc_unify(ctx, rt, arr, &c)) {
                    return arr;
                }
                tc_trail_rollback(ctx, mk);
                if (holds_boxes(ctx, lt) && rt->kind == TC_TY_ARRAY && tc_assignable(ctx, rt, lt, &c)) return lt;
                tc_trail_rollback(ctx, mk);
                if (holds_boxes(ctx, rt) && lt->kind == TC_TY_ARRAY && tc_assignable(ctx, lt, rt, &c)) return rt;
                tc_trail_rollback(ctx, mk);
            }
            /* Two slices join as two arrays do. */
            if (lt->kind == TC_TY_NOMINAL && rt->kind == TC_TY_NOMINAL && !ctx->opts.sdk_v2 &&
                tc_nominal_is_subtype_of(ctx, tc_get_type_def_for_type(ctx, lt), sv_from_cstr("RangeReplaceableCollection"), 0)) {
                mk = tc_trail_mark(ctx);
                if (tc_unify(ctx, lt, rt, &c)) return lt;
                tc_trail_rollback(ctx, mk);
            }
            TcType *joined = lt->kind == TC_TY_VAR && rt->kind == TC_TY_VAR ? NULL
                : tc_joined_sequences(ctx, tc_literal_default(ctx, lt), tc_literal_default(ctx, rt));
            if (joined && context && takes_elements(ctx, context)) {
                /* The context can ask for the type of the right side. */
                TcType *other = tc_literal_default(ctx, rt);
                if (!tc_type_same(ctx, joined, context) &&
                    (tc_type_same(ctx, other, context) || (sum_has_literal(expr) && tc_joined_sequences(ctx, context, joined))))
                    joined = context;
            }
            if (joined) return joined;
        }

        TcPrimKind int_cands[] = {
            TC_PRIM_INT, TC_PRIM_INT64, TC_PRIM_INT32, TC_PRIM_INT16, TC_PRIM_INT8,
            TC_PRIM_UINT, TC_PRIM_UINT64, TC_PRIM_UINT32, TC_PRIM_UINT16, TC_PRIM_UINT8
        };
        TcPrimKind all_cands[] = {
            TC_PRIM_INT, TC_PRIM_DOUBLE, TC_PRIM_FLOAT, TC_PRIM_CGFLOAT,
            TC_PRIM_INT64, TC_PRIM_INT32, TC_PRIM_INT16, TC_PRIM_INT8,
            TC_PRIM_UINT, TC_PRIM_UINT64, TC_PRIM_UINT32, TC_PRIM_UINT16, TC_PRIM_UINT8
        };
        const TcPrimKind *cands = is_int_only ? int_cands : all_cands;
        size_t ncands = is_int_only ? (sizeof(int_cands) / sizeof(int_cands[0]))
                                    : (sizeof(all_cands) / sizeof(all_cands[0]));

        int32_t best_c = INT32_MAX;
        TcPrimKind best_p = TC_PRIM_INT;
        bool found = false;
        for (size_t i = 0; i < ncands; i++) {
            uint32_t mk = tc_trail_mark(ctx);
            int32_t c = 0;
            TcType *ct = tc_mk_prim(ctx, cands[i]);
            if (tc_unify(ctx, lt, ct, &c) && tc_unify(ctx, rt, ct, &c)) {
                if (expected) {
                    int32_t rc = 0;
                    if (!tc_assignable(ctx, ct, expected, &rc)) {
                        tc_trail_rollback(ctx, mk);
                        continue;
                    }
                    c += rc;
                }
                if (c < best_c) { best_c = c; best_p = cands[i]; found = true; }
            }
            tc_trail_rollback(ctx, mk);
        }
        if (found) {
            int32_t c = 0;
            TcType *ct = tc_mk_prim(ctx, best_p);
            (void)tc_unify(ctx, lt, ct, &c);
            (void)tc_unify(ctx, rt, ct, &c);
            return ct;
        }
        if (is_arith && is_cgfloat_double_pair(lt, rt))
            return mixed_arithmetic_result(ctx, expr, lt, rt, context);
        /* Generic parameters constrained to Numeric / AdditiveArithmetic / BinaryInteger / FloatingPoint */
        if (lt->kind == TC_TY_GEN_PARAM && rt->kind == TC_TY_GEN_PARAM &&
            lt->as.gen_param.id == rt->as.gen_param.id) {
            bool gen_ok = false;
            if (is_int_only) {
                gen_ok = tc_gen_param_satisfies_proto(ctx, lt, "BinaryInteger");
            } else if (sv_eq_cstr(op, "+") || sv_eq_cstr(op, "-")) {
                gen_ok = tc_gen_param_satisfies_proto(ctx, lt, "AdditiveArithmetic") ||
                         tc_gen_param_satisfies_proto(ctx, lt, "Numeric") ||
                         tc_gen_param_satisfies_proto(ctx, lt, "BinaryInteger") ||
                         tc_gen_param_satisfies_proto(ctx, lt, "FloatingPoint");
            } else if (sv_eq_cstr(op, "*")) {
                gen_ok = tc_gen_param_satisfies_proto(ctx, lt, "Numeric") ||
                         tc_gen_param_satisfies_proto(ctx, lt, "BinaryInteger") ||
                         tc_gen_param_satisfies_proto(ctx, lt, "FloatingPoint");
            } else if (sv_eq_cstr(op, "/")) {
                gen_ok = tc_gen_param_satisfies_proto(ctx, lt, "BinaryInteger") ||
                         tc_gen_param_satisfies_proto(ctx, lt, "FloatingPoint");
            }
            if (gen_ok) return lt;
        }
        /* Check user-defined free or static operator overloads for +, -, *, /, %, etc. */
        {
            TcType *ovr = try_resolve_operator_cands(ctx, op, lhs_e, rhs_e, lt, rt, expected, expr->loc);
            if (ovr) return ovr;
        }
        /* The operation is fine by itself. Its use reports that the result
         * is not what the context asks for. */
        for (size_t i = 0; expected && i < ncands; ++i) {
            uint32_t mk = tc_trail_mark(ctx);
            int32_t c = 0;
            TcType *ct = tc_mk_prim(ctx, cands[i]);
            if ((lt->kind == TC_TY_PRIM || rt->kind == TC_TY_PRIM) &&
                tc_unify(ctx, lt, ct, &c) && tc_unify(ctx, rt, ct, &c)) return ct;
            tc_trail_rollback(ctx, mk);
        }
        tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                     "binary operator '%.*s' cannot be applied to operands of type '%s' and '%s'",
                     (int)op.len, op.ptr, tc_ty_str(ctx, lt), tc_ty_str(ctx, rt));
        return tc_mk_error(ctx);
    }

    /* Check user-defined free or static operator function if any */
    {
        TcType *ovr = try_resolve_operator_cands(ctx, op, lhs_e, rhs_e, lt, rt, expected, expr->loc);
        if (ovr) return ovr;
    }

    tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                 "binary operator '%.*s' cannot be applied to operands of type '%s' and '%s'",
                 (int)op.len, op.ptr, tc_ty_str(ctx, lt), tc_ty_str(ctx, rt));
    return tc_mk_error(ctx);
}

bool tc_is_builtin_binary_op_name(StrView op) {
    return sv_eq_cstr(op, "+") || sv_eq_cstr(op, "-") || sv_eq_cstr(op, "*") ||
           sv_eq_cstr(op, "/") || sv_eq_cstr(op, "%") ||
           sv_eq_cstr(op, "&+") || sv_eq_cstr(op, "&-") || sv_eq_cstr(op, "&*") ||
           sv_eq_cstr(op, "&/") || sv_eq_cstr(op, "&%") ||
           sv_eq_cstr(op, "&") || sv_eq_cstr(op, "|") || sv_eq_cstr(op, "^") ||
           sv_eq_cstr(op, "<<") || sv_eq_cstr(op, ">>") ||
           sv_eq_cstr(op, "&<<") || sv_eq_cstr(op, "&>>") ||
           sv_eq_cstr(op, "<") || sv_eq_cstr(op, "<=") ||
           sv_eq_cstr(op, ">") || sv_eq_cstr(op, ">=") ||
           sv_eq_cstr(op, "==") || sv_eq_cstr(op, "!=") ||
           sv_eq_cstr(op, "~=") ||
           sv_eq_cstr(op, "&&") || sv_eq_cstr(op, "||");
}

static bool type_is_open(TcContext *ctx, TcType *fn) {
    for (uint32_t i = 0; i < fn->as.func.param_count; ++i) {
        TcType *t = tc_resolve(ctx, fn->as.func.params[i].type);
        if (t->kind == TC_TY_VAR || tc_type_has_unknown(ctx, t, 0)) return true;
    }
    return false;
}

/* An operator named as a function: the overload that the context asks for. */
static TcType *operator_function(TcContext *ctx, StrView op, TcType *want, const AstExpr *expr) {
    uint32_t arity = want->as.func.param_count;
    if (!arity || arity > 2) return NULL;
    TcType *first = want->as.func.params[0].type, *second = arity == 2 ? want->as.func.params[1].type : NULL;
    TcSpecCand *cands = TC_SCRATCH_N(ctx, TcSpecCand, TC_MAX_OVERLOAD_CANDS);
    uint32_t n = collect_operator_cands(ctx, op, first, second, cands, TC_MAX_OVERLOAD_CANDS);
    uint32_t best = tc_pick_function(ctx, cands, n, false, false, want);
    if (best == TC_NO_INDEX) {
        n = tc_library_operators(ctx, tc_sv_to_cstr(&ctx->arena, op), first, second, cands, TC_MAX_OVERLOAD_CANDS);
        best = tc_pick_function(ctx, cands, n, false, false, want);
    }
    return best == TC_NO_INDEX ? NULL : tc_function_value(ctx, expr, &cands[best], 1, false, want);
}

static TcType *bare_operator(TcContext *ctx, StrView op, TcType *expected, SrcLoc loc);

/* Whether no function converts to the type. */
static bool takes_no_function(const TcContext *ctx, const TcType *type) {
    if (type->kind == TC_TY_NOMINAL)
        return type->as.nominal.type_def_idx < ctx->typedef_count && ctx->typedefs[type->as.nominal.type_def_idx].kind != TC_NOM_PROTOCOL;
    return type->kind == TC_TY_PRIM || type->kind == TC_TY_ARRAY || type->kind == TC_TY_SET || type->kind == TC_TY_DICT ||
           type->kind == TC_TY_TUPLE;
}

TcType *tc_check_bare_operator_ref(TcContext *ctx, const AstExpr *expr, StrView op, TcType *expected) {
    TcType *want = expected ? tc_unwrap_alias(ctx, tc_resolve(ctx, expected)) : NULL;
    if (want && want->kind == TC_TY_OPTIONAL) want = tc_unwrap_alias(ctx, tc_resolve(ctx, want->as.inner));
    if (want && ctx->opts.image && takes_no_function(ctx, want)) {
        tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc, "operator '%.*s' cannot be used with type '%s'", (int)op.len, op.ptr, tc_ty_str(ctx, want));
        return tc_mk_error(ctx);
    }
    if (!want || want->kind != TC_TY_FUNC) {
        TcSpecCand *cands = TC_SCRATCH_N(ctx, TcSpecCand, TC_MAX_OVERLOAD_CANDS);
        uint32_t n = want ? 0 : collect_operator_cands(ctx, op, NULL, NULL, cands, TC_MAX_OVERLOAD_CANDS);
        if (n == 1 && !tc_is_builtin_binary_op_name(op)) return tc_function_value(ctx, expr, cands, n, false, NULL);
        return bare_operator(ctx, op, want, expr->loc);
    }
    if (ctx->body_eq_count) {
        /* `where Element == Int` fixes the operands inside the extension. */
        TcFuncParam *ps = ARENA_ALLOC_N(&ctx->arena, TcFuncParam, want->as.func.param_count);
        for (uint32_t i = 0; i < want->as.func.param_count; ++i) {
            ps[i] = want->as.func.params[i];
            ps[i].type = tc_apply_body_eqs(ctx, ps[i].type);
        }
        want = tc_mk_func(ctx, ps, want->as.func.param_count, tc_apply_body_eqs(ctx, want->as.func.ret),
                          want->as.func.is_throws, want->as.func.is_async);
    }
    if (want->as.func.param_count == 2) {
        /* Both operands are open, as in an unknown list.sorted(by: >): no overload is chosen, or
         * the one for () would be as good as any. */
        TcType *a = tc_resolve(ctx, want->as.func.params[0].type), *b = tc_resolve(ctx, want->as.func.params[1].type);
        if (a->kind == TC_TY_ERROR || b->kind == TC_TY_ERROR) return tc_mk_unknown(ctx);
        if (a->kind == TC_TY_VAR && b->kind == TC_TY_VAR && (open_operand(ctx, a) || open_operand(ctx, b)))
            return tc_mk_unknown(ctx);
    }
    TcType *call = want;
    if (want->as.func.param_count == 1) {
        /* A function of two parameters can take a pair apart. */
        TcType *pair = tc_unwrap_alias(ctx, tc_resolve(ctx, want->as.func.params[0].type));
        if (pair->kind == TC_TY_TUPLE && pair->as.tuple.count == 2) {
            TcFuncParam *ps = ARENA_ALLOC_N(&ctx->arena, TcFuncParam, 2);
            for (uint32_t i = 0; i < 2; ++i) ps[i] = (TcFuncParam){.type = pair->as.tuple.elems[i].type};
            call = tc_mk_func(ctx, ps, 2, want->as.func.ret, want->as.func.is_throws, want->as.func.is_async);
        }
    }
    /* The first overload would fit an unknown operand, and settle the sum
     * in values.reduce(0, +) as an Int. */
    for (uint32_t i = 0; i < call->as.func.param_count; ++i)
        if (tc_type_has_unknown(ctx, call->as.func.params[i].type, 0)) return tc_mk_unknown(ctx);
    uint32_t mark = tc_trail_mark(ctx);
    TcType *fn = ctx->opts.image ? tc_image_operator_value(ctx, expr, op, call) : operator_function(ctx, op, call, expr);
    if (fn) return call == want || ctx->opts.image ? fn : want;
    tc_trail_rollback(ctx, mark);
    if (ctx->opts.image || call->as.func.param_count != 2 || !tc_is_builtin_binary_op_name(op)) {
        if (type_is_open(ctx, call)) return tc_mk_unknown(ctx);
        tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc, "operator '%.*s' cannot be used with type '%s'",
                     (int)op.len, op.ptr, tc_ty_str(ctx, want));
        return tc_mk_error(ctx);
    }
    fn = bare_operator(ctx, op, call, expr->loc);
    tc_record_decl(ctx, expr, tc_named_ref(TC_REF_OPERATOR, op));
    return call == want || fn->kind == TC_TY_ERROR ? fn : want;
}

/* The standard operators on types that the context only partly gives. */
static TcType *bare_operator(TcContext *ctx, StrView op, TcType *expected, SrcLoc loc) {
    TcType *exp = expected ? tc_unwrap_alias(ctx, tc_resolve(ctx, expected)) : NULL;
    if (!exp || exp->kind != TC_TY_FUNC) {
        if (!exp) {
            tc_diag_emit(ctx, TC_DIAG_ERROR, loc,
                         "operator function '%.*s' requires a contextual type",
                         (int)op.len, op.ptr);
            return tc_mk_error(ctx);
        }
        return tc_mk_error(ctx);
    }
    if (exp->as.func.param_count != 2) {
        tc_diag_emit(ctx, TC_DIAG_ERROR, loc,
                     "cannot convert value of type '(T, T) -> R' to expected argument type '%s'",
                     tc_ty_str(ctx, exp));
        return tc_mk_error(ctx);
    }

    TcType *p0 = tc_unwrap_alias(ctx, tc_resolve(ctx, exp->as.func.params[0].type));
    TcType *p1 = tc_unwrap_alias(ctx, tc_resolve(ctx, exp->as.func.params[1].type));
    TcType *ret = tc_unwrap_alias(ctx, tc_resolve(ctx, exp->as.func.ret));

    bool is_logic = sv_eq_cstr(op, "&&") || sv_eq_cstr(op, "||");
    bool is_eq = sv_eq_cstr(op, "==") || sv_eq_cstr(op, "!=");
    bool is_cmp = sv_eq_cstr(op, "<") || sv_eq_cstr(op, "<=") ||
                  sv_eq_cstr(op, ">") || sv_eq_cstr(op, ">=");
    bool is_shift = sv_eq_cstr(op, "<<") || sv_eq_cstr(op, ">>") ||
                    sv_eq_cstr(op, "&<<") || sv_eq_cstr(op, "&>>");
    bool is_int_op = sv_eq_cstr(op, "%") || sv_eq_cstr(op, "&") || sv_eq_cstr(op, "|") ||
                     sv_eq_cstr(op, "^") || sv_eq_cstr(op, "&+") || sv_eq_cstr(op, "&-") ||
                     sv_eq_cstr(op, "&*") || sv_eq_cstr(op, "&/") || sv_eq_cstr(op, "&%");
    bool is_add = sv_eq_cstr(op, "+");

    int32_t c = 0;
    if (is_logic) {
        TcType *b = tc_mk_bool(ctx);
        if (!tc_unify(ctx, p0, b, &c) || !tc_unify(ctx, p1, b, &c) || !tc_unify(ctx, ret, b, &c)) {
            tc_diag_emit(ctx, TC_DIAG_ERROR, loc,
                         "operator '%.*s' cannot be used with type '%s'",
                         (int)op.len, op.ptr, tc_ty_str(ctx, exp));
            return tc_mk_error(ctx);
        }
        return exp;
    }
    if (is_eq) {
        TcType *b = tc_mk_bool(ctx);
        uint32_t mk = tc_trail_mark(ctx);
        if (tc_unify(ctx, p0, p1, &c) && tc_unify(ctx, ret, b, &c)) {
            return exp;
        }
        tc_trail_rollback(ctx, mk);
        TcSpecCand ocs[TC_MAX_OVERLOAD_CANDS];
        uint32_t nf = collect_operator_cands(ctx, op, p0, p1, ocs, TC_MAX_OVERLOAD_CANDS);
        for (uint32_t i = 0; i < nf; i++) {
            if (ocs[i].param_count != 2) continue;
            uint32_t m3 = tc_trail_mark(ctx);
            TcSubst sub = {0};
            sub.self_type = ocs[i].self_type;
            TcType *cp0 = tc_subst(ctx, ocs[i].params[0].type, &sub, 0);
            TcType *cp1 = tc_subst(ctx, ocs[i].params[1].type, &sub, 0);
            TcType *cret = tc_subst(ctx, ocs[i].ret_type ? ocs[i].ret_type : tc_mk_void(ctx), &sub, 0);
            int32_t oc = 0;
            if (tc_assignable(ctx, p0, cp0, &oc) &&
                tc_assignable(ctx, p1, cp1, &oc) &&
                tc_assignable(ctx, cret, ret, &oc)) {
                return exp;
            }
            tc_trail_rollback(ctx, m3);
        }
        tc_diag_emit(ctx, TC_DIAG_ERROR, loc,
                     "operator '%.*s' cannot be used with type '%s'",
                     (int)op.len, op.ptr, tc_ty_str(ctx, exp));
        return tc_mk_error(ctx);
    }
    if (is_cmp) {
        TcType *b = tc_mk_bool(ctx);
        uint32_t mk = tc_trail_mark(ctx);
        TcPrimKind cands[] = {
            TC_PRIM_INT, TC_PRIM_DOUBLE, TC_PRIM_FLOAT, TC_PRIM_CGFLOAT,
            TC_PRIM_INT64, TC_PRIM_INT32, TC_PRIM_UINT, TC_PRIM_STRING, TC_PRIM_CHARACTER
        };
        bool ok = false;
        for (size_t i = 0; i < sizeof(cands) / sizeof(cands[0]); i++) {
            uint32_t m2 = tc_trail_mark(ctx);
            TcType *ct = tc_mk_prim(ctx, cands[i]);
            if (tc_unify(ctx, p0, ct, &c) && tc_unify(ctx, p1, ct, &c) && tc_unify(ctx, ret, b, &c)) {
                ok = true;
                break;
            }
            tc_trail_rollback(ctx, m2);
        }
        if (!ok) {
            tc_trail_rollback(ctx, mk);
            /* Allow Comparable nominal types and custom operator <, <=, >, >= */
            if (tc_unify(ctx, p0, p1, &c) && tc_unify(ctx, ret, b, &c)) {
                TcType *bt = tc_unwrap_alias(ctx, tc_resolve(ctx, p0));
                if (bt->kind == TC_TY_NOMINAL &&
                    (!tc_type_needs_strict_proto_check(ctx, bt, 0) ||
                     tc_check_type_conforms(ctx, bt, sv_from_cstr("Comparable"), 0))) {
                    return exp;
                }
            }
            tc_trail_rollback(ctx, mk);
            TcSpecCand ocs[TC_MAX_OVERLOAD_CANDS];
            uint32_t nf = collect_operator_cands(ctx, op, p0, p1, ocs, TC_MAX_OVERLOAD_CANDS);
            for (uint32_t i = 0; i < nf; i++) {
                if (ocs[i].param_count != 2) continue;
                uint32_t m3 = tc_trail_mark(ctx);
                TcSubst sub = {0};
                sub.self_type = ocs[i].self_type;
                TcType *cp0 = tc_subst(ctx, ocs[i].params[0].type, &sub, 0);
                TcType *cp1 = tc_subst(ctx, ocs[i].params[1].type, &sub, 0);
                TcType *cret = tc_subst(ctx, ocs[i].ret_type ? ocs[i].ret_type : tc_mk_void(ctx), &sub, 0);
                int32_t oc = 0;
                if (tc_assignable(ctx, p0, cp0, &oc) &&
                    tc_assignable(ctx, p1, cp1, &oc) &&
                    tc_assignable(ctx, cret, ret, &oc)) {
                    return exp;
                }
                tc_trail_rollback(ctx, m3);
            }
            tc_diag_emit(ctx, TC_DIAG_ERROR, loc,
                         "operator '%.*s' cannot be used with type '%s'",
                         (int)op.len, op.ptr, tc_ty_str(ctx, exp));
            return tc_mk_error(ctx);
        }
        return exp;
    }
    if (is_shift) {
        bool ok0 = (p0->kind == TC_TY_PRIM && tc_prim_is_int(p0->as.prim)) || p0->kind == TC_TY_VAR;
        bool ok1 = (p1->kind == TC_TY_PRIM && tc_prim_is_int(p1->as.prim)) || p1->kind == TC_TY_VAR;
        if (ok0 && ok1 && tc_unify(ctx, ret, p0, &c)) {
            return exp;
        }
        tc_diag_emit(ctx, TC_DIAG_ERROR, loc,
                     "operator '%.*s' cannot be used with type '%s'",
                     (int)op.len, op.ptr, tc_ty_str(ctx, exp));
        return tc_mk_error(ctx);
    }

    /* Arithmetic / wrapping / bitwise: (T, T) -> T */
    if (is_add) {
        uint32_t mk = tc_trail_mark(ctx);
        TcType *s = tc_mk_string(ctx);
        if (tc_unify(ctx, p0, s, &c) && tc_unify(ctx, p1, s, &c) && tc_unify(ctx, ret, s, &c)) {
            return exp;
        }
        tc_trail_rollback(ctx, mk);
        if (p0->kind == TC_TY_ARRAY || p1->kind == TC_TY_ARRAY || ret->kind == TC_TY_ARRAY) {
            mk = tc_trail_mark(ctx);
            TcType *arr = tc_mk_array(ctx, tc_mk_tvar(ctx, TC_LIT_NONE, false));
            if (tc_unify(ctx, p0, arr, &c) && tc_unify(ctx, p1, arr, &c) && tc_unify(ctx, ret, arr, &c)) {
                return exp;
            }
            tc_trail_rollback(ctx, mk);
        }
    }
    TcPrimKind int_cands[] = {
        TC_PRIM_INT, TC_PRIM_INT64, TC_PRIM_INT32, TC_PRIM_INT16, TC_PRIM_INT8,
        TC_PRIM_UINT, TC_PRIM_UINT64, TC_PRIM_UINT32, TC_PRIM_UINT16, TC_PRIM_UINT8
    };
    TcPrimKind all_cands[] = {
        TC_PRIM_INT, TC_PRIM_DOUBLE, TC_PRIM_FLOAT, TC_PRIM_CGFLOAT,
        TC_PRIM_INT64, TC_PRIM_INT32, TC_PRIM_INT16, TC_PRIM_INT8,
        TC_PRIM_UINT, TC_PRIM_UINT64, TC_PRIM_UINT32, TC_PRIM_UINT16, TC_PRIM_UINT8
    };
    const TcPrimKind *cands = is_int_op ? int_cands : all_cands;
    size_t ncands = is_int_op ? (sizeof(int_cands) / sizeof(int_cands[0]))
                              : (sizeof(all_cands) / sizeof(all_cands[0]));
    for (size_t i = 0; i < ncands; i++) {
        uint32_t mk = tc_trail_mark(ctx);
        TcType *ct = tc_mk_prim(ctx, cands[i]);
        if (tc_unify(ctx, p0, ct, &c) && tc_unify(ctx, p1, ct, &c) && tc_unify(ctx, ret, ct, &c)) {
            return exp;
        }
        tc_trail_rollback(ctx, mk);
    }
    /* Custom free or static operator overloads (e.g. `vecs.reduce(.zero, +)`) */
    {
        TcSpecCand ocs[TC_MAX_OVERLOAD_CANDS];
        uint32_t nf = collect_operator_cands(ctx, op, p0, p1, ocs, TC_MAX_OVERLOAD_CANDS);
        for (uint32_t i = 0; i < nf; i++) {
            if (ocs[i].param_count != 2) continue;
            uint32_t mk = tc_trail_mark(ctx);
            TcSubst sub = {0};
            sub.self_type = ocs[i].self_type;
            for (uint32_t g = 0; g < ocs[i].owner_gen_param_count && g < ocs[i].owner_type_arg_count; g++)
                tc_subst_add(&sub, ocs[i].owner_gen_params[g].id, ocs[i].owner_type_args[g]);
            for (uint32_t g = 0; g < ocs[i].gen_param_count; g++)
                tc_subst_add(&sub, ocs[i].gen_params[g].id, tc_mk_tvar(ctx, TC_LIT_NONE, false));
            TcType *cp0 = tc_subst(ctx, ocs[i].params[0].type, &sub, 0);
            TcType *cp1 = tc_subst(ctx, ocs[i].params[1].type, &sub, 0);
            TcType *cret = tc_subst(ctx, ocs[i].ret_type ? ocs[i].ret_type : tc_mk_void(ctx), &sub, 0);
            int32_t oc = 0;
            if (tc_assignable(ctx, p0, cp0, &oc) &&
                tc_assignable(ctx, p1, cp1, &oc) &&
                tc_assignable(ctx, cret, ret, &oc)) {
                return exp;
            }
            tc_trail_rollback(ctx, mk);
        }
    }
    tc_diag_emit(ctx, TC_DIAG_ERROR, loc,
                 "operator '%.*s' cannot be used with type '%s'",
                 (int)op.len, op.ptr, tc_ty_str(ctx, exp));
    return tc_mk_error(ctx);
}

/* The element an array literal of this nominal type takes, or NULL when the
 * type cannot be written as one. An unrecorded element is unknown. */
TcType *tc_literal_element(TcContext *ctx, TcType *ty, bool dict, TcType **value) {
    uint32_t tid = ty->kind == TC_TY_NOMINAL ? ty->as.nominal.type_def_idx : TC_NO_INDEX;
    if (tid >= ctx->typedef_count || ctx->typedefs[tid].kind == TC_NOM_PROTOCOL) return NULL;
    if (!dict && (tc_extended_conforms(ctx, tid, sv_from_cstr("OptionSet")))) return ty;
    /* The table lists C option sets as enums. No other C enum takes an array. */
    const TcTypeDef *td = &ctx->typedefs[tid];
    if (!dict && td->kind == TC_NOM_ENUM && ctx->opts.sdk_v2 && td->sdk_v2_type_idx != UINT32_MAX && td->is_from_sdk &&
        (ctx->opts.sdk_v2->types[td->sdk_v2_type_idx].flags & SDK_V2_TYPE_FLAG_FROM_C_HEADER)) return ty;
    if (!tc_extended_conforms(ctx, tid, sv_from_cstr(dict ? "ExpressibleByDictionaryLiteral"
                                                       : "ExpressibleByArrayLiteral"))) return NULL;
    if (dict) *value = tc_mk_error(ctx);
    TcMemberDef *ms = TC_SCRATCH_N(ctx, TcMemberDef, TC_MAX_OVERLOAD_CANDS);
    uint32_t n = tc_collect_members_rec(ctx, tid, sv_from_cstr("init"), true, true, ms, TC_MAX_OVERLOAD_CANDS, 0);
    for (uint32_t i = 0; i < n; ++i) {
        if (ms[i].param_count != 1 ||
            !sv_eq_cstr(ms[i].params[0].label, dict ? "dictionaryLiteral" : "arrayLiteral")) continue;
        TcSubst sub = {.self_type = ty};
        tc_bind_type_args(ctx, &sub, ty, tid);
        TcType *elem = tc_resolve(ctx, tc_subst(ctx, ms[i].params[0].type, &sub, 0));
        if (!dict) return elem;
        if (elem->kind != TC_TY_TUPLE || elem->as.tuple.count != 2) break;
        *value = elem->as.tuple.elems[1].type;
        return elem->as.tuple.elems[0].type;
    }
    return tc_mk_error(ctx);
}

/* Default the representative once the full initializer has been solved.
 * A later use of a binding cannot impose a new literal type on it. */
/* The type a literal has when nothing else decides. */
TcType *tc_literal_default(TcContext *ctx, TcType *type) {
    type = tc_unwrap_alias(ctx, tc_resolve(ctx, type));
    if (type->kind != TC_TY_VAR) return type;
    switch (ctx->tvars[type->as.var.id].lit_kind) {
        case TC_LIT_INT: return tc_mk_int(ctx);
        case TC_LIT_FLOAT: return tc_mk_double(ctx);
        case TC_LIT_STRING: return tc_mk_string(ctx);
        default: return type;
    }
}

void tc_default_literal(TcContext *ctx, uint32_t id, SrcLoc loc) {
    for (unsigned n = 0; n < 128 && id < ctx->tvar_count; ++n) {
        TcTypeVar *tv = &ctx->tvars[id];
        if (tv->bound) {
            if (tv->bound->kind != TC_TY_VAR) return;
            id = tv->bound->as.var.id;
            continue;
        }
        TcType *value = NULL;
        switch (tv->lit_kind) {
            case TC_LIT_INT:
                if (tv->has_int_lit && !tc_int_lit_fits_prim(tv->int_lit_abs, tv->int_lit_neg,
                                                             tv->int_lit_overflow, TC_PRIM_INT))
                    tc_diag_emit(ctx, TC_DIAG_ERROR, loc, "integer literal overflows 'Int'");
                else value = tc_mk_int(ctx);
                break;
            case TC_LIT_FLOAT: value = tc_mk_double(ctx); break;
            case TC_LIT_STRING: value = tc_mk_string(ctx); break;
            case TC_LIT_NIL:
                /* Its context is a parameter whose requirements are not known. */
                if (tv->open) break;
                tc_diag_emit(ctx, TC_DIAG_ERROR, loc, "'nil' requires a contextual type");
                break;
            case TC_LIT_EMPTY_ARRAY: case TC_LIT_EMPTY_DICT:
                if (tv->open) break;
                tc_diag_emit(ctx, TC_DIAG_ERROR, loc, "empty collection literal requires an explicit type");
                break;
            default: return;
        }
        tc_trail_push(ctx, id);
        tv->bound = value ? value : tc_mk_error(ctx);
        return;
    }
}

/* A string is looked at after all literals around it. It can hold others, which are added behind it. */
static void finish_strings(TcContext *ctx, uint32_t first) {
    for (uint32_t i = first; i < ctx->deferred_count; i++) {
        const TcDeferredLit lit = ctx->deferred_lits[i];
        if (!lit.string || !lit.scope) continue;
        ctx->cur_file = lit.file;
        struct TcScope *scope = ctx->cur_scope;
        const uint32_t owner = ctx->cur_owner_idx;
        TcType *self = ctx->cur_self_type;
        ctx->cur_scope = lit.scope;
        ctx->cur_owner_idx = lit.owner;
        ctx->cur_self_type = lit.self_type;
        const bool macro = lit.string->kind == EXPR_POUND_EXPR;
        if ((macro ? tc_finish_macro : tc_finish_interpolation)(ctx, lit.string, lit.type)) ctx->deferred_lits[i].scope = NULL;
        ctx->cur_owner_idx = owner;
        ctx->cur_self_type = self;
        ctx->cur_scope = scope;
    }
}

typedef struct {
    const AstDecl *decl;
    uint32_t file;
} TcPrecGroup;

static uint32_t find_prec_group(const TcPrecGroup *groups, uint32_t n, StrView name) {
    for (uint32_t i = 0; i < n; i++) {
        if (sv_eq(groups[i].decl->as.precedence_decl.name.name, name)) return i;
    }
    return UINT32_MAX;
}

static bool prec_reaches(const TcPrecGroup *groups, uint32_t n, uint32_t start, uint32_t target,
                         bool *visited, uint32_t *stack) {
    if (start == target) return true;
    if (start < target) return false;
    memset(visited, 0, n * sizeof(*visited));
    uint32_t top = 0;
    visited[start] = true;
    stack[top++] = start;
    while (top > 0) {
        const AstDecl *d = groups[stack[--top]].decl;
        const uint32_t higher = d->as.precedence_decl.higher_count;
        const uint32_t total = higher + d->as.precedence_decl.lower_count;
        for (uint32_t k = 0; k < total; k++) {
            StrView rel = k < higher ? d->as.precedence_decl.higher_than[k]
                                     : d->as.precedence_decl.lower_than[k - higher];
            uint32_t nxt = find_prec_group(groups, n, rel);
            if (nxt == UINT32_MAX) continue;
            if (nxt == target) return true;
            if (nxt < target || visited[nxt]) continue;
            visited[nxt] = true;
            stack[top++] = nxt;
        }
    }
    return false;
}

static void tc_check_precedence_cycles(TcContext *ctx) {
    if (ctx->silent || !ctx->own_files || !ctx->own_file_count) return;
    if (!ctx->operator_memo)
        ctx->operator_memo = ARENA_ALLOC_N(&ctx->arena, struct TcOperatorMemo, TC_OPERATOR_SLOTS + 1u);
    struct TcOperatorMemo *sentinel = &ctx->operator_memo[TC_OPERATOR_SLOTS];
    if (sentinel->prec_files == ctx->own_files && sentinel->prec_first == ctx->own_files[0] &&
        sentinel->prec_count == ctx->own_file_count) return;
    sentinel->prec_files = ctx->own_files;
    sentinel->prec_first = ctx->own_files[0];
    sentinel->prec_count = ctx->own_file_count;

    uint32_t n = 0;
    for (size_t fi = 0; fi < ctx->own_file_count; fi++) {
        const SourceFile *sf = ctx->own_files[fi];
        if (!sf) continue;
        for (uint32_t i = 0; i < sf->decl_count; i++) {
            if (sf->decls[i] && sf->decls[i]->kind == DECL_PRECEDENCEGROUP) n++;
        }
    }
    if (n == 0) return;

    TcPrecGroup *groups = ARENA_ALLOC_N(&ctx->arena, TcPrecGroup, n);
    bool *visited = ARENA_ALLOC_N(&ctx->arena, bool, n);
    uint32_t *stack = ARENA_ALLOC_N(&ctx->arena, uint32_t, n);
    uint32_t idx = 0;
    for (size_t fi = 0; fi < ctx->own_file_count; fi++) {
        const SourceFile *sf = ctx->own_files[fi];
        if (!sf) continue;
        for (uint32_t i = 0; i < sf->decl_count; i++) {
            if (sf->decls[i] && sf->decls[i]->kind == DECL_PRECEDENCEGROUP) {
                groups[idx].decl = sf->decls[i];
                groups[idx].file = (uint32_t)fi;
                idx++;
            }
        }
    }

    uint32_t saved_file = ctx->cur_file;
    for (uint32_t i = 0; i < n; i++) {
        const AstDecl *d = groups[i].decl;
        if (find_prec_group(groups, n, d->as.precedence_decl.name.name) != i) continue;
        bool reported = false;
        for (uint32_t k = 0; k < d->as.precedence_decl.higher_count; k++) {
            uint32_t nxt = find_prec_group(groups, n, d->as.precedence_decl.higher_than[k]);
            if (nxt != UINT32_MAX && prec_reaches(groups, n, nxt, i, visited, stack)) {
                ctx->cur_file = groups[i].file;
                tc_diag_emit(ctx, TC_DIAG_ERROR, d->loc, "cycle in 'higherThan' relation");
                reported = true;
                break;
            }
        }
        if (reported) continue;
        for (uint32_t k = 0; k < d->as.precedence_decl.lower_count; k++) {
            uint32_t nxt = find_prec_group(groups, n, d->as.precedence_decl.lower_than[k]);
            if (nxt != UINT32_MAX && prec_reaches(groups, n, nxt, i, visited, stack)) {
                ctx->cur_file = groups[i].file;
                tc_diag_emit(ctx, TC_DIAG_ERROR, d->loc, "cycle in 'lowerThan' relation");
                break;
            }
        }
    }
    ctx->cur_file = saved_file;
}

void tc_finish_literals(TcContext *ctx, uint32_t first) {
    uint32_t file = ctx->cur_file;
    if (first == 0) tc_check_precedence_cycles(ctx);
    for (uint32_t i = first; i < ctx->deferred_count; i++) {
        ctx->cur_file = ctx->deferred_lits[i].file;
        TcDeferredLit lit = ctx->deferred_lits[i];
        if (lit.string) continue;
        tc_default_literal(ctx, lit.var_id, lit.loc);
        if (lit.tree) {
            ctx->deferred_lits[i].tree = NULL;
            tc_image_finish_tree(ctx, lit.tree, tc_expr_type(ctx, lit.tree));
        }
    }
    finish_strings(ctx, first);
    ctx->cur_file = file;
}
