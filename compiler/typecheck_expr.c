#define _POSIX_C_SOURCE 200809L

#include <ctype.h>

#include "typecheck_image.h"

/* Expressions. */

static void copy_call_name(char *out, size_t capacity, StrView name) {
    size_t n = name.len < capacity ? name.len : capacity - 1u;
    if (n) memcpy(out, name.ptr, n);
    out[n] = '\0';
}

static TcType *check_chain_base(TcContext *ctx, const AstExpr *expr, TcType *hint);
static TcType *check_if_value(TcContext *ctx, const AstStmt *stmt, TcType *expected);
static TcType *check_switch_value(TcContext *ctx, const AstStmt *s, TcType *expected);

bool tc_expr_has_optional_chain(TcContext *ctx, const AstExpr *e) {
    while (e) {
        /* `Key?.some` names the optional type; nothing is unwrapped. */
        if (e->kind == EXPR_OPTIONAL_CHAIN) return !tc_names_type(ctx, e);
        if (e->kind == EXPR_MEMBER) e = e->as.member.base;
        else if (e->kind == EXPR_CALL || e->kind == EXPR_SUBSCRIPT) e = e->as.call.callee;
        else if (e->kind == EXPR_FORCE_UNWRAP) e = e->as.unary.inner;
        else if (e->kind == EXPR_SPECIALIZE) e = e->as.specialize.base;
        else return false;
    }
    return false;
}

TcType *tc_flatten_opt(TcContext *ctx, TcType *ty) {
    ty = tc_plain_optional(ctx, tc_resolve(ctx, ty));
    if (ty->kind == TC_TY_OPTIONAL) return ty;
    if (ty->kind == TC_TY_ERROR) return ty;
    return tc_mk_opt(ctx, ty);
}

/* The type of the place at the end of a chain. Its value is optional
 * because the chain can fail, but an assignment happens only when it does
 * not, so x?.n = 1 stores an Int and x?.n += 1 adds two of them. */
static TcType *chain_payload(TcContext *ctx, const AstExpr *e, TcType *ty) {
    ty = tc_unwrap_alias(ctx, tc_resolve(ctx, ty));
    if (ty->kind != TC_TY_OPTIONAL) return ty;
    if (e->kind == EXPR_OPTIONAL_CHAIN) return ty->as.inner;
    TcType *place = NULL;
    if (e->kind == EXPR_MEMBER || e->kind == EXPR_SUBSCRIPT || e->kind == EXPR_FORCE_UNWRAP) {
        bool silent = ctx->silent, failed = ctx->spec_had_error;
        uint32_t mark = tc_trail_mark(ctx);
        ctx->silent = true;
        place = check_chain_base(ctx, e, NULL);
        if (place && ctx->opts.image) place = tc_image_written_out(ctx, place);   /* the trial binds what is still open in it */
        tc_trail_rollback(ctx, mark);
        ctx->silent = silent;
        ctx->spec_had_error = failed;
    }
    return place && tc_resolve(ctx, place)->kind != TC_TY_ERROR ? place : ty->as.inner;
}

const AstExpr *tc_leading_implicit_member(const AstExpr *e) {
    while (e) {
        if (e->kind == EXPR_IMPLICIT_MEMBER) return e;
        if (e->kind == EXPR_MEMBER) e = e->as.member.base;
        else if (e->kind == EXPR_CALL || e->kind == EXPR_SUBSCRIPT) e = e->as.call.callee;
        else if (e->kind == EXPR_FORCE_UNWRAP) e = e->as.unary.inner;
        else if (e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1 &&
                 e->as.tuple.elems[0].label.len == 0)
            e = e->as.tuple.elems[0].value;
        else return NULL;
    }
    return NULL;
}

bool tc_expr_starts_with_implicit_member(const AstExpr *e) { return tc_leading_implicit_member(e) != NULL; }

bool tc_expr_is_optional_implicit_case(const AstExpr *e) {
    while (e && e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1 &&
           e->as.tuple.elems[0].label.len == 0) {
        e = e->as.tuple.elems[0].value;
    }
    if (!e) return false;
    if (e->kind == EXPR_IMPLICIT_MEMBER && sv_eq_cstr(e->as.ident.name, "none")) return true;
    if (e->kind == EXPR_CALL && e->as.call.callee &&
        e->as.call.callee->kind == EXPR_IMPLICIT_MEMBER &&
        sv_eq_cstr(e->as.call.callee->as.ident.name, "some")) {
        return true;
    }
    return false;
}

/* A context that exists but whose type is not known. A shorthand member
 * there is unknown too, while one without any context is an error. */
static bool unknown_context(TcContext *ctx, TcType *ty) {
    if (!ty) return false;
    ty = tc_unwrap_alias(ctx, tc_resolve(ctx, ty));
    if (ty->kind == TC_TY_OPTIONAL) ty = tc_unwrap_alias(ctx, tc_resolve(ctx, ty->as.inner));
    if (ty->kind == TC_TY_ERROR) return true;
    if (ty->kind != TC_TY_VAR) return false;
    const TcTypeVar *tv = &ctx->tvars[ty->as.var.id];
    return tv->open && !tv->constraint && tv->lit_kind == TC_LIT_NONE;
}

/* Whether an expression is a literal whose type can follow the surrounding context. */
static bool is_context_literal(const AstExpr *e, unsigned depth) {
    while (e && e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1u && !e->as.tuple.elems[0].label.len)
        e = e->as.tuple.elems[0].value;
    if (!e || depth > 16u) return false;
    if (e->kind == EXPR_ARRAY || e->kind == EXPR_DICT || e->kind == EXPR_STRING || e->kind == EXPR_STRING_INTERP)
        return true;
    return e->kind == EXPR_TERNARY &&
           (is_context_literal(e->as.ternary.then_expr, depth + 1u) ||
            is_context_literal(e->as.ternary.else_expr, depth + 1u));
}

/* Does the value of this expression depend on a shorthand member that
 * takes its base from the context? */
bool tc_awaits_context(const AstExpr *e, unsigned depth) {
    if (!e || depth > 24u) return false;
    if (tc_expr_starts_with_implicit_member(e)) return true;
    switch (e->kind) {
        case EXPR_TUPLE:
            for (uint32_t i = 0; i < e->as.tuple.elem_count; ++i)
                if (tc_awaits_context(e->as.tuple.elems[i].value, depth + 1u)) return true;
            return false;
        case EXPR_KEYPATH:
            return !e->as.keypath.root_type;
        case EXPR_STRING_INTERP:
            /* A type with its own interpolation can say what the segments are. */
            for (uint32_t i = 0; i < e->as.interp.part_count; ++i)
                if (tc_awaits_context(e->as.interp.parts[i], depth + 1u)) return true;
            return false;
        case EXPR_ARRAY:
            for (uint32_t i = 0; i < e->as.array.elem_count; ++i)
                if (tc_awaits_context(e->as.array.elems[i], depth + 1u)) return true;
            return false;
        case EXPR_MEMBER:
            return e->as.member.base &&
                   (e->as.member.base->kind == EXPR_ARRAY || e->as.member.base->kind == EXPR_DICT) &&
                   tc_awaits_context(e->as.member.base, depth + 1u);
        case EXPR_DICT:
            for (uint32_t i = 0; i < e->as.dict.elem_count; ++i)
                if (tc_awaits_context(e->as.dict.elems[i].key, depth + 1u) ||
                    tc_awaits_context(e->as.dict.elems[i].value, depth + 1u)) return true;
            return false;
        case EXPR_PREFIX:
            return tc_awaits_context(e->as.op_expr.rhs, depth + 1u);
        case EXPR_BINARY: {
            StrView op = e->as.op_expr.op;
            if (sv_eq_cstr(op, "==") || sv_eq_cstr(op, "!=") || sv_eq_cstr(op, "&&") ||
                sv_eq_cstr(op, "||")) return false;
            return tc_awaits_context(e->as.op_expr.lhs, depth + 1u) ||
                   tc_awaits_context(e->as.op_expr.rhs, depth + 1u);
        }
        case EXPR_TERNARY:
            return tc_awaits_context(e->as.ternary.then_expr, depth + 1u) ||
                   tc_awaits_context(e->as.ternary.else_expr, depth + 1u);
        case EXPR_TRY:
            return tc_awaits_context(e->as.try_expr.expr, depth + 1u);
        case EXPR_AWAIT:
            return tc_awaits_context(e->as.unary.inner, depth + 1u);
        case EXPR_CALL:
            /* A call such as `x.map { [$0] }` or `x.map { "\($0)" }` can produce whichever literal type its context asks for. */
            if ((e->as.call.trailer_count == 1u && !e->as.call.arg_count) ||
                (!e->as.call.trailer_count && e->as.call.arg_count == 1u)) {
                const AstExpr *f = e->as.call.trailer_count ? e->as.call.trailers[0].closure : e->as.call.args[0].value;
                f = tc_unwrap_parens(f);
                if (f && f->kind == EXPR_CLOSURE && f->as.closure.body_count == 1u) {
                    const AstStmt *s = f->as.closure.body[0];
                    const AstExpr *body = s && (s->kind == STMT_EXPR || s->kind == STMT_RETURN) ? s->as.expr : NULL;
                    if (is_context_literal(body, 0)) return true;
                }
            }
            return false;
        default:
            return false;
    }
}

/* The same for a call whose closure returns such a value. */
bool tc_result_awaits_context(const AstExpr *e) {
    if (tc_awaits_context(e, 0)) return true;
    while (e && e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1) e = e->as.tuple.elems[0].value;
    if (e && e->kind == EXPR_BINARY && sv_eq_cstr(e->as.op_expr.op, "??"))
        return tc_result_awaits_context(e->as.op_expr.lhs) || tc_result_awaits_context(e->as.op_expr.rhs);
    if (!e || e->kind != EXPR_CALL) return false;
    for (uint32_t i = 0; i < e->as.call.arg_count + e->as.call.trailer_count; ++i) {
        const AstExpr *f = i < e->as.call.arg_count ? e->as.call.args[i].value
                                                    : e->as.call.trailers[i - e->as.call.arg_count].closure;
        if (!f || f->kind != EXPR_CLOSURE || f->as.closure.body_count != 1) continue;
        const AstStmt *s = f->as.closure.body[0];
        if (s && (s->kind == STMT_EXPR || s->kind == STMT_RETURN) && tc_awaits_context(s->as.expr, 0))
            return true;
    }
    return false;
}

/* The context to pass on when only an unknown one is left. */
TcType *tc_leftover_context(TcContext *ctx, const AstExpr *e, TcType *context) {
    bool bare = e && (e->kind == EXPR_NIL || (e->kind == EXPR_ARRAY && !e->as.array.elem_count) ||
                      (e->kind == EXPR_DICT && !e->as.dict.elem_count));
    return unknown_context(ctx, context) && (bare || tc_awaits_context(e, 0)) ? tc_mk_error(ctx) : NULL;
}

static bool names_type(TcContext *ctx, const AstExpr *e);
static bool can_be(TcContext *ctx, const AstExpr *literal, TcType *type);

/* Whether the call is right with this type asked of it. Nothing stays of the attempt. */
static bool resolves_as(TcContext *ctx, const char *name, TcSpecCand *cands, uint32_t count, const AstCallArg *args, uint32_t arg_count,
                        const AstTrailingClosure *trailers, uint32_t trailer_count, TcType *expected, SrcLoc loc) {
    const uint32_t mark = tc_trail_mark(ctx), dots = ctx->dot_resolutions, overloads = ctx->overload_resolutions;
    const bool silent = ctx->silent, failed = ctx->spec_had_error;
    const int32_t cost = ctx->spec_cost;
    ctx->silent = true;
    ctx->spec_had_error = false;
    ctx->spec_cost = 0;
    const TcType *made = tc_resolve_overload_call(ctx, name, cands, count, args, arg_count, trailers, trailer_count, expected, loc);
    const bool ok = made && !ctx->spec_had_error;
    tc_trail_rollback(ctx, mark);
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    ctx->spec_cost = cost;
    ctx->dot_resolutions = dots;
    ctx->overload_resolutions = overloads;
    return ok;
}

/* In `.circle.inset(by: 2)` for an open S only the end of the chain becomes the S. A base that can be an S itself is taken
 * before others, but there need not be one. */
static void choose_chain_base(TcContext *ctx, const char *name, TcSpecCand *cands, uint32_t count, const AstCallArg *args, uint32_t arg_count,
                              const AstTrailingClosure *trailers, uint32_t trailer_count, SrcLoc loc) {
    TcOuterCall *outer = ctx->outer_call;
    if (!outer || !outer->param || !outer->chain || outer->any_base) return;
    outer->any_base = count == 1 || !resolves_as(ctx, name, cands, count, args, arg_count, trailers, trailer_count, NULL, loc);
}

/* A property in a constrained extension must satisfy the same owner
 * requirements as a method. Consider all property overloads together. */
static TcType *constrained_property(TcContext *ctx, const TcMemberDef *members, uint32_t count,
                                    TcType *receiver, uint32_t tid, const char *name,
                                    TcType *expected, SrcLoc loc) {
    bool constrained = false;
    for (uint32_t i = 0; i < count; ++i) {
        /* A payload-free case is a value declared on the enum itself. Let the
         * ordinary member lookup take it before trying protocol defaults. */
        if (members[i].kind == TC_MEM_CASE && !members[i].param_count) return NULL;
        const AstWhereClause *wc = members[i].extension_where;
        if ((wc && wc->req_count) || members[i].is_protocol_default) constrained = true;
    }
    if (!constrained) return NULL;
    TcSpecCand *choices = TC_SCRATCH_N(ctx, TcSpecCand, count);
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (members[i].kind == TC_MEM_VAR || members[i].kind == TC_MEM_LET)
            choices[n++] = tc_member_to_cand(ctx, &members[i], receiver, tid, name);
    }
    if (!n) return NULL;
    if (ctx->in_implicit_chain_base) choose_chain_base(ctx, name, choices, n, NULL, 0, NULL, 0, loc);
    return tc_resolve_overload_call(ctx, name, choices, n, NULL, 0, NULL, 0, expected, loc);
}

static bool property_fits_context(TcContext *ctx, TcType *type, TcType *expected);
static TcType *type_alone(TcContext *ctx, const AstExpr *e);

static bool has_dynamic_member_subscript(TcContext *ctx, uint32_t td_idx) {
    TcMemberDef subs[TC_MAX_OVERLOAD_CANDS];
    uint32_t n = tc_collect_members_rec(ctx, td_idx, sv_from_cstr("subscript"), false, true,
                                        subs, TC_MAX_OVERLOAD_CANDS, 0);
    for (uint32_t i = 0; i < n; ++i)
        if (subs[i].kind == TC_MEM_SUBSCRIPT && subs[i].param_count &&
            sv_eq_cstr(subs[i].params[0].label, "dynamicMember"))
            return true;
    return false;
}

static bool all_constrained_properties(const TcMemberDef *members, uint32_t count) {
    uint32_t props = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (members[i].kind != TC_MEM_VAR && members[i].kind != TC_MEM_LET) continue;
        if (!members[i].extension_where || !members[i].extension_where->req_count) return false;
        ++props;
    }
    return props > 0;
}

/* When every matching property comes from a constrained extension on a type with
 * subscript(dynamicMember:), fall back to the subscript if the property's constraints
 * fail or its type does not fit the expected context. */
static TcType *dynamic_for_constrained_property(TcContext *ctx, const AstExpr *expr,
                                                const TcMemberDef *ms, uint32_t nm,
                                                TcType *bty, uint32_t td_idx, const char *nbuf,
                                                TcType *expected, bool wrap_opt) {
    if (td_idx >= ctx->typedef_count || ctx->dynamic_depth > 6u) return NULL;
    if (!all_constrained_properties(ms, nm) || !has_dynamic_member_subscript(ctx, td_idx)) return NULL;
    TcType *want = wrap_opt ? NULL
                   : (expected || !ctx->assigned || ctx->assigned->as.op_expr.lhs != expr
                          ? expected
                          : type_alone(ctx, ctx->assigned->as.op_expr.rhs));
    const uint32_t mark = tc_trail_mark(ctx);
    const uint32_t dots = ctx->dot_resolutions;
    const uint32_t overloads = ctx->overload_resolutions;
    const bool silent = ctx->silent;
    const bool failed = ctx->spec_had_error;
    const int32_t cost = ctx->spec_cost;
    const TcDynamicChoice *const saved_chosen = ctx->dynamic_chosen ? *ctx->dynamic_chosen : NULL;

    ctx->silent = true;
    ctx->spec_had_error = false;
    ctx->spec_cost = 0;
    TcType *prop = constrained_property(ctx, ms, nm, bty, td_idx, nbuf, want, expr->loc);
    const bool prop_ok = prop && !ctx->spec_had_error && tc_resolve(ctx, prop)->kind != TC_TY_ERROR;
    const bool prop_fits = prop_ok && (!want || property_fits_context(ctx, prop, want));
    tc_trail_rollback(ctx, mark);
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    ctx->spec_cost = cost;
    ctx->dot_resolutions = dots;
    ctx->overload_resolutions = overloads;
    if (ctx->dynamic_chosen) *ctx->dynamic_chosen = saved_chosen;
    if (prop_fits) return NULL;

    bool prop_exists = prop_ok;
    if (!prop_ok && want) {
        ctx->silent = true;
        ctx->spec_had_error = false;
        ctx->spec_cost = 0;
        TcType *any_prop = constrained_property(ctx, ms, nm, bty, td_idx, nbuf, NULL, expr->loc);
        prop_exists = any_prop && !ctx->spec_had_error && tc_resolve(ctx, any_prop)->kind != TC_TY_ERROR;
        tc_trail_rollback(ctx, mark);
        ctx->silent = silent;
        ctx->spec_had_error = failed;
        ctx->spec_cost = cost;
        ctx->dot_resolutions = dots;
        ctx->overload_resolutions = overloads;
        if (ctx->dynamic_chosen) *ctx->dynamic_chosen = saved_chosen;
    }

    AstKeyPathComp named = {.kind = KEYPATH_MEMBER, .loc = expr->loc, .name = expr->as.member.member};
    TcIndexSelection probe = {0};
    ctx->silent = true;
    ctx->spec_had_error = false;
    ctx->spec_cost = 0;
    TcType *dyn = tc_dynamic_member(ctx, bty, td_idx, &named, false, false, want, &probe);
    const bool dyn_ok = dyn && !ctx->spec_had_error && tc_resolve(ctx, dyn)->kind != TC_TY_ERROR;
    const bool dyn_fits = dyn_ok && (!prop_exists || !want || property_fits_context(ctx, dyn, want));
    tc_trail_rollback(ctx, mark);
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    ctx->spec_cost = cost;
    ctx->dot_resolutions = dots;
    ctx->overload_resolutions = overloads;
    if (ctx->dynamic_chosen) *ctx->dynamic_chosen = saved_chosen;
    if (!dyn_fits) return NULL;

    TcIndexSelection chosen = {0};
    TcType *value = tc_dynamic_member(ctx, bty, td_idx, &named, false, false, want, &chosen);
    if (!value || tc_resolve(ctx, value)->kind == TC_TY_ERROR) {
        tc_trail_rollback(ctx, mark);
        ctx->dot_resolutions = dots;
        ctx->overload_resolutions = overloads;
        if (ctx->dynamic_chosen) *ctx->dynamic_chosen = saved_chosen;
        return NULL;
    }
    if (chosen.candidate) tc_record_decl(ctx, expr, chosen.candidate->ref);
    tc_keep_dynamic(ctx, expr, expr->as.member.base, chosen.made);
    return value;
}

/* An imported class or enum that a library only extends is listed as a struct
 * without any property. Its own members are not in the table. */
bool tc_sdk_extension_only(TcContext *ctx, const TcTypeDef *td) {
    const SdkSwiftV2 *v2 = ctx->opts.sdk_v2;
    if (!v2 || !td->is_from_sdk || td->kind != TC_NOM_STRUCT || td->sdk_v2_type_idx == TC_NO_INDEX) return false;
    const SdkV2Type *st = &v2->types[td->sdk_v2_type_idx];
    if (st->flags) return false;
    for (uint32_t i = 0; i < st->member_count; ++i) {
        uint32_t kind = v2->members[st->member_start + i].kind;
        if (kind == SDK_V2_MEMBER_VAR || kind == SDK_V2_MEMBER_LET) return false;
    }
    return true;
}

/* A header may declare the superclass of a class here, and the table does
 * not have it. */
bool tc_unread_superclass(TcContext *ctx, uint32_t tid) {
    const StrView *names = ctx->typedefs[tid].inherits;
    uint32_t count = ctx->typedefs[tid].inherit_count;
    if (ctx->typedefs[tid].kind != TC_NOM_CLASS) return false;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t parent = tc_find_typedef_idx(ctx, names[i]);
        if (parent == TC_NO_INDEX) parent = tc_sdk_find_and_register_type(ctx, sv_empty(), names[i]);
        if (parent == TC_NO_INDEX) {
            /* A class of another module of this build may stand below one that is not imported here. */
            if (tc_is_imported(ctx->typedefs[tid].file) || tc_name_may_be_imported(ctx, names[i])) return true;
            continue;
        }
        /* A class inherits from no struct, so what the table takes for one is a class. */
        const TcTypeDef *td = &ctx->typedefs[parent];
        if (!td->ast_decl && (td->kind == TC_NOM_STRUCT ||
                              (td->alias_target && td->alias_target->kind == TC_TY_ERROR))) return true;
    }
    return false;
}

/* A class below one of a library, which can be bridged like that one. */
static bool below_library_class(TcContext *ctx, TcType *ty) {
    ty = tc_unwrap_alias(ctx, tc_resolve(ctx, ty));
    uint32_t tid = tc_get_type_def_for_type(ctx, ty);
    for (unsigned depth = 0; tid < ctx->typedef_count && ctx->typedefs[tid].kind == TC_NOM_CLASS && depth < 16u; ++depth) {
        if (!ctx->typedefs[tid].ast_decl || tc_unread_superclass(ctx, tid)) return true;
        TcType *super = tc_superclass(ctx, tid);
        if (!super) return false;
        tid = tc_get_type_def_for_type(ctx, super);
    }
    return false;
}

/* A failed lookup proves nothing when part of the type is described only
 * by a library that does declare the name somewhere, or by headers. */
static bool member_may_be_imported(TcContext *ctx, uint32_t tid, StrView name, unsigned depth) {
    if (tid >= ctx->typedef_count || depth > 8u) return tc_unread_import(ctx);
    const TcTypeDef *td = &ctx->typedefs[tid];
    /* The image lists every member of every module that it could read. */
    if (ctx->opts.image) {
        if (tc_unread_import(ctx)) return true;
        for (uint32_t steps = 0; tid < ctx->typedef_count && steps < ctx->typedef_count; ++steps) {
            if (ctx->typedefs[tid].kind != TC_NOM_CLASS || !ctx->typedefs[tid].ast_decl) return false;
            if (tc_is_imported(ctx->typedefs[tid].file) && tc_unread_superclass(ctx, tid)) return true;
            TcType *super = tc_superclass(ctx, tid);
            tid = super ? tc_get_type_def_for_type(ctx, super) : TC_NO_INDEX;
        }
        return false;
    }
    /* The library can add to a type of this module only through what it inherits. */
    bool own = td->ast_decl && !td->inherit_count && !td->ast_decl->attrs.count;
    if (!own && tc_sdk_declares_name(ctx, name)) return true;
    /* An unread module can extend any type not declared in this one. */
    if (tc_unread_import(ctx) && !td->ast_decl) return true;
    if (td->sdk_v2_objc_idx != TC_NO_INDEX || td->sdk_v2_is_c_struct || td->only_extended) return true;
    /* The table omits the cases of most library enums. */
    if (td->is_from_sdk && td->kind == TC_NOM_ENUM) return true;
    if (tc_sdk_extension_only(ctx, td)) return true;
    /* Only a dynamic member lookup reaches the parts of a tuple. */
    if (td->is_from_sdk && name.len && isdigit((unsigned char)name.ptr[0])) return true;
    if (!ctx->opts.sdk_v2 && !tc_unread_import(ctx)) return false;
    uint32_t count = td->inherit_count;
    StrView *parents = td->inherits;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t parent = tc_find_typedef_idx(ctx, parents[i]);
        if (parent == TC_NO_INDEX) parent = tc_sdk_find_and_register_type(ctx, sv_empty(), parents[i]);
        if (parent == TC_NO_INDEX || (parent != tid &&
            member_may_be_imported(ctx, parent, name, depth + 1u))) return true;
    }
    return false;
}

TcType *tc_missing_member(TcContext *ctx, SrcLoc loc, const char *kind, TcType *ty,
                          uint32_t tid, StrView name) {
    TcType *known = tc_resolve(ctx, ty);
    uint32_t id = 0;
    /* The bounds of an associated type are not all known here. */
    if (known->kind == TC_TY_GEN_PARAM && tid == TC_NO_INDEX &&
        (!tc_lookup_active_gen(ctx, known->as.gen_param.name, &id) || id != known->as.gen_param.id))
        return tc_mk_unknown(ctx);
    if (known->kind == TC_TY_ERROR || (known->kind == TC_TY_ANY && (known->exist & TC_EXIST_ANY_OBJECT)) ||
        member_may_be_imported(ctx, tid, name, 0))
        return tc_mk_unknown(ctx);
    tc_diag_emit(ctx, TC_DIAG_ERROR, loc, "%s '%s' has no member '%.*s'", kind,
                 tc_ty_str(ctx, ty), (int)name.len, name.ptr);
    return tc_mk_error(ctx);
}

/* The functions among the members found for a name, as one value. */
static TcType *member_function(TcContext *ctx, const AstExpr *expr, const TcMemberDef *ms, uint32_t count,
                               TcType *owner, uint32_t tid, const char *name, TcType *expected) {
    TcSpecCand *cands = TC_SCRATCH_N(ctx, TcSpecCand, count);
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; ++i)
        if (ms[i].kind == TC_MEM_FUNC || ms[i].kind == TC_MEM_INIT || (ms[i].kind == TC_MEM_CASE && ms[i].param_count))
            cands[n++] = tc_member_to_cand(ctx, &ms[i], owner, tid, name);
    return n ? tc_function_value(ctx, expr, cands, n, false, expected) : NULL;
}

/* Whether the members are requirements that a conforming type may leave out. Asked of the protocol such a
 * member has an optional type; a class that has it answers with its own. */
bool tc_optional_requirement(TcContext *ctx, const TcMemberDef *ms, uint32_t count, uint32_t tid) {
    if (!ctx->opts.image || ctx->typedefs[tid].kind != TC_NOM_PROTOCOL) return false;
    for (uint32_t i = 0; i < count; ++i)
        if (!ms[i].ast_decl || !(ms[i].ast_decl->mods & MOD_OPTIONAL) || ms[i].is_protocol_default) return false;
    /* `C & P`: what the class C has by its headers is there. */
    for (uint32_t i = 0, n = 0; count && i < ctx->typedefs[tid].part_count; ++i) {
        const uint32_t part = tc_get_type_def_for_type(ctx, ctx->typedefs[tid].parts[i]);
        const bool of_type = ms[0].is_static;
        if (part == TC_NO_INDEX || ctx->typedefs[part].kind != TC_NOM_CLASS) continue;
        const TcMemberDef *own = tc_all_members(ctx, part, ms[0].name, of_type, !of_type, &n);
        for (uint32_t k = 0; k < n; ++k) if (own[k].ast_decl == ms[0].ast_decl) return false;
    }
    return count != 0;
}

/* x.f() where f may be missing: only x.f?() and x.f!() are calls. */
static bool calls_optional(TcContext *ctx, const AstExpr *expr, const TcMemberDef *ms, uint32_t count, TcType *owner,
                           uint32_t tid, const char *name) {
    if (!count || expr == ctx->asked_member || ms[0].kind != TC_MEM_FUNC || !tc_optional_requirement(ctx, ms, count, tid)) return false;
    TcSpecCand cand = tc_member_to_cand(ctx, &ms[0], owner, tid, name);
    TcType *type = tc_function_value(ctx, expr, &cand, 1, false, NULL);
    tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc, "value of optional type '%s' must be unwrapped to be called",
                 tc_ty_str(ctx, tc_mk_opt(ctx, type)));
    return true;
}

/* Whether `e` in e?(...) or e!(...) names methods that a conforming type may leave out. */
static bool asks_requirement(TcContext *ctx, const AstExpr *e) {
    if (!ctx->opts.image || e->kind != EXPR_MEMBER) return false;
    bool silent = ctx->silent, failed = ctx->spec_had_error;
    int32_t cost = ctx->spec_cost;
    ctx->silent = true;
    TcType *base = tc_unwrap_alias(ctx, tc_resolve(ctx, tc_check_expr(ctx, e->as.member.base, NULL, false)));
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    ctx->spec_cost = cost;
    while (base->kind == TC_TY_OPTIONAL) base = tc_unwrap_alias(ctx, tc_resolve(ctx, base->as.inner));
    bool of_type = base->kind == TC_TY_METATYPE;
    if (of_type) base = tc_unwrap_alias(ctx, tc_resolve(ctx, base->as.inner));
    uint32_t count, tid = tc_get_type_def_for_type(ctx, base);
    if (tid == TC_NO_INDEX || ctx->typedefs[tid].kind != TC_NOM_PROTOCOL) return false;
    const TcMemberDef *ms = tc_all_members(ctx, tid, e->as.member.member.name, of_type, !of_type, &count);
    return count && ms[0].kind == TC_MEM_FUNC && tc_optional_requirement(ctx, ms, count, tid);
}

static bool names_self_type(TcContext *ctx, const TcMemberDef *ms, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        if (tc_image_says_self(ctx, ms[i].rules)) return true;
        for (uint32_t k = 0; ms[i].extension_where && k < ms[i].extension_where->req_count; ++k) {
            const AstGenericReq *r = &ms[i].extension_where->reqs[k];
            if (r->kind == REQ_SAME_TYPE && r->lhs && r->lhs->kind == TYPE_SELF) return true;
        }
    }
    return false;
}

static bool type_has_opaque(const TcType *t) {
    if (!t) return false;
    if (t->opaque) return true;
    if (t->kind == TC_TY_OPTIONAL || t->kind == TC_TY_ARRAY) return type_has_opaque(t->as.inner);
    return false;
}

static bool names_opaque_self_type(TcContext *ctx, const TcMemberDef *ms, uint32_t count) {
    if (!names_self_type(ctx, ms, count)) return false;
    for (uint32_t i = 0; i < count; ++i)
        if (type_has_opaque(ms[i].type) || type_has_opaque(ms[i].ret_type)) return true;
    return false;
}

/* What an expression is without a context, with the usual types of its literals. NULL if it is nothing alone. */
static TcType *type_alone(TcContext *ctx, const AstExpr *e) {
    uint32_t mark = tc_trail_mark(ctx);
    bool silent = ctx->silent, failed = ctx->spec_had_error;
    ctx->silent = true;
    ctx->spec_had_error = false;
    TcType *t = tc_literal_default(ctx, tc_resolve(ctx, tc_check_expr(ctx, e, NULL, false)));
    bool none = ctx->spec_had_error || t->kind == TC_TY_VAR || t->kind == TC_TY_ERROR;
    if (!none && ctx->opts.image) t = tc_image_written_out(ctx, t);
    tc_trail_rollback(ctx, mark);
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    return none ? NULL : t;
}

/* Where S? is asked for and S is still open, the value of a closure or of `x ? .a : .b` has a type of its own, which then
 * becomes the S?: S itself is the context (measured). Only for an argument that is `.a` itself is there none. */
TcType *tc_context_of_value(TcContext *ctx, const AstExpr *e, TcType *expected) {
    if (!ctx->opts.image || !expected || !tc_expr_starts_with_implicit_member(e)) return expected;
    TcType *whole = tc_unwrap_alias(ctx, tc_resolve(ctx, expected));
    TcType *inner = whole->kind == TC_TY_OPTIONAL ? tc_unwrap_alias(ctx, tc_resolve(ctx, whole->as.inner)) : NULL;
    return inner && inner->kind == TC_TY_VAR && ctx->tvars[inner->as.var.id].lit_kind == TC_LIT_NONE ? inner : expected;
}

/* The member of T becomes the T? of the place, and an overload that takes a T is better. */
static TcType *lift(TcContext *ctx, TcType *type) {
    if (ctx->opts.image) ctx->spec_cost += tc_conversion_cost(ctx, TC_CONV_OPTIONAL, 2);
    return tc_mk_opt(ctx, type);
}

static bool any_seen(const TcContext *ctx, const TcMemberDef *ms, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i)
        if (tc_member_is_seen(ctx, &ms[i])) return true;
    return false;
}

/* A static member that extensions give Optional itself comes before those of the type in it. */
static bool optional_has(TcContext *ctx, TcType *optional, StrView name, bool is_called) {
    if (!ctx->opts.image || sv_eq_cstr(name, "init")) return false;
    uint32_t tid = tc_get_type_def_for_type(ctx, optional), count = 0;
    if (tid == TC_NO_INDEX) return false;
    TcMemberDef *ms = tc_all_members(ctx, tid, name, true, false, &count);
    return any_seen(ctx, ms, tc_filter_conditional_refs(ctx, optional, tid, ms, count, is_called));
}

static TcType *type_name_value(TcContext *ctx, const AstExpr *expr, const TcNameRef *ref, TcType *owner);
static TcType *check_construction(TcContext *ctx, const AstExpr *expr, TcType *type, const char *name,
                                  const AstCallArg *args, uint32_t arg_count,
                                  const AstTrailingClosure *trailers, uint32_t trailer_count, TcType *expected);

typedef struct {
    const AstExpr *expr;
    TcType *place;              /* the type that is wanted there */
    const char *name;
    const AstCallArg *args;
    uint32_t arg_count;
    const AstTrailingClosure *trailers;
    uint32_t trailer_count;
    TcType *expected;
} NestedUse;

/* `.Dark.red` and `.Dark(2).color`: the dot can also name a type inside of the one that the place wants. */
static TcType *nested_type_of_place(TcContext *ctx, const NestedUse *u, const TcNameRef *nested, bool is_called) {
    ctx->dot_resolutions++;
    tc_record_implicit_base(ctx, u->expr, u->place);
    TcType *named = type_name_value(ctx, u->expr, nested, u->place);
    if (!is_called || tc_resolve(ctx, named)->kind != TC_TY_METATYPE) return named;
    const bool chain = ctx->in_implicit_chain_base;
    ctx->in_implicit_chain_base = false;
    TcType *made = check_construction(ctx, u->expr, tc_resolve(ctx, named)->as.inner, u->name, u->args, u->arg_count,
                                      u->trailers, u->trailer_count, chain ? NULL : u->expected);
    ctx->in_implicit_chain_base = chain;
    return made;
}

static TcType *check_implicit_member(TcContext *ctx, const AstExpr *expr, TcType *expected,
                                     bool is_called, const AstCallArg *args, uint32_t arg_count,
                                     const AstTrailingClosure *trailers, uint32_t trailer_count) {
    StrView name = expr->as.ident.name;
    char nbuf[128];
    snprintf(nbuf, sizeof(nbuf), ".%.*s", (int)name.len, name.ptr);

    TcType *ctx_ty = expected ? tc_unwrap_alias(ctx, tc_resolve(ctx, expected)) : NULL;
    if (ctx_ty && ctx_ty->kind == TC_TY_VAR && tc_literal_default(ctx, ctx_ty)->kind != TC_TY_VAR) {
        /* (0.5...).contains(.infinity): a literal gives the base its default type. */
        TcType *usual = tc_literal_default(ctx, ctx_ty);
        int32_t cost = 0;
        if (tc_unify(ctx, ctx_ty, usual, &cost)) ctx_ty = usual;
    } else if (ctx_ty && ctx_ty->kind == TC_TY_VAR && unknown_context(ctx, ctx_ty)) {
        StrView protocol = tc_static_home(ctx, name);
        if (protocol.len && (tc_find_typedef_idx(ctx, protocol) != TC_NO_INDEX ||
                             tc_sdk_find_and_register_type(ctx, sv_empty(), protocol) != TC_NO_INDEX)) {
            AstType *bound = ARENA_ALLOC(&ctx->arena, AstType);
            memset(bound, 0, sizeof(*bound));
            bound->kind = TYPE_NAMED;
            bound->as.named.name.name = protocol;
            tc_trail_push(ctx, ctx_ty->as.var.id);
            ctx->tvars[ctx_ty->as.var.id].constraint = bound;
        }
    }
    if (unknown_context(ctx, ctx_ty)) {
        /* Still check the arguments, whose errors are independent. */
        TcType *none = tc_mk_error(ctx);
        for (uint32_t i = 0; i < arg_count; ++i)
            tc_check_loose(ctx, args[i].value);
        for (uint32_t i = 0; i < trailer_count; ++i) tc_check_loose(ctx, trailers[i].closure);
        return ctx_ty->kind == TC_TY_ERROR ? none : tc_mk_unknown(ctx);
    }
    if (!ctx_ty || (ctx_ty->kind == TC_TY_VAR && !ctx->tvars[ctx_ty->as.var.id].constraint)) {
        if (ctx_ty && ctx->tvars[ctx_ty->as.var.id].open) {
            /* The library function that asks for it is known in part. */
            for (uint32_t i = 0; i < arg_count; ++i)
                (void)tc_check_expr(ctx, args[i].value, tc_mk_error(ctx), false);
            return tc_mk_unknown(ctx);
        }
        tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                     "cannot infer contextual base in reference to member '%s'", nbuf);
        return tc_mk_error(ctx);
    }

    TcType *search_ty = ctx_ty;
    bool forced = ctx->forced_member == expr && ctx_ty->kind == TC_TY_OPTIONAL, wrapped_opt = forced;
    if (forced) search_ty = tc_unwrap_alias(ctx, tc_resolve(ctx, ctx_ty->as.inner));

    /* Special: Optional `.none` and `.some(x)` */
    if (search_ty->kind == TC_TY_OPTIONAL) {
        if (sv_eq_cstr(name, "none") && !is_called) {
            tc_record_implicit_base(ctx, expr, search_ty);
            ctx->dot_resolutions++;
            tc_record_decl(ctx, expr, tc_named_ref(TC_REF_CASE, name));
            return search_ty;
        }
        if (sv_eq_cstr(name, "some") && is_called) {
            tc_record_implicit_base(ctx, expr, search_ty);
            TcSpecCand cand;
            memset(&cand, 0, sizeof(cand));
            cand.debug_name = ".some";
            cand.params = tc_alloc_params(ctx, 1);
            cand.params[0] = tc_mk_p(ctx, "_", search_ty->as.inner, false);
            cand.param_count = 1;
            cand.ret_type = search_ty;
            cand.ref = tc_named_ref(TC_REF_CASE, name);
            ctx->dot_resolutions++;
            return tc_resolve_overload_call(ctx, ".some", &cand, 1, args, arg_count,
                                            trailers, trailer_count, forced ? search_ty : expected, expr->loc);
        }
        /* Unwrap Optional to search inner enum/struct static members (e.g. let x: Color? = .red) */
        while (search_ty->kind == TC_TY_OPTIONAL && !optional_has(ctx, search_ty, name, is_called)) {
            search_ty = tc_unwrap_alias(ctx, tc_resolve(ctx, search_ty->as.inner));
            wrapped_opt = true;
        }
        /* f(.red) for f<S: Style>(_: S?): the member is one of the Optional, and nothing says what S is (measured). */
        if (ctx->opts.image && wrapped_opt && search_ty->kind == TC_TY_VAR && ctx->tvars[search_ty->as.var.id].lit_kind == TC_LIT_NONE) {
            tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc, "cannot infer contextual base in reference to member '%s'", nbuf);
            return tc_mk_error(ctx);
        }
    }

    /* When probing an intermediate step of an implicit member chain against a
     * constrained protocol tvar (e.g. `bg(.solid(4).brighter())`), use a fresh
     * tvar with the same bound so we never prematurely lock the caller's tvar. */
    if (ctx->in_implicit_chain_base && search_ty->kind == TC_TY_VAR &&
        ctx->tvars[search_ty->as.var.id].constraint) {
        TcType *fresh = tc_mk_tvar(ctx, TC_LIT_NONE, false);
        ctx->tvars[fresh->as.var.id].constraint = ctx->tvars[search_ty->as.var.id].constraint;
        search_ty = fresh;
    }
    if (ctx->outer_call) {
        ctx->outer_call->member_of = search_ty;
        ctx->outer_call->chain = ctx->in_implicit_chain_base;
        ctx->outer_call->any_base = false;
    }

    uint32_t td_idx = tc_get_type_def_for_type(ctx, search_ty);
    const bool optional_init = !forced && wrapped_opt && is_called && sv_eq_cstr(name, "init") && ctx_ty->kind == TC_TY_OPTIONAL;
    if (td_idx == TC_NO_INDEX && search_ty->kind == TC_TY_ERROR) return tc_mk_error(ctx);

    /* Optional.init can wrap a function or tuple, which has no member table of its own. */
    uint32_t nm = 0;
    TcMemberDef *ms = NULL;
    if (td_idx != TC_NO_INDEX) {
        ms = tc_all_members(ctx, td_idx, name, true, false, &nm);
        nm = tc_filter_conditional_refs(ctx, search_ty, td_idx, ms, nm, is_called);
    }
    TcMemberDef *oms = NULL;
    uint32_t onm = 0, opt_tid = TC_NO_INDEX;
    if (optional_init) {
        opt_tid = tc_get_type_def_for_type(ctx, ctx_ty);
        if (opt_tid != TC_NO_INDEX) {
            oms = tc_all_members(ctx, opt_tid, name, true, false, &onm);
            onm = tc_filter_conditional_refs(ctx, ctx_ty, opt_tid, oms, onm, true);
        }
    }
    if (nm == 0 && onm > 0) {
        TcSpecCand *ocands = TC_SCRATCH_N(ctx, TcSpecCand, onm);
        uint32_t onc = 0;
        for (uint32_t i = 0; i < onm; ++i) {
            if (oms[i].kind != TC_MEM_INIT) continue;
            ocands[onc] = tc_member_to_cand(ctx, &oms[i], ctx_ty, opt_tid, nbuf);
            ocands[onc].ret_type = tc_init_result(ctx, ocands[onc].self_type,
                                                  oms[i].is_failable_init, oms[i].is_forced_init);
            ++onc;
        }
        if (onc) {
            tc_record_implicit_base(ctx, expr, ctx_ty);
            ctx->dot_resolutions++;
            return tc_resolve_overload_call(ctx, nbuf, ocands, onc, args, arg_count,
                                            trailers, trailer_count, expected, expr->loc);
        }
    }
    if (td_idx == TC_NO_INDEX) return tc_missing_member(ctx, expr->loc, "type", ctx_ty, td_idx, name);
    TcNameRef nested;
    if (nm == 0 && search_ty->kind != TC_TY_VAR && tc_lookup_nested_type(ctx, td_idx, name, &nested)) {
        const NestedUse use = {expr, search_ty, nbuf, args, arg_count, trailers, trailer_count, expected};
        return nested_type_of_place(ctx, &use, &nested, is_called);
    }
    if ((search_ty->kind == TC_TY_NOMINAL && ctx->typedefs[td_idx].kind == TC_NOM_PROTOCOL &&
         names_self_type(ctx, ms, nm)) ||
        (search_ty->kind == TC_TY_VAR && ctx->tvars[search_ty->as.var.id].constraint &&
         names_opaque_self_type(ctx, ms, nm))) {
        /* let c: any P = .member, or f(.member) for f(_: some P), where Self == S: the member decides on S. */
        const AstType *bound = NULL;
        if (search_ty->kind == TC_TY_VAR) {
            bound = ctx->tvars[search_ty->as.var.id].constraint;
        } else if (!ctx->typedefs[td_idx].part_count) {
            AstType *named = ARENA_ALLOC(&ctx->arena, AstType);
            named->kind = TYPE_NAMED;
            named->as.named.name.name = ctx->typedefs[td_idx].name;
            bound = named;
        }
        search_ty = tc_mk_tvar(ctx, TC_LIT_NONE, false);
        ctx->tvars[search_ty->as.var.id].constraint = bound;
    }
    if (nm == 0) {
        uint32_t errors = ctx->error_count;
        TcType *none = tc_missing_member(ctx, expr->loc, "type", search_ty, td_idx, name);
        if (ctx->silent || ctx->guessing || ctx->muted || ctx->in_implicit_chain_base || ctx->error_count != errors ||
            search_ty->kind != TC_TY_NOMINAL || ctx->typedefs[td_idx].kind == TC_NOM_PROTOCOL) return none;
        /* The table lacks the member, but it can only give a value of the type asked for. */
        for (uint32_t i = 0; i < arg_count; ++i) tc_check_loose(ctx, args[i].value);
        for (uint32_t i = 0; i < trailer_count; ++i) tc_check_loose(ctx, trailers[i].closure);
        return ctx_ty;
    }

    ctx->dot_resolutions++;
    tc_record_implicit_base(ctx, expr, search_ty);
    /* The table does not say for which Self the library declares the member. */
    if (search_ty->kind == TC_TY_VAR && ms[0].is_from_sdk && !ms[0].ast_decl && ctx->in_implicit_chain_base)
        ctx->tvars[search_ty->as.var.id].open = true;

    if (is_called) {
        TcSpecCand *cands = TC_SCRATCH_N(ctx, TcSpecCand, nm + onm);
        uint32_t nc = 0;
        bool may_fail = false; /* a member of T can give the T? itself */
        for (uint32_t i = 0; i < nm; i++) {
            if (ms[i].kind == TC_MEM_FUNC || ms[i].kind == TC_MEM_INIT ||
                (ms[i].kind == TC_MEM_CASE && ms[i].param_count > 0)) {
                may_fail |= ms[i].is_failable_init || (ms[i].ret_type && ms[i].ret_type->kind == TC_TY_OPTIONAL);
                cands[nc++] = tc_member_to_cand(ctx, &ms[i], search_ty, td_idx, nbuf);
            }
        }
        for (uint32_t i = 0; i < onm; i++) {
            if (oms[i].kind != TC_MEM_INIT) continue;
            cands[nc] = tc_member_to_cand(ctx, &oms[i], ctx_ty, opt_tid, nbuf);
            cands[nc].ret_type = tc_init_result(ctx, cands[nc].self_type,
                                                oms[i].is_failable_init, oms[i].is_forced_init);
            may_fail = true;
            ++nc;
        }
        if (nc == 0) {
            for (uint32_t i = 0; i < nm; i++) {
                if (ms[i].kind != TC_MEM_VAR && ms[i].kind != TC_MEM_LET) continue;
                TcSubst sub;
                tc_receiver_subst(ctx, &sub, search_ty, td_idx, &ms[i]);
                TcType *pt = tc_subst(ctx, ms[i].type, &sub, 0);
                TcDeclRef ref = tc_member_ref(ctx, &ms[i]);
                bool saved_chain = ctx->in_implicit_chain_base;
                ctx->in_implicit_chain_base = false;
                tc_set_expr_type(ctx, expr, pt);
                tc_record_decl(ctx, expr, ref);
                TcType *rt = tc_call_value(ctx, nbuf, ctx->current_expr, pt, ref,
                                           wrapped_opt ? search_ty : expected);
                ctx->in_implicit_chain_base = saved_chain;
                return (wrapped_opt && !forced && !saved_chain) ? lift(ctx, rt) : rt;
            }
            tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                         "member '%s' of type '%s' is not callable", nbuf, tc_ty_str(ctx, search_ty));
            return tc_mk_error(ctx);
        }
        /* Color? = .named("x") can call a function that gives an optional itself. */
        bool gives_optional = wrapped_opt && may_fail;
        for (uint32_t i = 0; wrapped_opt && i < nc; ++i)
            gives_optional |= cands[i].ret_type && tc_resolve(ctx, cands[i].ret_type)->kind == TC_TY_OPTIONAL;
        TcType *call_exp = !wrapped_opt ? expected : gives_optional ? ctx_ty : search_ty;
        bool saved_chain = ctx->in_implicit_chain_base;
        ctx->in_implicit_chain_base = false;
        if (saved_chain) {
            if (call_exp && call_exp->kind == TC_TY_VAR) {
                call_exp = NULL;
            } else if (call_exp && !resolves_as(ctx, nbuf, cands, nc, args, arg_count, trailers, trailer_count, call_exp, expr->loc)) {
                call_exp = NULL;
            }
        }
        if (saved_chain) choose_chain_base(ctx, nbuf, cands, nc, args, arg_count, trailers, trailer_count, expr->loc);
        TcType *rt = tc_resolve_overload_call(ctx, nbuf, cands, nc, args, arg_count,
                                              trailers, trailer_count,
                                              call_exp, expr->loc);
        ctx->in_implicit_chain_base = saved_chain;
        if (onm && opt_tid != TC_NO_INDEX) {
            const TcDeclRef *chosen = ctx->current_expr ? tc_expr_decl(ctx, ctx->current_expr) : NULL;
            if (!chosen) chosen = tc_expr_decl(ctx, expr);
            if (chosen && chosen->owner_type == opt_tid + 1u) {
                tc_record_implicit_base(ctx, expr, ctx_ty);
                return rt;
            }
        }
        if (gives_optional && tc_resolve(ctx, rt)->kind == TC_TY_OPTIONAL) return rt;
        return (wrapped_opt && !forced && !saved_chain) ? lift(ctx, rt) : rt;
    }

    /* Non-call static property / bare enum case. The base of `.circle.inset(by: 2)` has a type of its own. */
    TcType *wanted = wrapped_opt ? search_ty : ctx->in_implicit_chain_base && ctx_ty->kind == TC_TY_VAR ? NULL : expected;
    TcType *property = constrained_property(ctx, ms, nm, search_ty, td_idx, nbuf, wanted, expr->loc);
    if (property) return wrapped_opt && !forced ? lift(ctx, property) : property;
    for (uint32_t i = 0; i < nm; i++) {
        if (ms[i].kind == TC_MEM_VAR || ms[i].kind == TC_MEM_LET ||
            (ms[i].kind == TC_MEM_CASE && ms[i].param_count == 0)) {
            tc_record_decl(ctx, expr, tc_member_ref(ctx, &ms[i]));
            TcSubst sub;
            tc_receiver_subst(ctx, &sub, search_ty, td_idx, &ms[i]);
            TcType *mty = tc_subst(ctx, ms[i].type ? ms[i].type : search_ty, &sub, 0);
            /* A member of T can hold the T? that is asked for. */
            bool lifts = wrapped_opt && !forced && !ctx->in_implicit_chain_base && tc_resolve(ctx, mty)->kind != TC_TY_OPTIONAL;
            return lifts ? lift(ctx, mty) : mty;
        }
    }

    /* A static function or a case with values, named and not called. */
    TcType *fn = member_function(ctx, expr, ms, nm, search_ty, td_idx, nbuf, expected);
    if (fn) return fn;

    tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                 "type '%s' has no static member '%.*s'",
                 tc_ty_str(ctx, search_ty), (int)name.len, name.ptr);
    return tc_mk_error(ctx);
}

/* `Type.method` for a method of instances takes the instance and gives the
 * method bound to it; so does `method` in a static context. NULL when there is no such method. */
static TcType *unapplied_method(TcContext *ctx, const AstExpr *expr, TcType *owner, uint32_t tid, StrView member,
                                const char *name, TcType *expected) {
    TcMemberDef *ms = TC_SCRATCH_N(ctx, TcMemberDef, 16);
    uint32_t count = tc_collect_members_rec(ctx, tid, member, false, true, ms, 16, 0), n = 0;
    if (count && tid < ctx->typedef_count) owner = tc_open_owner(ctx, owner, tid);
    TcSpecCand *cands = TC_SCRATCH_N(ctx, TcSpecCand, 16);
    for (uint32_t i = 0; i < count; ++i)
        if (ms[i].kind == TC_MEM_FUNC) cands[n++] = tc_member_to_cand(ctx, &ms[i], owner, tid, name);
    TcType *fn = n ? tc_function_value(ctx, expr, cands, n, true, expected) : NULL;
    if (!ctx->opts.image || n < 2 || expected || fn->kind != TC_TY_ERROR) return fn;
    /* Whichever is meant, it takes a value of the type first: NSArray.contains(1) is no call. */
    TcFuncParam receiver = {.label = sv_from_cstr("_"), .type = owner};
    for (uint32_t i = 0; i < n; ++i)
        if (cands[i].is_mutating) return fn;
    return tc_mk_func(ctx, &receiver, 1, fn, false, false);
}

/* Filtering and sorting an array preserve its element type. Propagate the
 * outer context through these calls so a preceding transform can resolve
 * an implicit member or tuple element labels. Only infer this for known
 * collection chains: a set may itself be sorted, but the receiver must still
 * be checked as a set. */
static TcType *array_receiver_context(TcContext *ctx, const AstExpr *base,
                                     StrView name, TcType *expected) {
    if (!expected || (!sv_eq_cstr(name, "filter") && !sv_eq_cstr(name, "sorted"))) return NULL;
    TcType *ty = tc_unwrap_alias(ctx, tc_resolve(ctx, expected));
    if (ty->kind == TC_TY_OPTIONAL) ty = tc_unwrap_alias(ctx, tc_resolve(ctx, ty->as.inner));
    if (ty->kind != TC_TY_ARRAY) return NULL;

    bool produces_array = false;
    while (base && base->kind == EXPR_CALL) {
        const AstExpr *member = base->as.call.callee;
        if (!member || member->kind != EXPR_MEMBER) break;
        StrView method = member->as.member.member.name;
        if (sv_eq_cstr(method, "map") || sv_eq_cstr(method, "flatMap") ||
            sv_eq_cstr(method, "compactMap") || sv_eq_cstr(method, "sorted"))
            produces_array = true;
        else if (!sv_eq_cstr(method, "filter"))
            break;
        base = member->as.member.base;
    }
    if (!base) return NULL;
    if (base->kind == EXPR_ARRAY) return ty;
    if (!produces_array) return NULL;
    if (base->kind == EXPR_DICT || base->kind == EXPR_STRING) return ty;
    TcType *source = NULL;
    if (base->kind == EXPR_IDENT) {
        TcSymbol *sym = tc_lookup_var_only(ctx, base->as.ident.name);
        source = sym ? sym->type : NULL;
    } else if (ctx->receiver == base && ctx->receiver_given) {
        source = ctx->receiver_type;
    } else {
        source = tc_try_context(ctx, base, NULL);
    }
    if (!source) return NULL;
    source = tc_unwrap_alias(ctx, tc_resolve(ctx, source));
    if (source->kind == TC_TY_ARRAY || source->kind == TC_TY_SET ||
        source->kind == TC_TY_DICT ||
        (source->kind == TC_TY_PRIM &&
         (source->as.prim == TC_PRIM_STRING || source->as.prim == TC_PRIM_SUBSTRING)))
        return ty;
    return NULL;
}

static TcType *result_receiver_context(TcContext *ctx, const AstExpr *base,
                                       StrView name, TcType *expected) {
    if (!expected || (!sv_eq_cstr(name, "flatMap") && !sv_eq_cstr(name, "map"))) return NULL;
    TcType *ty = tc_unwrap_alias(ctx, tc_resolve(ctx, expected));
    if (ty->kind != TC_TY_NOMINAL || !sv_eq_cstr(ty->as.nominal.name, "Result") ||
        ty->as.nominal.type_arg_count != 2u || !base || base->kind != EXPR_CALL) return NULL;
    const AstExpr *callee = base->as.call.callee;
    if (!callee || callee->kind != EXPR_MEMBER || !sv_eq_cstr(callee->as.member.member.name, "mapError")) return NULL;
    TcType *args[2] = {tc_mk_tvar(ctx, TC_LIT_NONE, false), ty->as.nominal.type_args[1]};
    return tc_mk_nominal(ctx, ty->as.nominal.module, ty->as.nominal.name, args, 2u, ty->as.nominal.type_def_idx);
}

static TcType *resolve_gen_seq_member(TcContext *ctx, TcType *bty, TcType *elem, StrView mname,
                                        const char *nbuf, TcType *expected,
                                        const AstCallArg *args, uint32_t arg_count,
                                        const AstTrailingClosure *trailers, uint32_t trailer_count,
                                        bool wrap_opt, SrcLoc loc) {
    (void)bty;
    uint32_t arr_td = tc_find_typedef_idx(ctx, sv_from_cstr("Array"));
    if (arr_td == TC_NO_INDEX) return NULL;
    TcMemberDef *ams = TC_SCRATCH_N(ctx, TcMemberDef, TC_MAX_OVERLOAD_CANDS);
    uint32_t anm = tc_collect_members_rec(ctx, arr_td, mname, false, true, ams, TC_MAX_OVERLOAD_CANDS, 0);
    if (anm == 0) return NULL;
    TcType *as_arr = tc_mk_array(ctx, elem);
    TcSpecCand *cands = TC_SCRATCH_N(ctx, TcSpecCand, TC_MAX_OVERLOAD_CANDS);
    uint32_t anc = 0;
    for (uint32_t i = 0; i < anm && anc < TC_MAX_OVERLOAD_CANDS; i++) {
        if (ams[i].kind == TC_MEM_FUNC) {
            cands[anc++] = tc_member_to_cand(ctx, &ams[i], as_arr, arr_td, nbuf);
        }
    }
    if (anc == 0) return NULL;
    TcType *rt = tc_resolve_overload_call(ctx, nbuf, cands, anc, args, arg_count,
                                          trailers, trailer_count,
                                          wrap_opt ? NULL : expected, loc);
    return wrap_opt ? tc_flatten_opt(ctx, rt) : rt;
}

/* A type name used as a value is the metatype of that type. Its generic
 * arguments stay open: each use of the metatype chooses its own. */
static TcType *subst_protocol_alias_self(TcContext *ctx, const TcNameRef *ref, TcType *named) {
    if (!ctx->opts.image || !ctx->cur_self_type || !named || ref->alias || ref->tid >= ctx->typedef_count ||
        ctx->typedefs[ref->tid].kind != TC_NOM_TYPEALIAS || !ctx->typedefs[ref->tid].parent)
        return named;
    uint32_t p = ctx->typedefs[ref->tid].parent - 1u;
    TcType *self = tc_resolve(ctx, ctx->cur_self_type);
    if (self->kind == TC_TY_METATYPE) self = tc_resolve(ctx, self->as.inner);
    if (p >= ctx->typedef_count || ctx->typedefs[p].kind != TC_NOM_PROTOCOL ||
        self->kind != TC_TY_NOMINAL || self->as.nominal.type_def_idx >= ctx->typedef_count ||
        ctx->typedefs[self->as.nominal.type_def_idx].kind == TC_NOM_PROTOCOL)
        return named;
    TcSubst sub = {.self_type = self};
    TcType *pself = tc_image_self(ctx, p);
    if (pself && pself->kind == TC_TY_GEN_PARAM) tc_subst_add(&sub, pself->as.gen_param.id, self);
    for (uint32_t i = 0; named->kind == TC_TY_NOMINAL && i < named->as.nominal.type_arg_count; ++i) {
        TcType *a = tc_resolve(ctx, named->as.nominal.type_args[i]);
        if (a->kind == TC_TY_GEN_PARAM && sv_eq_cstr(a->as.gen_param.name, "Self"))
            tc_subst_add(&sub, a->as.gen_param.id, self);
    }
    return tc_subst(ctx, named, &sub, 0);
}

static TcType *type_name_value(TcContext *ctx, const AstExpr *expr, const TcNameRef *ref, TcType *owner) {
    tc_record_decl(ctx, expr, tc_name_ref(ctx, ref));
    const bool qualified = owner != NULL;
    if (!ref->alias && !owner) owner = tc_inherited_owner(ctx, ref->tid);
    if (ref->alias || owner || tc_alias_target(ctx, ref->tid)) {
        bool missing = false, open = ctx->open_type_args;
        ctx->open_type_args = true;
        TcType *named = tc_named_type(ctx, ref, owner, NULL, 0, &missing);
        ctx->open_type_args = open;
        named = subst_protocol_alias_self(ctx, ref, named);
        if (qualified && !ref->alias && ref->tid < ctx->typedef_count &&
            !tc_alias_target(ctx, ref->tid) && ctx->typedefs[ref->tid].kind != TC_NOM_PROTOCOL) {
            const TcTypeDef *td = &ctx->typedefs[ref->tid];
            uint32_t outer = td->ast_decl || td->image_id ? td->outer_gens : td->outer_name_len ? td->gen_param_count : 0;
            if (outer < td->gen_param_count) {
                TcTypeArgs args;
                TcSubst fresh = {0};
                tc_extract_type_args(ctx, named, &args);
                for (uint32_t i = outer; i < args.count && i < td->gen_param_count; ++i) {
                    TcType *arg = tc_resolve(ctx, args.items[i]);
                    if (arg->kind == TC_TY_GEN_PARAM && arg->as.gen_param.id == td->gen_params[i].id)
                        tc_subst_add(&fresh, td->gen_params[i].id, tc_mk_tvar(ctx, TC_LIT_NONE, false));
                }
                if (fresh.count) named = tc_subst(ctx, named, &fresh, 0);
            }
        }
        return tc_mk_meta_of(ctx, named);
    }
    return tc_mk_meta_of(ctx, tc_build_owner_self_type(ctx, &ctx->typedefs[ref->tid], ref->tid));
}

/* A closer value shadows a typealias, but an inner type can hide the value in turn. */
static bool alias_shadowed(TcContext *ctx, StrView name) {
    for (const TcScope *sc = ctx->cur_scope; sc; sc = sc->parent)
        for (const TcSymbol *sym = tc_first_symbol_named(ctx, sc, name); sym; sym = tc_next_symbol_named(ctx, sc, sym)) {
            if (sym->kind == TC_SYM_TYPE) return false;
            if (sym->kind == TC_SYM_VAR && (sc->parent || (!tc_hidden_symbol(ctx, sym) && !tc_is_not_imported(ctx, sym)))) return true;
        }
    return false;
}

/* `Same<Int>` for `typealias Same<T> = Pair<T, T>`, and `Outer<Int>.Same<Bool>` for one in a type. */
static TcType *specialized_alias(TcContext *ctx, const AstExpr *expr) {
    const AstExpr *base = expr->as.specialize.base;
    TcNameRef ref;
    TcType *owner = NULL;
    if (base->kind == EXPR_MEMBER && tc_names_type(ctx, base->as.member.base)) {
        owner = tc_metatype_instance(ctx, base->as.member.base);
        uint32_t in = owner ? tc_get_type_def_for_type(ctx, owner) : TC_NO_INDEX;
        if (in >= ctx->typedef_count || !tc_lookup_nested_type(ctx, in, base->as.member.member.name, &ref)) return NULL;
    } else if (base->kind != EXPR_IDENT || !tc_lookup_type_owner(ctx, base->as.ident.name, &ref, &owner)) {
        return NULL;
    }
    uint32_t count = expr->as.specialize.type_arg_count;
    if (ref.alias || ref.tid >= ctx->typedef_count || ctx->typedefs[ref.tid].kind != TC_NOM_TYPEALIAS ||
        ctx->typedefs[ref.tid].gen_param_count != count + (owner ? ctx->typedefs[ref.tid].outer_gens : 0)) return NULL;
    if (base->kind == EXPR_IDENT && alias_shadowed(ctx, base->as.ident.name)) return NULL;
    TcType **args = ARENA_ALLOC_N(&ctx->arena, TcType *, count);
    for (uint32_t i = 0; i < count; ++i) args[i] = tc_resolve_open_type(ctx, expr->as.specialize.type_args[i]);
    bool missing;
    TcType *named = tc_named_type(ctx, &ref, owner, args, count, &missing);
    if (missing || !named) return NULL;
    named = subst_protocol_alias_self(ctx, &ref, named);
    tc_record_decl(ctx, base, tc_name_ref(ctx, &ref));
    tc_set_expr_type(ctx, base, tc_mk_meta(ctx, named));
    return tc_mk_meta(ctx, named);
}

/* In `Tree.empty` nothing says yet which Tree. The arguments that the name
 * leaves out are open, except inside the type, where they are its own. */
TcType *tc_open_owner(TcContext *ctx, TcType *owner, uint32_t tid) {
    const TcTypeDef *td = &ctx->typedefs[tid];
    TcTypeArgs args;
    TcSubst fresh = {0};
    if (!td->gen_param_count) return owner;
    tc_extract_type_args(ctx, owner, &args);
    for (uint32_t i = 0; i < args.count && i < td->gen_param_count; ++i) {
        uint32_t id = td->gen_params[i].id;
        TcType *arg = tc_resolve(ctx, args.items[i]);
        if (arg->kind != TC_TY_GEN_PARAM || arg->as.gen_param.id != id || tc_gen_is_active(ctx, id)) continue;
        TcType *var = tc_mk_tvar(ctx, TC_LIT_NONE, false);
        ctx->tvars[var->as.var.id].open = td->is_from_sdk;
        tc_subst_add(&fresh, id, var);
    }
    return fresh.count ? tc_subst(ctx, owner, &fresh, 0) : owner;
}

/* A static property or plain case read on one specialization of its type. */
static TcType *static_member_type(TcContext *ctx, const TcMemberDef *m, TcType *owner, uint32_t tid) {
    owner = tc_open_owner(ctx, owner, tid);
    if (!m->type) return owner;
    TcSubst sub;
    tc_receiver_subst(ctx, &sub, owner, tid, m);
    return tc_subst(ctx, m->type, &sub, 0);
}

/* The type whose members a bare name can mean. */
static uint32_t implicit_owner(TcContext *ctx) {
    TcType *self = ctx->opts.image && ctx->cur_self_type ? tc_resolve(ctx, ctx->cur_self_type) : NULL;
    if (self && self->kind == TC_TY_METATYPE) self = tc_resolve(ctx, self->as.inner);
    uint32_t def = self ? tc_image_self_def(ctx, self) : TC_NO_INDEX;
    return def != TC_NO_INDEX ? def : ctx->cur_owner_idx;
}

/* A distributed call on an isolated self already has a local instance. Select by declaration
 * identity so a parameter or nested function of the same name still shadows the member, and
 * an unrelated instance of the same actor type still takes the distributed entry. */
static void local_actor_entries(TcContext *ctx, uint32_t tid, TcMemberDef *members, uint32_t count) {
    if (!ctx->words.local_actor || tid != ctx->cur_owner_idx) return;
    for (uint32_t i = 0; i < count; i++) {
        const AstDecl *d = members[i].ast_decl;
        if (!d || d->kind != DECL_FUNC || !d->as.func_decl.distributed_body) continue;
        const AstDecl *body = d->as.func_decl.distributed_body;
        uint32_t n;
        TcMemberDef *locals = tc_all_members(ctx, tid, body->as.func_decl.name.name, false, true, &n);
        for (uint32_t j = 0; j < n; j++) {
            if (locals[j].ast_decl != body) continue;
            /* The lookup spelling still names a direct call. Only its selected declaration changes. */
            const StrView spelling = members[i].name;
            members[i] = locals[j];
            members[i].name = spelling;
            break;
        }
    }
}

/* True when `type` fits `expected` without leaving any bindings behind. */
static bool property_fits_context(TcContext *ctx, TcType *type, TcType *expected) {
    if (!expected) return true;
    uint32_t mark = tc_trail_mark(ctx);
    int32_t cost = 0;
    bool fits = tc_assignable(ctx, type, expected, &cost);
    if (!fits && tc_is_pointer_parameter(ctx, expected))
        fits = tc_pointer_argument(ctx, type, expected, false, false, false, &cost);
    tc_trail_rollback(ctx, mark);
    return fits;
}

static bool has_member_func(const TcMemberDef *ms, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i)
        if (ms[i].kind == TC_MEM_FUNC) return true;
    return false;
}

/* True when `expected` is a function type (possibly wrapped in Optionals).
 * Matches `tc_function_value`, which only uses a function context to pick an overload. */
static bool expects_function_type(TcContext *ctx, TcType *expected) {
    if (!expected) return false;
    TcType *want = tc_unwrap_alias(ctx, tc_resolve(ctx, expected));
    while (want && want->kind == TC_TY_OPTIONAL)
        want = tc_unwrap_alias(ctx, tc_resolve(ctx, want->as.inner));
    return want && want->kind == TC_TY_FUNC;
}

static bool prefer_member_func(TcContext *ctx, const TcMemberDef *ms, uint32_t count,
                               TcType *prop_type, TcType *expected) {
    return expects_function_type(ctx, expected) && has_member_func(ms, count) &&
           !property_fits_context(ctx, prop_type, expected);
}

/* `count` for self.count: chosen and typed as the member of self that it is. */
static TcType *bare_property(TcContext *ctx, const AstExpr *expr, const TcMemberDef *ms, uint32_t count, TcType *expected) {
    TcType *self = ctx->cur_self_type;
    if (self->kind == TC_TY_METATYPE) self = self->as.inner;
    uint32_t tid = implicit_owner(ctx);
    const char *name = tc_sv_to_cstr(&ctx->arena, expr->as.ident.name);
    const bool may_lack = tc_optional_requirement(ctx, ms, count, tid);
    TcType *chosen = constrained_property(ctx, ms, count, self, tid, name, may_lack ? NULL : expected, expr->loc);
    if (chosen) return may_lack ? tc_mk_opt(ctx, chosen) : chosen;
    for (uint32_t i = 0; i < count; ++i) {
        if (ms[i].kind != TC_MEM_VAR && ms[i].kind != TC_MEM_LET) continue;
        TcType *pt = static_member_type(ctx, &ms[i], self, tid);
        if (may_lack) pt = tc_mk_opt(ctx, pt);
        if (prefer_member_func(ctx, ms, count, pt, expected)) return NULL;
        tc_record_decl(ctx, expr, tc_member_ref(ctx, &ms[i]));
        return pt;
    }
    return NULL;
}

static bool takes_scalar_literal(TcContext *ctx, TcType *type, const AstExpr *val) {
    static const char *const whole[] = {"ExpressibleByIntegerLiteral", NULL};
    static const char *const real[] = {"ExpressibleByFloatLiteral", NULL};
    static const char *const truth[] = {"ExpressibleByBooleanLiteral", NULL};
    const char *const *protocols = NULL;
    switch (val->kind) {
        case EXPR_STRING: {
            TcTypeVar text = {0};
            text_measure(&ctx->arena, val->as.lit, &text.one_scalar, &text.one_cluster);
            protocols = tc_text_protocols(&text);
            break;
        }
        case EXPR_INT: protocols = whole; break;
        case EXPR_FLOAT: protocols = real; break;
        case EXPR_BOOL: protocols = truth; break;
        default: return false;
    }
    for (; *protocols; ++protocols)
        if (tc_check_type_conforms(ctx, type, sv_from_cstr(*protocols), 0)) return true;
    return false;
}

/* T(literal) is the literal itself, read as a T, when T can be written that
 * way. It never goes through an initializer that can fail. */
static TcType *literal_construction(TcContext *ctx, TcType *type, const AstCallArg *args, uint32_t arg_count,
                                    uint32_t trailer_count) {
    if (arg_count != 1u || trailer_count || args[0].label.len ||
        (type->kind != TC_TY_NOMINAL && !(ctx->opts.image && type->kind == TC_TY_PRIM))) return NULL;
    const AstExpr *val = tc_unwrap_parens(args[0].value);
    if (val->kind == EXPR_PREFIX && sv_eq_cstr(val->as.op_expr.op, "-")) {
        const AstExpr *num = val->as.op_expr.lhs ? val->as.op_expr.lhs : val->as.op_expr.rhs;
        if (num && (num->kind == EXPR_INT || num->kind == EXPR_FLOAT)) val = num;
    }
    if (val->kind == EXPR_STRING_INTERP) {
        if (!ctx->opts.interpolate || !tc_takes_interpolation(ctx, type)) return NULL;
        type = tc_check_interpolation(ctx, args[0].value, type);
    } else if (!takes_scalar_literal(ctx, type, val)) return NULL;
    tc_set_expr_type(ctx, args[0].value, type);
    return type;
}

/* A standard value type or a type of this module, never one with a bridge. */
static bool own_value_type(TcContext *ctx, TcType *ty) {
    ty = tc_unwrap_alias(ctx, tc_resolve(ctx, ty));
    if (ty->kind == TC_TY_PRIM) return true;
    return ty->kind == TC_TY_NOMINAL && ty->as.nominal.type_def_idx < ctx->typedef_count &&
           ctx->typedefs[ty->as.nominal.type_def_idx].ast_decl != NULL && !ty->as.nominal.type_arg_count;
}

/* Of the types declared here only errors become objects of a header's class. */
static bool never_bridges(TcContext *ctx, TcType *value, TcType *target) {
    value = tc_unwrap_alias(ctx, tc_resolve(ctx, value));
    target = tc_unwrap_alias(ctx, tc_resolve(ctx, target));
    if (value->kind != TC_TY_NOMINAL || target->kind != TC_TY_NOMINAL ||
        target->as.nominal.type_def_idx >= ctx->typedef_count) return false;
    const TcTypeDef *from = &ctx->typedefs[value->as.nominal.type_def_idx], *to = &ctx->typedefs[target->as.nominal.type_def_idx];
    return (from->kind == TC_NOM_STRUCT || from->kind == TC_NOM_ENUM) && to->kind == TC_NOM_CLASS &&
           sv_eq_cstr(to->name, "NSError") && !tc_check_type_conforms(ctx, value, sv_from_cstr("Error"), 0);
}

/* The initializers that a call can mean. Library types can have more of them
 * than there is room for, so those that lack a label of the call stay out. */
static TcMemberDef *collect_inits(TcContext *ctx, uint32_t tid, const AstCallArg *args, uint32_t arg_count, uint32_t *count) {
    ctx->init_args = args;
    ctx->init_arg_count = arg_count;
    TcMemberDef *all = tc_all_members(ctx, tid, sv_from_cstr("init"), true, true, count);
    ctx->init_args = NULL;
    ctx->init_arg_count = 0;
    return *count ? all : tc_all_members(ctx, tid, sv_from_cstr("init"), true, true, count);
}

/* T(...) where T is a value of metatype `type`. */
static TcType *check_construction(TcContext *ctx, const AstExpr *expr, TcType *type, const char *name,
                                  const AstCallArg *args, uint32_t arg_count,
                                  const AstTrailingClosure *trailers, uint32_t trailer_count,
                                  TcType *expected) {
    type = tc_unwrap_alias(ctx, tc_resolve(ctx, type));
    if (ctx->opts.image && ctx->body_eq_count && type->kind == TC_TY_GEN_PARAM)
        type = tc_unwrap_alias(ctx, tc_body_type(ctx, type));
    if (type->kind == TC_TY_TUPLE && !trailer_count) {
        if (arg_count == type->as.tuple.count) {
            for (uint32_t i = 0; i < arg_count; ++i) {
                const TcTupleElem *el = &type->as.tuple.elems[i];
                if (args[i].label.len && !sv_eq(args[i].label, el->label)) {
                    tc_diag_emit(ctx, TC_DIAG_ERROR, args[i].value->loc,
                                 "incorrect argument label in call (have '%.*s:', expected '%.*s:')",
                                 (int)args[i].label.len, args[i].label.ptr, (int)el->label.len, el->label.ptr);
                    return tc_mk_error(ctx);
                }
                TcType *at = tc_check_expr(ctx, args[i].value, el->type, false);
                int32_t cost = 0;
                if (!tc_assignable(ctx, at, el->type, &cost)) {
                    tc_diag_emit(ctx, TC_DIAG_ERROR, args[i].value->loc,
                                 "cannot convert value of type '%s' to expected argument type '%s'",
                                 tc_ty_str(ctx, at), tc_ty_str(ctx, el->type));
                    return tc_mk_error(ctx);
                }
            }
            return type;
        }
        if (arg_count == 1u && !args[0].label.len) {
            TcType *at = tc_check_expr(ctx, args[0].value, type, false);
            int32_t cost = 0;
            if (tc_assignable(ctx, at, type, &cost)) return type;
            tc_diag_emit(ctx, TC_DIAG_ERROR, args[0].value->loc,
                         "cannot convert value of type '%s' to expected argument type '%s'",
                         tc_ty_str(ctx, at), tc_ty_str(ctx, type));
            return tc_mk_error(ctx);
        }
    }
    uint32_t tid = tc_get_type_def_for_type(ctx, type);
    if (tid == TC_NO_INDEX) return type->kind == TC_TY_ERROR ? type : tc_mk_unknown(ctx);
    TcType *literal = literal_construction(ctx, type, args, arg_count, trailer_count);
    if (literal) return literal;
    uint32_t nm, nc = 0;
    TcMemberDef *ms = collect_inits(ctx, tid, args, arg_count, &nm);
    TcSpecCand *cands = TC_SCRATCH_N(ctx, TcSpecCand, nm);
    for (uint32_t i = 0; i < nm; ++i) {
        if (ms[i].kind != TC_MEM_INIT) continue;
        cands[nc] = tc_member_to_cand(ctx, &ms[i], type, tid, name);
        cands[nc].ret_type = tc_init_result(ctx, cands[nc].self_type, ms[i].is_failable_init, ms[i].is_forced_init);
        ++nc;
    }
    if (!nc) return tc_missing_member(ctx, expr->loc, "type", type, tid, sv_from_cstr("init"));
    const AstExpr *call = ctx->current_expr;
    if (trailer_count && call && call->kind == EXPR_CALL && call->as.call.trailers == trailers) {
        TcType *result = tc_call_made_value(ctx, call, type, cands, nc, expected);
        if (result) return result;
    }
    return tc_resolve_overload_call(ctx, name, cands, nc, args, arg_count, trailers, trailer_count,
                                    expected, expr->loc);
}

/* A list of at least TC_MAX_OVERLOAD_CANDS, or a longer copy of it when that is too short. */
static TcSpecCand *with_room(TcContext *ctx, TcSpecCand *cands, uint32_t count, uint32_t more) {
    if (count + more <= TC_MAX_OVERLOAD_CANDS) return cands;
    TcSpecCand *longer = TC_SCRATCH_N(ctx, TcSpecCand, count + more);
    memcpy(longer, cands, count * sizeof(*cands));
    return longer;
}

/* Adds the initializers of the other types that `name` can mean here. */
static TcSpecCand *with_rivals(TcContext *ctx, StrView name, const char *text, uint32_t tid, const AstCallArg *args,
                               uint32_t arg_count, TcSpecCand *cands, uint32_t *count) {
    uint32_t *rivals = NULL, rival_count = tc_rival_types(ctx, name, tid, &rivals);
    for (uint32_t r = 0; r < rival_count; ++r) {
        if (ctx->typedefs[rivals[r]].kind == TC_NOM_PROTOCOL || tc_alias_target(ctx, rivals[r])) continue;
        uint32_t found;
        TcMemberDef *inits = collect_inits(ctx, rivals[r], args, arg_count, &found);
        cands = with_room(ctx, cands, *count, found);
        const uint32_t params = ctx->typedefs[rivals[r]].gen_param_count;
        TcType **fresh = params ? ARENA_ALLOC_N(&ctx->arena, TcType *, params) : NULL;
        for (uint32_t g = 0; g < params; ++g) fresh[g] = tc_mk_tvar(ctx, TC_LIT_NONE, false);
        const TcTypeDef *td = &ctx->typedefs[rivals[r]];
        TcType *made = params ? tc_mk_nominal(ctx, td->module, td->name, fresh, params, rivals[r])
                              : tc_build_owner_self_type(ctx, td, rivals[r]);
        for (uint32_t i = 0; i < found; ++i) {
            if (inits[i].kind != TC_MEM_INIT) continue;
            TcSpecCand cand = tc_member_to_cand(ctx, &inits[i], made, rivals[r], text);
            cand.ret_type = inits[i].is_failable_init ? tc_mk_opt(ctx, made) : made;
            cands[(*count)++] = cand;
        }
    }
    return cands;
}

/* A type that is not known could be that of a closure. */
static bool can_be_called(TcContext *ctx, TcType *type) {
    type = tc_unwrap_alias(ctx, tc_resolve(ctx, type));
    if (type->kind != TC_TY_NOMINAL) return type->kind == TC_TY_FUNC || type->kind == TC_TY_ERROR;
    uint32_t tid = tc_get_type_def_for_type(ctx, type);
    TcMemberDef call;
    return tid != TC_NO_INDEX && tc_collect_members_rec(ctx, tid, sv_from_cstr("callAsFunction"), false, true, &call, 1, 0);
}

/* Of a property and methods with one name, a call means the methods, unless
 * the property can be called and the call fits none of the methods. */
static uint32_t keep_callable(TcContext *ctx, TcMemberDef *ms, uint32_t n, TcType *self, uint32_t tid,
                              const AstCallArg *args, uint32_t arg_count,
                              const AstTrailingClosure *trailers, uint32_t trailer_count, TcType *expected) {
    bool method = false, has_property = false, callable = false, fits = false;
    for (uint32_t i = 0; i < n; ++i) {
        method |= ms[i].kind == TC_MEM_FUNC;
        has_property |= ms[i].kind == TC_MEM_VAR || ms[i].kind == TC_MEM_LET;
    }
    if (!method || !has_property) return n;
    for (uint32_t i = 0; i < n; ++i)
        if ((ms[i].kind == TC_MEM_VAR || ms[i].kind == TC_MEM_LET) && ms[i].type) callable |= can_be_called(ctx, ms[i].type);
    for (uint32_t i = 0; callable && !fits && i < n; ++i) {
        if (ms[i].kind != TC_MEM_FUNC) continue;
        TcSpecCand cand = tc_member_to_cand(ctx, &ms[i], self, tid, "");
        /* The result can be the only constraint on a static method's generic owner. */
        fits = tc_match_and_check_candidate(ctx, &cand, args, arg_count, trailers, trailer_count, expected);
    }
    if (callable && fits && ctx->member_of && ctx->member_of->kind == EXPR_MEMBER) {
        StrView next_name = ctx->member_of->as.member.member.name;
        bool method_has = false, prop_has = false;
        for (uint32_t i = 0; i < n; ++i) {
            TcType *rt = NULL;
            if (ms[i].kind == TC_MEM_FUNC && ms[i].ret_type) rt = ms[i].ret_type;
            else if ((ms[i].kind == TC_MEM_VAR || ms[i].kind == TC_MEM_LET) && ms[i].type) {
                TcType *pt = tc_unwrap_alias(ctx, tc_resolve(ctx, ms[i].type));
                if (pt->kind == TC_TY_FUNC) rt = pt->as.func.ret;
            }
            if (!rt) continue;
            rt = tc_unwrap_alias(ctx, tc_resolve(ctx, rt));
            if (self && ((rt->kind == TC_TY_NOMINAL && sv_eq_cstr(rt->as.nominal.name, "Self")) ||
                         (rt->kind == TC_TY_GEN_PARAM && sv_eq_cstr(rt->as.gen_param.name, "Self"))))
                rt = self;
            uint32_t rtid = tc_get_type_def_for_type(ctx, rt);
            if (rtid == TC_NO_INDEX) continue;
            uint32_t nm = 0;
            (void)tc_all_members(ctx, rtid, next_name, false, true, &nm);
            if (!nm) continue;
            if (ms[i].kind == TC_MEM_FUNC) method_has = true;
            else prop_has = true;
        }
        if (prop_has && !method_has) fits = false;
    }
    bool property = callable && !fits;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < n; ++i)
        if (property ? ms[i].kind != TC_MEM_FUNC : ms[i].kind != TC_MEM_VAR && ms[i].kind != TC_MEM_LET)
            ms[kept++] = ms[i];
    return kept;
}

/* The type that [Key: Value] names when a part of it is unknown. `sure` says
 * that the part around it is a type already. NULL for a literal or when all
 * parts are known. */
static bool is_type_pack_expr(TcContext *ctx, const AstExpr *e) {
    while (e && e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1u &&
           e->as.tuple.elems[0].label.len == 0 && e->as.tuple.elems[0].value->kind != EXPR_REPEAT)
        e = e->as.tuple.elems[0].value;
    if (!e) return false;
    if (e->kind == EXPR_REPEAT || e->kind == EXPR_EACH) return is_type_pack_expr(ctx, e->as.unary.inner);
    return tc_names_type(ctx, e);
}

static TcType *tuple_type_of_meta(TcContext *ctx, const AstExpr *base, TcType *bty) {
    if (!base || base->kind != EXPR_TUPLE || !bty || bty->kind != TC_TY_TUPLE) return NULL;
    uint32_t n = bty->as.tuple.count;
    if (n != base->as.tuple.elem_count || n == 0) return NULL;
    TcTupleElem *elems = ARENA_ALLOC_N(&ctx->arena, TcTupleElem, n);
    for (uint32_t i = 0; i < n; ++i) {
        if (!is_type_pack_expr(ctx, base->as.tuple.elems[i].value)) return NULL;
        TcType *et = tc_resolve(ctx, bty->as.tuple.elems[i].type);
        bool rep = tc_is_repeat(et);
        TcType *inner = rep ? tc_resolve(ctx, et->as.tuple.elems[0].type) : et;
        if (inner->kind != TC_TY_METATYPE) return NULL;
        elems[i] = (TcTupleElem){.label = bty->as.tuple.elems[i].label,
                                 .type = rep ? tc_mk_repeat(ctx, inner->as.inner) : inner->as.inner};
    }
    return bty->exist == TC_PACK_REPEAT ? tc_mk_repeat(ctx, elems[0].type) : tc_mk_tuple(ctx, elems, n);
}

static TcType *bracketed_type(TcContext *ctx, const AstExpr *e, TcType *ty, bool sure, unsigned depth) {
    ty = tc_resolve(ctx, ty);
    if (ty->kind == TC_TY_METATYPE) return tc_resolve(ctx, ty->as.inner);
    if (ty->kind == TC_TY_ERROR) {
        StrView name = e->kind == EXPR_IDENT ? e->as.ident.name :
                       e->kind == EXPR_MEMBER ? e->as.member.member.name : sv_empty();
        return sure || (name.len && isupper((unsigned char)name.ptr[0])) ? ty : NULL;
    }
    if (depth > 8u || !tc_type_has_unknown(ctx, ty, 0)) return NULL;
    if (e->kind == EXPR_ARRAY && ty->kind == TC_TY_ARRAY && e->as.array.elem_count == 1u) {
        TcType *elem = bracketed_type(ctx, e->as.array.elems[0], ty->as.inner, sure, depth + 1u);
        return elem ? tc_mk_array(ctx, elem) : NULL;
    }
    if (e->kind == EXPR_DICT && ty->kind == TC_TY_DICT && e->as.dict.elem_count == 1u) {
        const AstExpr *k = e->as.dict.elems[0].key, *v = e->as.dict.elems[0].value;
        TcType *key = bracketed_type(ctx, k, ty->as.dict.key, sure, depth + 1u);
        TcType *value = bracketed_type(ctx, v, ty->as.dict.val, sure || key, depth + 1u);
        return key && value ? tc_mk_dict(ctx, key, value) : NULL;
    }
    return NULL;
}

/* A type that the language itself refers to. */
static uint32_t language_type(TcContext *ctx, const char *module, const char *name) {
    StrView in = sv_from_cstr(module), of = sv_from_cstr(name);
    return ctx->opts.image ? tc_image_typedef(ctx, sdk_find_nominal(ctx->opts.image, in, of))
                           : tc_sdk_find_and_register_type(ctx, in, of);
}

/* `P.self` of one @objc protocol is also the object that the runtime has for it, where the context wants
 * an instance of the class Protocol. A value of type `any P.Type` is not. */
static bool becomes_protocol_object(TcContext *ctx, TcType *meta, TcType *expected) {
    if (!expected || !ctx->opts.image) return false;
    TcType *want = tc_unwrap_alias(ctx, tc_resolve(ctx, expected)), *inner = tc_unwrap_alias(ctx, tc_resolve(ctx, meta->as.inner));
    while (want->kind == TC_TY_OPTIONAL) want = tc_unwrap_alias(ctx, tc_resolve(ctx, want->as.inner));
    if (want->kind != TC_TY_NOMINAL || inner->kind != TC_TY_NOMINAL || inner->as.nominal.type_def_idx >= ctx->typedef_count ||
        want->as.nominal.type_def_idx != language_type(ctx, "ObjectiveC", "Protocol")) return false;
    const TcTypeDef *p = &ctx->typedefs[inner->as.nominal.type_def_idx];
    if (p->kind != TC_NOM_PROTOCOL || p->part_count) return false;
    SdkDecl d;
    if (sdk_decl(ctx->opts.image, tc_image_id(ctx, inner->as.nominal.type_def_idx), &d)) return (d.flags & SDK_DECL_FROM_CLANG) != 0;
    for (uint32_t i = 0; p->ast_decl && i < p->ast_decl->attrs.count; ++i)
        if (sv_eq_cstr(p->ast_decl->attrs.items[i].name, "@objc")) return true;
    return false;
}

/* After resolving the module, look up the selected name at file scope for both forms of qualification. */
/* `Swift.print` inside of an own `print` is that of the library, and `First.print` never that of Second. */
static bool is_named_by(const TcContext *ctx, StrView module, bool own, const TcSymbol *s) {
    return tc_is_own_symbol(s) == own && (own || tc_module_offers(ctx, module, s));
}

/* The functions that `module.name` means. */
static uint32_t top_functions(TcContext *ctx, StrView module, bool own, StrView name, TcSymbol **out) {
    TcScope *here = ctx->cur_scope;
    ctx->cur_scope = &ctx->global_scope;
    const uint32_t all = tc_lookup_funcs_qualified(ctx, name, out, TC_MAX_OVERLOAD_CANDS);
    ctx->cur_scope = here;
    uint32_t count = 0;
    for (uint32_t i = 0; i < all; ++i)
        if (is_named_by(ctx, module, own, out[i])) out[count++] = out[i];
    return count;
}

static TcSymbol *top_variable(TcContext *ctx, StrView module, StrView name) {
    TcScope *here = ctx->cur_scope;
    ctx->cur_scope = &ctx->global_scope;
    TcSymbol *found = tc_lookup_var_only(ctx, name);
    ctx->cur_scope = here;
    if (found && is_named_by(ctx, module, false, found)) return found;
    /* The one that a bare name finds is of another module. */
    for (found = tc_first_symbol_named(ctx, &ctx->global_scope, name); found; found = tc_next_symbol_named(ctx, &ctx->global_scope, found))
        if (found->kind == TC_SYM_VAR && is_named_by(ctx, module, false, found) && !tc_is_not_imported(ctx, found) &&
            !tc_hidden_symbol(ctx, found)) return found;
    return NULL;
}

static TcType *check_member_access_step(TcContext *ctx, const AstExpr *expr, TcType *expected,
                                   bool is_called, const AstCallArg *args, uint32_t arg_count,
                                   const AstTrailingClosure *trailers, uint32_t trailer_count,
                                   bool continuing);

/* The call `[a, b].f(x)` as an expression to try, with the literal taken for a value of this type. */
typedef struct ListCall {
    const AstExpr *member;
    TcType *expected;
    bool is_called;
    const AstCallArg *args;
    uint32_t arg_count;
    const AstTrailingClosure *trailers;
    uint32_t trailer_count;
    bool continuing;
    bool check_expected;
} ListCall;

/* A trial ends with its bindings, so what they say is written into the type. */
static TcType *with_bindings(TcContext *ctx, TcType *type) {
    TcSubst none = {.pairs = {{UINT32_MAX, type}}, .count = 1};
    return tc_subst(ctx, type, &none, 0);
}

static TcType *without_variables(TcContext *ctx, TcType *type) {
    type = with_bindings(ctx, type);
    return tc_type_has_variable(ctx, type, 0) || tc_type_has_unknown(ctx, type, 0) ? NULL : type;
}

/* An outer call may determine only some arguments of a nested type.
 * Keep the others from the receiver's uncontextualized type. */
static TcType *receiver_argument(TcContext *ctx, TcType *type, TcType *original) {
    type = tc_resolve(ctx, type);
    if (!original || type->kind != TC_TY_NOMINAL) return without_variables(ctx, type);
    original = tc_unwrap_alias(ctx, tc_resolve(ctx, original));
    if (original->kind == TC_TY_NOMINAL && original->as.nominal.type_def_idx == type->as.nominal.type_def_idx &&
        original->as.nominal.type_arg_count == type->as.nominal.type_arg_count) {
        for (uint32_t i = 0; i < type->as.nominal.type_arg_count; ++i) {
            TcType *arg = tc_resolve(ctx, type->as.nominal.type_args[i]);
            if (arg->kind != TC_TY_VAR) continue;
            TcType *old = without_variables(ctx, original->as.nominal.type_args[i]);
            if (old && !tc_unify(ctx, arg, old, NULL)) return NULL;
        }
    }
    return without_variables(ctx, type);
}

/* `given`: the receiver is not checked, only used as a `type`; the call then says what its arguments are, NULL where it leaves one open. */
static bool try_list_call(TcContext *ctx, const ListCall *c, const AstExpr *list, TcType *type, TcType **given, TcType *original) {
    const AstExpr *receiver = ctx->receiver;
    TcType *receiver_type = ctx->receiver_type;
    const bool receiver_given = ctx->receiver_given;
    bool silent = ctx->silent, failed = ctx->spec_had_error;
    int32_t cost = ctx->spec_cost;
    uint32_t mark = tc_trail_mark(ctx), vars = ctx->tvar_count;
    uint32_t dots = ctx->dot_resolutions, overloads = ctx->overload_resolutions;
    const bool saved_made_for = ctx->in_made_for;
    ctx->in_made_for = true;
    ctx->silent = true;
    ctx->spec_had_error = false;
    ctx->receiver = list;
    ctx->receiver_type = type;
    ctx->receiver_given = given != NULL;
    const bool open = c->expected && ctx->outer_call && tc_type_is_open(ctx, c->expected);
    TcType *got = check_member_access_step(ctx, c->member, c->expected, c->is_called, c->args, c->arg_count,
                                           c->trailers, c->trailer_count, c->continuing);
    bool fits = !ctx->spec_had_error;
    if (fits && open) fits = tc_outer_accepts_member(ctx, c->member, got, c->expected);
    if (fits && c->check_expected && c->expected) {
        int32_t res_cost = 0;
        fits = got && got->kind != TC_TY_ERROR && tc_assignable(ctx, got, c->expected, &res_cost);
    }
    for (uint32_t i = 0; fits && given && i < type->as.nominal.type_arg_count; ++i)
        given[i] = receiver_argument(ctx, type->as.nominal.type_args[i], original ? original->as.nominal.type_args[i] : NULL);
    tc_trail_rollback(ctx, mark);
    tc_drop_tvars(ctx, vars);
    ctx->in_made_for = saved_made_for;
    ctx->receiver = receiver;
    ctx->receiver_type = receiver_type;
    ctx->receiver_given = receiver_given;
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    ctx->spec_cost = cost;
    ctx->dot_resolutions = dots;
    ctx->overload_resolutions = overloads;
    return fits;
}

static bool list_call_fits(TcContext *ctx, const ListCall *c, const AstExpr *list, TcType *type, TcType **given) {
    return try_list_call(ctx, c, list, type, given, NULL);
}

/* `any P`, an Optional, a class or a list: a type argument that a value of another type, or an empty literal, can become. */
static bool has_wide_argument(TcContext *ctx, TcType *type) {
    type = tc_unwrap_alias(ctx, tc_resolve(ctx, type));
    if (type->kind == TC_TY_OPTIONAL) type = tc_unwrap_alias(ctx, tc_resolve(ctx, type->as.inner));
    for (uint32_t i = 0; type->kind == TC_TY_NOMINAL && i < type->as.nominal.type_arg_count; ++i) {
        TcType *arg = tc_unwrap_alias(ctx, tc_resolve(ctx, type->as.nominal.type_args[i]));
        if (arg->kind == TC_TY_OPTIONAL || arg->kind == TC_TY_ARRAY || arg->kind == TC_TY_DICT || arg->kind == TC_TY_SET ||
            arg->kind == TC_TY_TUPLE || tc_is_existential(ctx, arg)) return true;
        if (arg->kind == TC_TY_NOMINAL && arg->as.nominal.type_def_idx < ctx->typedef_count &&
            ctx->typedefs[arg->as.nominal.type_def_idx].kind == TC_NOM_CLASS) return true;
    }
    return false;
}

static TcType *try_context(TcContext *ctx, const AstExpr *e, TcType *context, const AstExpr *sibling, bool keep_bindings);

/* A member can project through a generic argument's associated types. For
 * Wrapper<Source<T, U>>, opening the argument as a single variable hides
 * Source's witnesses. Retain the inner constructor on a second attempt. */
static TcType *open_receiver(TcContext *ctx, TcType *type, bool nested) {
    uint32_t count = type->as.nominal.type_arg_count;
    TcType **args = ARENA_ALLOC_N(&ctx->arena, TcType *, count);
    bool kept = false;
    for (uint32_t i = 0; i < count; ++i) {
        TcType *arg = tc_unwrap_alias(ctx, tc_resolve(ctx, type->as.nominal.type_args[i]));
        if (nested && arg->kind == TC_TY_NOMINAL && arg->as.nominal.type_arg_count && !arg->opaque && !tc_is_existential(ctx, arg)) {
            args[i] = open_receiver(ctx, arg, false);
            kept = true;
        } else args[i] = tc_mk_tvar(ctx, TC_LIT_NONE, false);
    }
    if (nested && !kept) return NULL;
    return tc_mk_nominal(ctx, type->as.nominal.module, type->as.nominal.name, args, count, type->as.nominal.type_def_idx);
}

/* `Fail(error: Lost()).erased()` where an Erased<Int, any Error> is wanted: alone the receiver is a Fail<_, Lost>, whose end is not
 * what the place takes. Then the end of the chain says what the receiver is, a Fail<Int, any Error>, and the argument is converted.
 * The same holds for `list.map { $0 }.erased()`, of whose type the end may say only a part. NULL: the receiver has the type that it
 * has alone. */
static TcType *made_for_place(TcContext *ctx, const ListCall *c, const AstExpr *made) {
    const bool wide = c->expected && has_wide_argument(ctx, c->expected);
    if ((!wide && !c->arg_count) || list_call_fits(ctx, c, made, NULL, NULL)) return NULL;
    const AstExpr *outer = ctx->member_of;
    ctx->member_of = c->member;
    TcType *alone = try_context(ctx, made, NULL, NULL, true);
    ctx->member_of = outer;
    alone = alone ? tc_unwrap_alias(ctx, tc_resolve(ctx, alone)) : NULL;
    /* Returning unlabelled pairs need not erase names before an intervening
     * member has used them, for instance in a key path. */
    if (alone && alone->kind == TC_TY_ARRAY && alone->as.inner->kind == TC_TY_TUPLE && !tc_type_has_variable(ctx, alone, 0)) {
        ListCall place = *c;
        place.check_expected = true;
        if (list_call_fits(ctx, &place, made, alone, NULL)) return alone;
    }
    if (!alone || alone->kind != TC_TY_NOMINAL || alone->opaque || tc_is_existential(ctx, alone)) return NULL;
    const uint32_t count = alone->as.nominal.type_arg_count;
    if (!count || tc_type_has_unknown(ctx, alone, 0)) return NULL;
    TcType **args = ARENA_ALLOC_N(&ctx->arena, TcType *, count);
    const uint32_t vars = ctx->tvar_count, tid = alone->as.nominal.type_def_idx;
    bool fits = list_call_fits(ctx, c, made, open_receiver(ctx, alone, false), args);
    if (!fits) {
        TcType *nested = open_receiver(ctx, alone, true);
        if (nested) fits = try_list_call(ctx, c, made, nested, args, alone);
    }
    tc_drop_tvars(ctx, vars);
    for (uint32_t i = 0; fits && i < count; ++i) {
        if (!args[i]) args[i] = without_variables(ctx, alone->as.nominal.type_args[i]);
        if (!args[i]) return NULL;
    }
    TcType *type = fits ? tc_mk_nominal(ctx, alone->as.nominal.module, alone->as.nominal.name, args, count, tid) : NULL;
    if (!type || !list_call_fits(ctx, c, made, type, NULL)) return NULL;
    if (!wide) {
        const bool saved = ctx->in_made_for;
        ctx->in_made_for = false;
        const bool ok = !tc_type_same(ctx, alone, type) && can_be(ctx, made, type);
        ctx->in_made_for = saved;
        if (!ok) return NULL;
    }
    return type;
}

/* Cheap syntactic guard so `made_for_arguments` never re-checks arbitrary chained calls. */
static bool is_collection_ctor(const AstExpr *e) {
    if (!e || e->kind != EXPR_CALL || e->as.call.trailer_count || e->as.call.arg_count != 1u) return false;
    const AstExpr *callee = tc_unwrap_parens(e->as.call.callee);
    if (!callee) return false;
    if (callee->kind == EXPR_IDENT)
        return sv_eq_cstr(callee->as.ident.name, "Set") || sv_eq_cstr(callee->as.ident.name, "Array");
    if (callee->kind == EXPR_MEMBER && callee->as.member.base && callee->as.member.base->kind == EXPR_IDENT &&
        sv_eq_cstr(callee->as.member.base->as.ident.name, "Swift"))
        return sv_eq_cstr(callee->as.member.member.name, "Set") || sv_eq_cstr(callee->as.member.member.name, "Array");
    return false;
}

/* An outer requirement on a sequence's element can also constrain a
 * collection constructed in the preceding closure. Open the constructor
 * first so projection uses its own witnesses, then recheck the full chain. */
static TcType *made_for_wrapped_element(TcContext *ctx, const ListCall *c, const AstExpr *made, const AstExpr *body) {
    if (!c->expected || !ctx->outer_call || tc_resolve(ctx, c->expected)->kind != TC_TY_VAR ||
        !body || body->kind != EXPR_CALL || body->as.call.trailer_count) return NULL;
    bool needs = false;
    for (uint32_t i = 0; i < body->as.call.arg_count; ++i)
        if (tc_awaits_context(body->as.call.args[i].value, 0)) needs = true;
    if (!needs || tc_try_context(ctx, made, NULL)) return NULL;
    TcType *meta = tc_try_context(ctx, body->as.call.callee, NULL);
    if (!meta || meta->kind != TC_TY_METATYPE) return NULL;
    TcType *ctor = tc_unwrap_alias(ctx, tc_resolve(ctx, meta->as.inner));
    if (ctor->kind != TC_TY_NOMINAL || !ctor->as.nominal.type_arg_count) return NULL;
    uint32_t mark = tc_trail_mark(ctx), vars = ctx->tvar_count;
    TcType *probe = open_receiver(ctx, ctor, false);
    TcType *item = tc_ask_outer_call(ctx, c->expected, probe) ? without_variables(ctx, probe) : NULL;
    tc_trail_rollback(ctx, mark);
    tc_drop_tvars(ctx, vars);
    if (!item) return NULL;
    TcType *asked = tc_mk_array(ctx, item);
    return can_be(ctx, made, asked) && list_call_fits(ctx, c, made, asked, NULL) ? asked : NULL;
}

/* `Set(["a", "b"]).contains(opt)` where `opt` is `String?`: alone the receiver is `Set<String>`, which cannot take `String?`.
 * Try widening the element type to an argument's type when the receiver itself accepts that contextual type. */
/* Infer the generic receiver type of a chained call whose own call awaits context
 * (e.g. `f.map { .http1_1($0) }.cascade(to: p)` -> `EventLoopFuture<NegotiatedProtocol>`). */
static TcType *made_for_chained_arg_context(TcContext *ctx, const ListCall *c, const AstExpr *made) {
    if (!c->is_called || !c->arg_count || c->trailer_count || !made || made->kind != EXPR_CALL ||
        !made->as.call.callee || made->as.call.callee->kind != EXPR_MEMBER || !made->as.call.callee->as.member.base)
        return NULL;
    const AstExpr *cl = made->as.call.trailer_count == 1u ? made->as.call.trailers[0].closure
                      : made->as.call.arg_count == 1u ? made->as.call.args[0].value : NULL;
    cl = tc_unwrap_parens(cl);
    if (!cl || cl->kind != EXPR_CLOSURE || cl->as.closure.body_count != 1u) return NULL;
    const AstStmt *st = cl->as.closure.body[0];
    if (!st || (st->kind != STMT_EXPR && st->kind != STMT_RETURN)) return NULL;
    if (!tc_expr_starts_with_implicit_member(st->as.expr))
        return made_for_wrapped_element(ctx, c, made, tc_unwrap_parens(st->as.expr));

    bool silent = ctx->silent, failed = ctx->spec_had_error;
    int32_t cost = ctx->spec_cost;
    uint32_t mark = tc_trail_mark(ctx), vars = ctx->tvar_count;
    uint32_t dots = ctx->dot_resolutions, overloads = ctx->overload_resolutions;
    ctx->silent = true;
    ctx->spec_had_error = false;

    TcType *result = NULL;
    const AstExpr *inner_callee = made->as.call.callee;
    TcType *recv = tc_check_expr(ctx, inner_callee->as.member.base, NULL, false);
    recv = recv ? tc_unwrap_alias(ctx, tc_resolve(ctx, recv)) : NULL;
    uint32_t rtid = recv ? tc_get_type_def_for_type(ctx, recv) : TC_NO_INDEX;
    uint32_t ret_tid = TC_NO_INDEX;
    if (rtid != TC_NO_INDEX) {
        uint32_t nm = 0;
        TcMemberDef *ms = tc_all_members(ctx, rtid, inner_callee->as.member.member.name, false, true, &nm);
        for (uint32_t i = 0; i < nm; ++i) {
            if (ms[i].kind != TC_MEM_FUNC || !ms[i].ret_type) continue;
            TcType *rt = tc_unwrap_alias(ctx, tc_resolve(ctx, ms[i].ret_type));
            if (rt->kind != TC_TY_NOMINAL || !rt->as.nominal.type_arg_count ||
                rt->as.nominal.type_def_idx >= ctx->typedef_count) continue;
            if (ret_tid == TC_NO_INDEX) ret_tid = rt->as.nominal.type_def_idx;
            else if (ret_tid != rt->as.nominal.type_def_idx) { ret_tid = TC_NO_INDEX; break; }
        }
    }
    if (ret_tid != TC_NO_INDEX && ctx->typedefs[ret_tid].gen_param_count) {
        uint32_t om = 0;
        TcMemberDef *oms = tc_all_members(ctx, ret_tid, c->member->as.member.member.name, false, true, &om);
        for (uint32_t i = 0; i < om && !result; ++i) {
            const TcMemberDef *m = &oms[i];
            if (m->kind != TC_MEM_FUNC || m->param_count != c->arg_count) continue;
            bool labels_ok = true;
            for (uint32_t a = 0; a < c->arg_count; ++a)
                if (!sv_eq(m->params[a].label, c->args[a].label)) { labels_ok = false; break; }
            if (!labels_ok) continue;
            uint32_t imark = tc_trail_mark(ctx), ivars = ctx->tvar_count;
            TcType *owner = tc_build_owner_self_type(ctx, &ctx->typedefs[ret_tid], ret_tid);
            TcSubst sub = {0};
            const TcTypeDef *td = &ctx->typedefs[ret_tid];
            TcType **oargs = ARENA_ALLOC_N(&ctx->arena, TcType *, td->gen_param_count);
            for (uint32_t g = 0; g < td->gen_param_count; ++g) {
                TcType *tv = tc_mk_tvar(ctx, TC_LIT_NONE, false);
                oargs[g] = tv;
                sub.pairs[sub.count++] = (TcSubstPair){td->gen_params[g].id, tv};
            }
            owner = tc_mk_nominal(ctx, owner->as.nominal.module, owner->as.nominal.name,
                                  oargs, td->gen_param_count, ret_tid);
            bool ok = true;
            for (uint32_t a = 0; a < c->arg_count && ok; ++a) {
                TcType *want = tc_subst(ctx, m->params[a].type, &sub, 0);
                TcType *got = tc_check_expr(ctx, c->args[a].value, NULL, false);
                int32_t ccost = 0;
                ok = got && tc_resolve(ctx, got)->kind != TC_TY_ERROR && tc_assignable(ctx, got, want, &ccost);
            }
            if (ok) {
                TcType *frozen = without_variables(ctx, owner);
                if (frozen && !tc_type_has_variable(ctx, frozen, 0) && !tc_type_has_unknown(ctx, frozen, 0))
                    result = frozen;
            }
            tc_trail_rollback(ctx, imark);
            tc_drop_tvars(ctx, ivars);
        }
    }
    tc_trail_rollback(ctx, mark);
    tc_drop_tvars(ctx, vars);
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    ctx->spec_cost = cost;
    ctx->dot_resolutions = dots;
    ctx->overload_resolutions = overloads;
    return result;
}

static TcType *made_for_arguments(TcContext *ctx, const ListCall *c, const AstExpr *made) {
    if (!is_collection_ctor(made)) return NULL;
    const AstExpr *outer = ctx->member_of;
    ctx->member_of = c->member;
    TcType *alone = tc_try_context(ctx, made, NULL);
    ctx->member_of = outer;
    alone = alone ? tc_unwrap_alias(ctx, tc_resolve(ctx, alone)) : NULL;
    if (!alone || (alone->kind != TC_TY_SET && alone->kind != TC_TY_ARRAY)) return NULL;
    TcType *cur = tc_unwrap_alias(ctx, tc_resolve(ctx, tc_literal_default(ctx, alone->as.inner)));
    if (tc_type_has_unknown(ctx, cur, 0)) return NULL;
    bool checked_alone = false;
    for (uint32_t i = 0; i < c->arg_count; ++i) {
        const AstExpr *arg = c->args[i].value;
        if (!arg || arg->kind == EXPR_CLOSURE || arg->kind == EXPR_NIL || tc_awaits_context(arg, 0)) continue;
        TcType *want = tc_try_context(ctx, arg, NULL);
        want = want ? tc_unwrap_alias(ctx, tc_resolve(ctx, tc_literal_default(ctx, want))) : NULL;
        if (!want || want->kind == TC_TY_VAR || want->kind == TC_TY_FUNC || tc_type_has_unknown(ctx, want, 0)) continue;
        if (cur->kind != TC_TY_VAR && tc_type_same(ctx, cur, want)) continue;
        TcType *asked = alone->kind == TC_TY_SET ? tc_mk_set(ctx, want) : tc_mk_array(ctx, want);
        if (!can_be(ctx, made, asked)) continue;
        if (!checked_alone) {
            if (list_call_fits(ctx, c, made, NULL, NULL)) return NULL;
            checked_alone = true;
        }
        if (list_call_fits(ctx, c, made, asked, NULL)) return asked;
    }
    return NULL;
}

/* `(0..<n).map { _ in NSObject() }.withUnsafeBufferPointer { b in NSArray(objects: b.baseAddress, count: b.count) }`:
 * a single-expression trailing closure can constrain an array-producing receiver's class element type to AnyObject. */
static TcType *made_for_trailing_any_object(TcContext *ctx, const ListCall *c, const AstExpr *made) {
    if (c->trailer_count != 1u || !c->trailers[0].closure ||
        c->trailers[0].closure->kind != EXPR_CLOSURE ||
        c->trailers[0].closure->as.closure.body_count != 1u) return NULL;
    bool silent = ctx->silent, failed = ctx->spec_had_error;
    int32_t cost = ctx->spec_cost;
    uint32_t mark = tc_trail_mark(ctx), vars = ctx->tvar_count;
    uint32_t dots = ctx->dot_resolutions, overloads = ctx->overload_resolutions;
    const AstExpr *outer = ctx->member_of;
    const bool saved_made_for = ctx->in_made_for;
    ctx->in_made_for = true;
    ctx->silent = true;
    ctx->spec_had_error = false;
    ctx->member_of = c->member;
    TcType *alone = tc_check_expr(ctx, made, NULL, false);
    if (ctx->spec_had_error) alone = NULL;
    alone = alone ? tc_unwrap_alias(ctx, tc_resolve(ctx, alone)) : NULL;
    TcType *elem = alone && alone->kind == TC_TY_ARRAY ? tc_unwrap_alias(ctx, tc_resolve(ctx, alone->as.inner)) : NULL;
    if (elem) elem = without_variables(ctx, elem);
    tc_trail_rollback(ctx, mark);
    tc_drop_tvars(ctx, vars);
    ctx->in_made_for = saved_made_for;
    ctx->member_of = outer;
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    ctx->spec_cost = cost;
    ctx->dot_resolutions = dots;
    ctx->overload_resolutions = overloads;
    if (!elem || elem->kind != TC_TY_NOMINAL || elem->as.nominal.type_def_idx >= ctx->typedef_count ||
        ctx->typedefs[elem->as.nominal.type_def_idx].kind != TC_NOM_CLASS ||
        tc_type_has_unknown(ctx, elem, 0)) return NULL;
    TcType *asked = tc_mk_array(ctx, tc_mk_any_object(ctx));
    if (list_call_fits(ctx, c, made, NULL, NULL)) return NULL;
    if (!can_be(ctx, made, asked)) return NULL;
    return list_call_fits(ctx, c, made, asked, NULL) ? asked : NULL;
}

static TcType *made_for_trailing_context(TcContext *ctx, const ListCall *c, const AstExpr *made) {
    if (c->trailer_count != 1u || !made || made->kind != EXPR_CALL ||
        made->as.call.arg_count != 0u || made->as.call.trailer_count != 1u) return NULL;
    const AstExpr *cl = tc_unwrap_parens(made->as.call.trailers[0].closure);
    if (!cl || cl->kind != EXPR_CLOSURE || cl->as.closure.body_count != 1u) return NULL;
    const AstStmt *stmt = cl->as.closure.body[0];
    if (!stmt || (stmt->kind != STMT_EXPR && stmt->kind != STMT_RETURN) || !stmt->as.expr) return NULL;
    const AstExpr *body = tc_unwrap_parens(stmt->as.expr);
    if (!body) return NULL;
    bool awaits = tc_awaits_context(body, 0);
    if (!awaits && body->kind == EXPR_CALL) {
        for (uint32_t i = 0; !awaits && i < body->as.call.arg_count; ++i)
            awaits = tc_awaits_context(body->as.call.args[i].value, 0);
    }
    if (!awaits) return NULL;

    bool silent = ctx->silent, failed = ctx->spec_had_error;
    int32_t cost = ctx->spec_cost;
    uint32_t mark = tc_trail_mark(ctx), vars = ctx->tvar_count;
    uint32_t dots = ctx->dot_resolutions, overloads = ctx->overload_resolutions;
    const AstExpr *outer = ctx->member_of, *receiver = ctx->receiver;
    TcType *receiver_type = ctx->receiver_type;
    const bool receiver_given = ctx->receiver_given;
    ctx->silent = true;
    ctx->spec_had_error = false;
    ctx->member_of = c->member;
    TcType *alone = tc_check_expr(ctx, made, NULL, false);
    bool alone_ok = !ctx->spec_had_error && alone && alone->kind != TC_TY_ERROR;
    tc_trail_rollback(ctx, mark);
    if (alone_ok) {
        tc_drop_tvars(ctx, vars);
        ctx->member_of = outer;
        ctx->silent = silent;
        ctx->spec_had_error = failed;
        ctx->spec_cost = cost;
        ctx->dot_resolutions = dots;
        ctx->overload_resolutions = overloads;
        return NULL;
    }

    uint32_t n = body->kind == EXPR_TUPLE && body->as.tuple.elem_count >= 2u ? body->as.tuple.elem_count : 1u;
    TcTupleElem *elems = ARENA_ALLOC_N(&ctx->arena, TcTupleElem, n);
    TcType *elem = NULL;
    if (n >= 2u) {
        for (uint32_t i = 0; i < n; ++i) {
            elems[i].label = body->as.tuple.elems[i].label;
            elems[i].type = tc_mk_tvar(ctx, TC_LIT_NONE, false);
        }
        elem = tc_mk_tuple(ctx, elems, n);
    } else {
        elems[0].label = (StrView){0};
        elems[0].type = tc_mk_tvar(ctx, TC_LIT_NONE, false);
        elem = elems[0].type;
    }
    TcType *asked = tc_mk_array(ctx, elem);
    ctx->spec_had_error = false;
    ctx->receiver = made;
    ctx->receiver_type = asked;
    ctx->receiver_given = true;
    (void)check_member_access_step(ctx, c->member, c->expected, c->is_called, c->args, c->arg_count,
                                   c->trailers, c->trailer_count, c->continuing);
    ctx->receiver = receiver;
    ctx->receiver_type = receiver_type;
    ctx->receiver_given = receiver_given;

    bool gained = false;
    if (!ctx->spec_had_error) {
        if (n >= 2u) {
            for (uint32_t i = 0; i < n; ++i) {
                TcType *r = tc_resolve(ctx, elems[i].type);
                if (tc_awaits_context(body->as.tuple.elems[i].value, 0) &&
                    r->kind != TC_TY_VAR && r->kind != TC_TY_ERROR && !tc_type_has_unknown(ctx, r, 0))
                    gained = true;
            }
        } else {
            TcType *r = tc_resolve(ctx, elems[0].type);
            gained = r->kind != TC_TY_VAR && r->kind != TC_TY_ERROR && !tc_type_has_unknown(ctx, r, 0);
        }
    }
    TcType *resolved = NULL;
    if (gained) {
        ctx->spec_had_error = false;
        TcType *got = tc_check_expr(ctx, made, asked, false);
        if (!ctx->spec_had_error && got && got->kind != TC_TY_ERROR)
            resolved = without_variables(ctx, got);
    }
    tc_trail_rollback(ctx, mark);
    tc_drop_tvars(ctx, vars);
    ctx->member_of = outer;
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    ctx->spec_cost = cost;
    ctx->dot_resolutions = dots;
    ctx->overload_resolutions = overloads;
    return resolved && list_call_fits(ctx, c, made, resolved, NULL) ? resolved : NULL;
}

static bool cand_accepts_arity(const TcSpecCand *cand, uint32_t total_args) {
    if (cand->param_count >= total_args || cand->packs != NULL) return true;
    for (uint32_t i = 0; i < cand->param_count; ++i)
        if (cand->params && cand->params[i].is_variadic) return true;
    return false;
}

/* A result such as [Self.Element] is an alternative on the actual receiver,
 * with its witnesses substituted, before it can guide the next call. */
static TcType *member_result_on(TcContext *ctx, const TcMemberDef *m, TcType *recv, uint32_t tid, TcType *ret) {
    if (!ret) return NULL;
    TcSubst sub;
    tc_receiver_subst(ctx, &sub, recv, tid, m);
    for (uint32_t i = 0; i < m->gen_param_count; ++i)
        tc_subst_add(&sub, m->gen_params[i].id, tc_mk_tvar(ctx, TC_LIT_NONE, false));
    return tc_unwrap_alias(ctx, tc_resolve(ctx, tc_subst(ctx, ret, &sub, 0)));
}

/* If the default call result cannot supply the following member or trailing closure,
 * try the other results. A member used as a value must have a unique fitting result. */
static TcType *made_for_overload(TcContext *ctx, const ListCall *c, const AstExpr *made, bool *use_sync) {
    if (use_sync) *use_sync = false;
    if (!made || made->kind != EXPR_CALL || !made->as.call.callee) return NULL;
    const AstExpr *callee = tc_unwrap_parens(made->as.call.callee);
    if (!callee || (callee->kind != EXPR_MEMBER && callee->kind != EXPR_IDENT)) return NULL;
    const uint32_t total_args = made->as.call.arg_count + made->as.call.trailer_count;
    enum { limit = TC_MAX_OVERLOAD_CANDS };
    TcType *alts[limit];
    bool truncated = false;
    uint32_t nalt = 0, ncands = 0;
    uint32_t mark = tc_trail_mark(ctx), vars = ctx->tvar_count;
    bool silent = ctx->silent, failed = ctx->spec_had_error;
    int32_t cost = ctx->spec_cost;
    uint32_t dots = ctx->dot_resolutions, overloads = ctx->overload_resolutions;
    const bool saved_made_for = ctx->in_made_for;
    ctx->in_made_for = true;
    ctx->silent = true;
    ctx->spec_had_error = false;
    /* Under `await`, `try await f().g()` may need the synchronous overload of `f()` when only its result has `.g()`. */
    TcType *sync_alt = NULL;
    if (ctx->in_await && c->is_called) {
        const bool saved_await = ctx->in_await;
        ctx->in_await = false;
        TcType *got = tc_check_expr(ctx, made, NULL, false);
        ctx->in_await = saved_await;
        got = got ? tc_unwrap_alias(ctx, tc_resolve(ctx, got)) : NULL;
        if (got && got->kind != TC_TY_ERROR && got->kind != TC_TY_VAR && !tc_type_has_unknown(ctx, got, 0))
            sync_alt = without_variables(ctx, got);
        tc_trail_rollback(ctx, mark);
        mark = tc_trail_mark(ctx);
        if (sync_alt && !tc_type_has_variable(ctx, sync_alt, 0)) {
            alts[nalt++] = sync_alt;
            if (ncands < 2u) ncands = 2u;
        }
    }
    if (callee->kind == EXPR_MEMBER && callee->as.member.base) {
        TcType *recv = tc_check_expr(ctx, callee->as.member.base, NULL, false);
        recv = recv ? tc_unwrap_alias(ctx, tc_resolve(ctx, recv)) : NULL;
        bool on_type = recv && recv->kind == TC_TY_METATYPE;
        if (on_type) recv = tc_unwrap_alias(ctx, tc_resolve(ctx, recv->as.inner));
        uint32_t tid = recv ? tc_get_type_def_for_type(ctx, recv) : TC_NO_INDEX;
        if (tid != TC_NO_INDEX) {
            uint32_t nm = 0;
            TcMemberDef *ms = tc_all_members(ctx, tid, callee->as.member.member.name, on_type, !on_type, &nm);
            if (nm >= 2u) {
                for (uint32_t i = 0; i < nm && nalt < limit; ++i) {
                    if (ms[i].kind != TC_MEM_FUNC) continue;
                    TcSpecCand cand = tc_member_to_cand(ctx, &ms[i], recv, tid, NULL);
                    if (!cand_accepts_arity(&cand, total_args)) continue;
                    ++ncands;
                    TcType *rt = member_result_on(ctx, &ms[i], recv, tid, cand.ret_type);
                    if (!rt || rt->kind == TC_TY_ERROR || rt->kind == TC_TY_VAR || tc_type_has_unknown(ctx, rt, 0)) continue;
                    bool dup = false;
                    for (uint32_t j = 0; j < nalt && !dup; ++j) dup = tc_type_same(ctx, alts[j], rt);
                    if (!dup) alts[nalt++] = rt;
                }
            }
        }
    } else if (callee->kind == EXPR_IDENT) {
        if (ctx->cur_owner_idx != TC_NO_INDEX && ctx->cur_self_type) {
            TcType *recv = tc_unwrap_alias(ctx, tc_resolve(ctx, ctx->cur_self_type));
            bool on_type = recv->kind == TC_TY_METATYPE;
            if (on_type) recv = tc_unwrap_alias(ctx, tc_resolve(ctx, recv->as.inner));
            uint32_t nm = 0;
            TcMemberDef *ms = tc_all_members(ctx, ctx->cur_owner_idx, callee->as.ident.name, on_type, !on_type, &nm);
            if (nm >= 2u) {
                for (uint32_t i = 0; i < nm && nalt < limit; ++i) {
                    if (ms[i].kind != TC_MEM_FUNC) continue;
                    TcSpecCand cand = tc_member_to_cand(ctx, &ms[i], recv, ctx->cur_owner_idx, NULL);
                    if (!cand_accepts_arity(&cand, total_args)) continue;
                    ++ncands;
                    TcType *rt = member_result_on(ctx, &ms[i], recv, ctx->cur_owner_idx, cand.ret_type);
                    if (!rt || rt->kind == TC_TY_ERROR || rt->kind == TC_TY_VAR || tc_type_has_unknown(ctx, rt, 0)) continue;
                    bool dup = false;
                    for (uint32_t j = 0; j < nalt && !dup; ++j) dup = tc_type_same(ctx, alts[j], rt);
                    if (!dup) alts[nalt++] = rt;
                }
            }
        }
        TcSymbol *fs[limit];
        uint32_t nf = tc_lookup_funcs(ctx, callee->as.ident.name, fs, limit);
        truncated = nf == limit;
        for (uint32_t i = 0; i < nf && nalt < limit; ++i) {
            TcSpecCand cand = tc_sym_to_cand(fs[i], NULL);
            if (!cand_accepts_arity(&cand, total_args)) continue;
            ++ncands;
            TcType *rt = cand.ret_type ? tc_unwrap_alias(ctx, tc_resolve(ctx, cand.ret_type)) : NULL;
            if (!rt || rt->kind == TC_TY_ERROR || rt->kind == TC_TY_VAR || tc_type_has_unknown(ctx, rt, 0)) continue;
            bool dup = false;
            for (uint32_t j = 0; j < nalt && !dup; ++j) dup = tc_type_same(ctx, alts[j], rt);
            if (!dup) alts[nalt++] = rt;
        }
        TcNameRef named = {.tid = TC_NO_INDEX};
        if (tc_lookup_type_owner(ctx, callee->as.ident.name, &named, NULL) && named.tid < ctx->typedef_count) {
            uint32_t *rivals = NULL, rival_count = tc_rival_types(ctx, callee->as.ident.name, named.tid, &rivals);
            if (rival_count) {
                ++ncands;
                TcType *rt = tc_build_owner_self_type(ctx, &ctx->typedefs[named.tid], named.tid);
                if (rt && nalt < limit) alts[nalt++] = rt;
                for (uint32_t r = 0; r < rival_count && nalt < limit; ++r) {
                    const TcTypeDef *td = &ctx->typedefs[rivals[r]];
                    if (td->kind == TC_NOM_PROTOCOL || tc_alias_target(ctx, rivals[r]) || td->gen_param_count) continue;
                    TcType *alt = tc_build_owner_self_type(ctx, td, rivals[r]);
                    bool dup = false;
                    for (uint32_t j = 0; j < nalt && !dup; ++j) dup = tc_type_same(ctx, alts[j], alt);
                    if (alt && !dup) { ++ncands; alts[nalt++] = alt; }
                }
            }
        }
    }
    tc_trail_rollback(ctx, mark);
    bool alt_has_var = false;
    for (uint32_t i = 0; i < nalt; ++i) alt_has_var |= tc_type_has_variable(ctx, alts[i], 0);
    if (!alt_has_var) tc_drop_tvars(ctx, vars);
    ctx->in_made_for = saved_made_for;
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    ctx->spec_cost = cost;
    ctx->dot_resolutions = dots;
    ctx->overload_resolutions = overloads;
    /* A partial search cannot establish uniqueness. */
    if (!c->is_called && (truncated || nalt == limit || nalt < 2u)) return NULL;
    if (ncands < 2u || !nalt) return NULL;
    if (sync_alt && !tc_type_has_variable(ctx, sync_alt, 0)) {
        const AstExpr *receiver = ctx->receiver;
        TcType *receiver_type = ctx->receiver_type;
        const bool receiver_given = ctx->receiver_given;
        uint32_t tmark = tc_trail_mark(ctx), tvars = ctx->tvar_count;
        uint32_t tdots = ctx->dot_resolutions, tover = ctx->overload_resolutions;
        bool tsil = ctx->silent, tfail = ctx->spec_had_error;
        int32_t tcost = ctx->spec_cost;
        bool tmade = ctx->in_made_for;
        ctx->in_made_for = true;
        ctx->silent = true;
        ctx->spec_had_error = false;
        ctx->receiver = made;
        ctx->receiver_type = NULL;
        ctx->receiver_given = false;
        TcType *def_got = check_member_access_step(ctx, c->member, c->expected, c->is_called, c->args, c->arg_count,
                                                   c->trailers, c->trailer_count, c->continuing);
        bool def_known = !ctx->spec_had_error && def_got && def_got->kind != TC_TY_ERROR && !tc_type_has_unknown(ctx, def_got, 0);
        tc_trail_rollback(ctx, tmark);
        tc_drop_tvars(ctx, tvars);
        ctx->spec_had_error = false;
        ctx->receiver = made;
        ctx->receiver_type = sync_alt;
        ctx->receiver_given = true;
        TcType *sync_got = !def_known ? check_member_access_step(ctx, c->member, c->expected, c->is_called, c->args, c->arg_count,
                                                                 c->trailers, c->trailer_count, c->continuing) : NULL;
        bool sync_known = !def_known && !ctx->spec_had_error && sync_got && sync_got->kind != TC_TY_ERROR &&
                          !tc_type_has_unknown(ctx, sync_got, 0);
        tc_trail_rollback(ctx, tmark);
        tc_drop_tvars(ctx, tvars);
        ctx->in_made_for = tmade;
        ctx->receiver = receiver;
        ctx->receiver_type = receiver_type;
        ctx->receiver_given = receiver_given;
        ctx->silent = tsil;
        ctx->spec_had_error = tfail;
        ctx->spec_cost = tcost;
        ctx->dot_resolutions = tdots;
        ctx->overload_resolutions = tover;
        if (sync_known) {
            if (use_sync) *use_sync = true;
            return sync_alt;
        }
    }
    if (list_call_fits(ctx, c, made, NULL, NULL)) return NULL;
    TcType *choice = NULL;
    for (uint32_t i = 0; i < nalt; ++i) {
        if (!list_call_fits(ctx, c, made, alts[i], NULL)) continue;
        if (c->is_called) return alts[i];
        if (choice) return NULL;
        choice = alts[i];
    }
    return choice;
}

/* What the literal in `["a", "b"].contains(name)` is a list of. Alone it is one of String, and stock takes that where
 * the call can be made with it. With a `name` of type String? only a list of String? can be asked, and `[.a, .b]`
 * has no type alone. NULL: the one that it has alone. */
static TcType *list_for_arguments(TcContext *ctx, const ListCall *c, const AstExpr *list) {
    TcType *alone = NULL;
    bool looked = false;
    const bool is_dict = list->kind == EXPR_DICT;
    for (uint32_t i = 0; i < c->arg_count; ++i) {
        const AstExpr *arg = c->args[i].value;
        if (!arg || arg->kind == EXPR_CLOSURE || arg->kind == EXPR_NIL || tc_awaits_context(arg, 0)) continue;
        TcType *want = tc_try_context(ctx, arg, NULL);
        want = want ? tc_unwrap_alias(ctx, tc_resolve(ctx, tc_literal_default(ctx, want))) : NULL;
        if (!want || want->kind == TC_TY_VAR || tc_type_has_unknown(ctx, want, 0)) continue;
        if (want->kind == TC_TY_FUNC) {
            if (is_dict || want->as.func.param_count == 0) continue;
            if (!looked) {
                alone = tc_try_context(ctx, list, NULL);
                if (alone) alone = tc_unwrap_alias(ctx, tc_resolve(ctx, alone));
                looked = true;
            }
            if (alone) continue;
            TcType *elem = NULL;
            if (want->as.func.param_count == 1) {
                if (want->as.func.params[0].is_variadic || want->as.func.params[0].is_inout) continue;
                elem = tc_unwrap_alias(ctx, tc_resolve(ctx, want->as.func.params[0].type));
            } else {
                TcTupleElem *els = ARENA_ALLOC_N(&ctx->arena, TcTupleElem, want->as.func.param_count);
                bool ok = true;
                for (uint32_t p = 0; p < want->as.func.param_count; ++p) {
                    const TcFuncParam *fp = &want->as.func.params[p];
                    if (fp->is_variadic || fp->is_inout) {
                        ok = false;
                        break;
                    }
                    TcType *pt = tc_unwrap_alias(ctx, tc_resolve(ctx, fp->type));
                    if (!pt || pt->kind == TC_TY_VAR || pt->kind == TC_TY_ERROR || tc_type_has_unknown(ctx, pt, 0)) {
                        ok = false;
                        break;
                    }
                    els[p] = (TcTupleElem){.type = pt};
                }
                if (ok) elem = tc_mk_tuple(ctx, els, want->as.func.param_count);
            }
            if (!elem || elem->kind == TC_TY_VAR || elem->kind == TC_TY_ERROR || tc_type_has_unknown(ctx, elem, 0)) continue;
            TcType *asked = tc_mk_array(ctx, elem);
            if (can_be(ctx, list, asked) && list_call_fits(ctx, c, list, asked, NULL)) return asked;
            continue;
        }
        if (!looked) {
            alone = tc_try_context(ctx, list, NULL);
            if (alone) alone = tc_unwrap_alias(ctx, tc_resolve(ctx, alone));
            looked = true;
        }
        TcType *asked = NULL;
        if (is_dict) {
            if (want->kind != TC_TY_DICT) continue;
            if (alone && (alone->kind != TC_TY_DICT ||
                          (tc_type_same(ctx, tc_literal_default(ctx, alone->as.dict.key), want->as.dict.key) &&
                           tc_type_same(ctx, tc_literal_default(ctx, alone->as.dict.val), want->as.dict.val)))) continue;
            asked = want;
        } else {
            if (alone && (alone->kind != TC_TY_ARRAY || tc_type_same(ctx, tc_literal_default(ctx, alone->as.inner), want))) return NULL;
            asked = tc_mk_array(ctx, want);
        }
        if (!can_be(ctx, list, asked)) continue;
        if (alone && list_call_fits(ctx, c, list, NULL, NULL)) return NULL;
        if (list_call_fits(ctx, c, list, asked, NULL)) return asked;
    }
    if (!is_dict && !alone && !looked) {
        alone = tc_try_context(ctx, list, NULL);
        if (alone) alone = tc_unwrap_alias(ctx, tc_resolve(ctx, alone));
    }
    /* Prefer the inferred optional element. A closure can require the
     * nonoptional one when every optional in the list is implicit. */
    if (!is_dict && alone && alone->kind == TC_TY_ARRAY && !ctx->in_made_for) {
        TcType *elem = tc_unwrap_alias(ctx, tc_resolve(ctx, alone->as.inner));
        if (elem->kind == TC_TY_OPTIONAL && !tc_type_has_variable(ctx, elem, 0)) {
            TcType *asked = tc_mk_array(ctx, elem->as.inner);
            if (!list_call_fits(ctx, c, list, NULL, NULL) && can_be(ctx, list, asked) &&
                list_call_fits(ctx, c, list, asked, NULL)) return asked;
        }
    }
    if (!is_dict && !alone) {
        for (uint32_t i = 0; i < c->arg_count + c->trailer_count; ++i) {
            const AstExpr *arg = i < c->arg_count ? c->args[i].value : c->trailers[i - c->arg_count].closure;
            if (!arg || arg->kind != EXPR_CLOSURE) continue;
            for (uint32_t p = 0; p < arg->as.closure.param_count; ++p) {
                const AstType *pt = arg->as.closure.params[p].type;
                if (!pt) continue;
                bool silent = ctx->silent, failed = ctx->spec_had_error;
                uint32_t mark = tc_trail_mark(ctx);
                ctx->silent = true;
                ctx->spec_had_error = false;
                TcType *want = tc_resolve_ast_type(ctx, pt);
                bool bad = ctx->spec_had_error || !want;
                tc_trail_rollback(ctx, mark);
                ctx->silent = silent;
                ctx->spec_had_error = failed;
                if (bad) continue;
                want = tc_unwrap_alias(ctx, tc_resolve(ctx, want));
                if (want->kind == TC_TY_VAR || want->kind == TC_TY_ERROR || tc_type_has_unknown(ctx, want, 0)) continue;
                TcType *asked = tc_mk_array(ctx, want);
                if (can_be(ctx, list, asked) && list_call_fits(ctx, c, list, asked, NULL)) return asked;
            }
        }
    }
    return NULL;
}

/* In `[.a, .b].randomElement(using: &g)` where `T?` is expected (or `[.a, .b].first`), the literal has no type alone;
 * try `[T]` derived from the expected result type (or `T` and `[E?]` when it is an array `[E]`). */
static TcType *list_for_place(TcContext *ctx, const ListCall *c, const AstExpr *list) {
    if (!c->expected) return NULL;
    TcType *alone = tc_try_context(ctx, list, NULL);
    if (alone && (list->kind != EXPR_DICT || !c->check_expected || list_call_fits(ctx, c, list, NULL, NULL)))
        return NULL;
    TcType *want = tc_unwrap_alias(ctx, tc_resolve(ctx, c->expected));
    if (want->kind == TC_TY_OPTIONAL) want = tc_unwrap_alias(ctx, tc_resolve(ctx, want->as.inner));
    if (want->kind == TC_TY_VAR) {
        if (!ctx->opts.image || !ctx->outer_call || list->kind != EXPR_ARRAY) return NULL;
        TcType *elem = tc_mk_tvar(ctx, TC_LIT_NONE, false);
        TcType *arr = tc_mk_array(ctx, elem);
        const AstExpr *receiver = ctx->receiver;
        TcType *receiver_type = ctx->receiver_type;
        const bool receiver_given = ctx->receiver_given;
        bool silent = ctx->silent, failed = ctx->spec_had_error;
        int32_t cost = ctx->spec_cost;
        uint32_t mark = tc_trail_mark(ctx), dots = ctx->dot_resolutions, overloads = ctx->overload_resolutions;
        ctx->silent = true;
        ctx->spec_had_error = false;
        ctx->receiver = list;
        ctx->receiver_type = arr;
        ctx->receiver_given = true;
        TcType *got = check_member_access_step(ctx, c->member, NULL, c->is_called, c->args, c->arg_count,
                                               c->trailers, c->trailer_count, c->continuing);
        TcType *resolved_elem = NULL;
        if (got && !ctx->spec_had_error && tc_resolve(ctx, got)->kind != TC_TY_ERROR &&
            tc_ask_outer_call(ctx, want, got)) {
            TcType *e = tc_unwrap_alias(ctx, tc_resolve(ctx, elem));
            if (e->kind != TC_TY_VAR && e->kind != TC_TY_ERROR && !tc_type_has_unknown(ctx, e, 0))
                resolved_elem = e;
        }
        tc_trail_rollback(ctx, mark);
        ctx->receiver = receiver;
        ctx->receiver_type = receiver_type;
        ctx->receiver_given = receiver_given;
        ctx->silent = silent;
        ctx->spec_had_error = failed;
        ctx->spec_cost = cost;
        ctx->dot_resolutions = dots;
        ctx->overload_resolutions = overloads;
        if (!resolved_elem) return NULL;
        TcType *asked = tc_mk_array(ctx, resolved_elem);
        return can_be(ctx, list, asked) && list_call_fits(ctx, c, list, asked, NULL) ? asked : NULL;
    }
    if (want->kind == TC_TY_ERROR || want->kind == TC_TY_FUNC ||
        tc_type_has_unknown(ctx, want, 0)) return NULL;
    if (list->kind == EXPR_DICT) {
        if (want->kind == TC_TY_DICT) {
            if (can_be(ctx, list, want) && list_call_fits(ctx, c, list, want, NULL)) return want;
            TcType *opt_val = tc_mk_dict(ctx, want->as.dict.key, tc_mk_opt(ctx, want->as.dict.val));
            if (can_be(ctx, list, opt_val) && list_call_fits(ctx, c, list, opt_val, NULL)) return opt_val;
        }
        if (want->kind == TC_TY_NOMINAL) {
            for (uint32_t i = 0; i < want->as.nominal.type_arg_count; ++i) {
                TcType *arg = tc_unwrap_alias(ctx, tc_resolve(ctx, want->as.nominal.type_args[i]));
                if (arg->kind == TC_TY_DICT && can_be(ctx, list, arg) && list_call_fits(ctx, c, list, arg, NULL))
                    return arg;
            }
        }
        return NULL;
    }
    TcType *asked = tc_mk_array(ctx, want);
    if (can_be(ctx, list, asked) && list_call_fits(ctx, c, list, asked, NULL)) return asked;
    if (want->kind == TC_TY_ARRAY) {
        if (can_be(ctx, list, want) && list_call_fits(ctx, c, list, want, NULL)) return want;
        TcType *opt_elem = tc_mk_array(ctx, tc_mk_opt(ctx, want->as.inner));
        if (can_be(ctx, list, opt_elem) && list_call_fits(ctx, c, list, opt_elem, NULL)) return opt_elem;
    }
    if (want->kind == TC_TY_NOMINAL) {
        for (uint32_t i = 0; i < want->as.nominal.type_arg_count; ++i) {
            TcType *arg = tc_unwrap_alias(ctx, tc_resolve(ctx, want->as.nominal.type_args[i]));
            if (arg->kind == TC_TY_ARRAY && can_be(ctx, list, arg) && list_call_fits(ctx, c, list, arg, NULL))
                return arg;
        }
    }
    return NULL;
}

static bool is_element_ast_type(const AstType *t) {
    if (!t || t->kind != TYPE_NAMED || !sv_eq_cstr(t->as.named.name.name, "Element")) return false;
    return !t->as.named.base || t->as.named.base->kind == TYPE_SELF;
}

/* A same-type requirement on the member can supply the missing element
 * context of an array literal or an array-producing closure. Check both
 * the receiver and the call with that context before committing to it. */
static TcType *list_for_extension(TcContext *ctx, const ListCall *c, const AstExpr *list, StrView mname) {
    if (list->kind == EXPR_ARRAY && !list->as.array.elem_count) return NULL;
    if (list_call_fits(ctx, c, list, NULL, NULL)) return NULL;
    uint32_t arr_tid = tc_find_typedef_idx(ctx, sv_from_cstr("Array"));
    if (arr_tid == TC_NO_INDEX) return NULL;
    TcType *alone = tc_try_context(ctx, list, NULL);
    alone = alone ? tc_unwrap_alias(ctx, tc_resolve(ctx, alone)) : NULL;
    if (alone && alone->kind != TC_TY_ARRAY && alone->kind != TC_TY_ERROR) return NULL;
    uint32_t nm = 0;
    TcMemberDef *ms = tc_all_members(ctx, arr_tid, mname, false, true, &nm);
    for (uint32_t i = 0; i < nm; ++i) {
        const bool kind_ok = c->is_called ? ms[i].kind == TC_MEM_FUNC
                                          : (ms[i].kind == TC_MEM_VAR || ms[i].kind == TC_MEM_LET);
        if (!kind_ok || !ms[i].extension_where || !ms[i].extension_where->req_count) continue;
        for (uint32_t k = 0; k < ms[i].extension_where->req_count; ++k) {
            const AstGenericReq *req = &ms[i].extension_where->reqs[k];
            if (req->kind != REQ_SAME_TYPE || !req->lhs || !req->rhs) continue;
            const AstType *target_ast = is_element_ast_type(req->lhs) ? req->rhs
                                      : is_element_ast_type(req->rhs) ? req->lhs : NULL;
            if (!target_ast) continue;
            uint32_t saved_file = ctx->cur_file, saved_owner = ctx->cur_owner_idx;
            TcType *saved_self = ctx->cur_self_type;
            bool saved_ext = ctx->in_extension, saved_silent = ctx->silent, saved_err = ctx->spec_had_error;
            int32_t saved_cost = ctx->spec_cost;
            uint32_t mark = tc_trail_mark(ctx), dots = ctx->dot_resolutions, overloads = ctx->overload_resolutions;
            ctx->silent = true;
            ctx->spec_had_error = false;
            ctx->in_extension = true;
            ctx->cur_owner_idx = ms[i].owner_type_idx;
            ctx->cur_self_type = NULL;
            if (ms[i].ast_decl && !ms[i].image_id && !ms[i].is_from_sdk) ctx->cur_file = ms[i].file;
            TcType *target_elem = tc_resolve_ast_type(ctx, target_ast);
            bool bad = ctx->spec_had_error;
            tc_trail_rollback(ctx, mark);
            ctx->cur_file = saved_file;
            ctx->cur_owner_idx = saved_owner;
            ctx->cur_self_type = saved_self;
            ctx->in_extension = saved_ext;
            ctx->silent = saved_silent;
            ctx->spec_had_error = saved_err;
            ctx->spec_cost = saved_cost;
            ctx->dot_resolutions = dots;
            ctx->overload_resolutions = overloads;
            if (bad || !target_elem) continue;
            target_elem = tc_unwrap_alias(ctx, tc_resolve(ctx, target_elem));
            if (target_elem->kind == TC_TY_ERROR || target_elem->kind == TC_TY_VAR ||
                tc_type_has_unknown(ctx, target_elem, 0) || tc_type_has_variable(ctx, target_elem, 0)) continue;
            if (alone && alone->kind == TC_TY_ARRAY && tc_type_same(ctx, tc_literal_default(ctx, alone->as.inner), target_elem)) continue;
            TcType *asked = tc_mk_array(ctx, target_elem);
            if (can_be(ctx, list, asked) && list_call_fits(ctx, c, list, asked, NULL)) return asked;
        }
    }
    return NULL;
}

static bool array_member_needs_context(const AstExpr *e) {
    if (!e) return false;
    const AstExpr *m = e->kind == EXPR_CALL ? e->as.call.callee : e;
    if (!m || m->kind != EXPR_MEMBER) return false;
    const AstExpr *base = m->as.member.base;
    if (!base || base->kind != EXPR_ARRAY || !base->as.array.elem_count) return false;
    for (uint32_t i = 0; i < base->as.array.elem_count; ++i)
        if (tc_expr_starts_with_implicit_member(base->as.array.elems[i])) return true;
    return false;
}

static bool has_decl_attr(const AstDecl *d, const char *name) {
    if (!d) return false;
    for (uint32_t i = 0; i < d->attrs.count; ++i)
        if (sv_eq_cstr(d->attrs.items[i].name, name)) return true;
    return false;
}

static bool any_object_member_is_objc(TcContext *ctx, const TcTypeDef *td, const TcMemberDef *m) {
    if (!td || !m || m->is_static) return false;
    if (td->kind != TC_NOM_CLASS && td->kind != TC_NOM_PROTOCOL) return false;
    if (m->kind != TC_MEM_FUNC && m->kind != TC_MEM_VAR && m->kind != TC_MEM_LET) return false;
    if (m->ast_decl && has_decl_attr(m->ast_decl, "@nonobjc")) return false;
    if (m->is_objc) return true;
    if (m->ast_decl && has_decl_attr(m->ast_decl, "@objc")) return true;
    if (m->image_id != SDK_NONE && ctx->opts.image) {
        SdkForeign f;
        if (sdk_foreign(ctx->opts.image, m->image_id, &f))
            return f.kind == SDK_FOREIGN_OBJC_METHOD || f.kind == SDK_FOREIGN_OBJC_PROPERTY;
        SdkDecl sd;
        if (sdk_decl(ctx->opts.image, m->image_id, &sd) && sd.nominal != SDK_NONE) {
            const AstDecl *od = sdk_ast(ctx->opts.image, sd.nominal);
            if (od && (has_decl_attr(od, "@objcMembers") ||
                       (td->kind == TC_NOM_PROTOCOL && has_decl_attr(od, "@objc")))) return true;
            SdkForeign of;
            if (sdk_foreign(ctx->opts.image, sd.nominal, &of) && (of.flags & SDK_FOREIGN_OBJC_MEMBERS)) return true;
        }
        return false;
    }
    if (td->ast_decl) {
        if (has_decl_attr(td->ast_decl, "@objcMembers")) return true;
        if (td->kind == TC_NOM_PROTOCOL && has_decl_attr(td->ast_decl, "@objc")) return true;
    }
    return false;
}

static bool any_object_same_shape(TcContext *ctx, const TcMemberDef *a, const TcMemberDef *b) {
    if (a->kind != b->kind || a->param_count != b->param_count ||
        a->is_throws != b->is_throws || a->is_async != b->is_async) return false;
    for (uint32_t i = 0; i < a->param_count; ++i) {
        if (!sv_eq(a->params[i].label, b->params[i].label)) return false;
        if (a->params[i].is_inout != b->params[i].is_inout || a->params[i].is_variadic != b->params[i].is_variadic) return false;
        if (!a->params[i].type || !b->params[i].type || !tc_type_same(ctx, a->params[i].type, b->params[i].type)) return false;
    }
    return true;
}

static bool any_object_same_sig(TcContext *ctx, const TcMemberDef *a, const TcMemberDef *b) {
    if (a->image_id != SDK_NONE && a->image_id == b->image_id) return true;
    if (a->ast_decl && a->ast_decl == b->ast_decl) return true;
    if (!any_object_same_shape(ctx, a, b)) return false;
    TcType *ra = a->ret_type ? a->ret_type : a->type;
    TcType *rb = b->ret_type ? b->ret_type : b->type;
    if (!ra || !rb) return ra == rb;
    return tc_type_same(ctx, ra, rb);
}

static bool any_object_is_subclass(TcContext *ctx, uint32_t sub_oid, uint32_t super_oid) {
    if (sub_oid == super_oid || sub_oid >= ctx->typedef_count || super_oid >= ctx->typedef_count) return false;
    if (ctx->typedefs[sub_oid].kind != TC_NOM_CLASS || ctx->typedefs[super_oid].kind != TC_NOM_CLASS) return false;
    TcType *sub_ty = tc_build_owner_self_type(ctx, &ctx->typedefs[sub_oid], sub_oid);
    return sub_ty && tc_as_superclass(ctx, sub_ty, super_oid) != NULL;
}

static void any_object_push(TcContext *ctx, TcMemberDef **ms, uint32_t *nm, uint32_t *cap, const TcMemberDef *m) {
    bool replaces = false;
    for (uint32_t i = 0; i < *nm; ++i) {
        const TcMemberDef *cur = &(*ms)[i];
        if ((cur->image_id != SDK_NONE && cur->image_id == m->image_id) ||
            (cur->ast_decl && cur->ast_decl == m->ast_decl)) return;
        if (!any_object_same_shape(ctx, cur, m)) continue;
        if (any_object_is_subclass(ctx, m->owner_type_idx, cur->owner_type_idx)) return;
        if (any_object_is_subclass(ctx, cur->owner_type_idx, m->owner_type_idx)) replaces = true;
        else if (any_object_same_sig(ctx, cur, m)) return;
    }
    if (replaces) {
        uint32_t write = 0;
        bool placed = false;
        for (uint32_t i = 0; i < *nm; ++i) {
            const TcMemberDef *cur = &(*ms)[i];
            if (any_object_same_shape(ctx, cur, m) &&
                any_object_is_subclass(ctx, cur->owner_type_idx, m->owner_type_idx)) {
                if (!placed) {
                    placed = true;
                    (*ms)[write++] = *m;
                }
                continue;
            }
            if (write != i) (*ms)[write] = (*ms)[i];
            ++write;
        }
        *nm = write;
        return;
    }
    if (*nm == *cap) {
        uint32_t ncap = *cap ? *cap * 2u : 32u;
        TcMemberDef *buf = ARENA_ALLOC_N(&ctx->arena, TcMemberDef, ncap);
        if (*nm) memcpy(buf, *ms, sizeof(*buf) * (*nm));
        *ms = buf;
        *cap = ncap;
    }
    (*ms)[(*nm)++] = *m;
}

static uint32_t collect_any_object_members(TcContext *ctx, StrView mname, TcMemberDef **out) {
    TcMemberDef *ms = NULL;
    uint32_t nm = 0, cap = 0;
    for (uint32_t tid = 0; tid < ctx->typedef_count; ++tid) {
        const TcTypeDef *td = &ctx->typedefs[tid];
        if (!td->ast_decl || (td->kind != TC_NOM_CLASS && td->kind != TC_NOM_PROTOCOL)) continue;
        for (uint32_t i = 0; i < td->member_count; ++i) {
            const TcMemberDef *m = &td->members[i];
            if (!sv_eq(m->name, mname) || m->image_id != SDK_NONE) continue;
            if (!any_object_member_is_objc(ctx, td, m)) continue;
            any_object_push(ctx, &ms, &nm, &cap, m);
        }
    }
    if (ctx->opts.image) {
        SdkImage *img = ctx->opts.image;
        SdkIds ids = sdk_members_anywhere(img, mname);
        for (uint32_t i = 0; i < ids.count; ++i) {
            SdkDeclId id = ids.ids[i];
            SdkDecl sd;
            if (!sdk_decl(img, id, &sd)) continue;
            if (sd.nominal == SDK_NONE || (sd.flags & SDK_DECL_STATIC)) continue;
            if (sd.kind != DECL_FUNC && sd.kind != DECL_VAR && sd.kind != DECL_LET) continue;
            if (sd.mods & (MOD_STATIC | MOD_CLASS | MOD_PRIVATE | MOD_FILEPRIVATE)) continue;
            if (!tc_image_sees(ctx, sd.nominal) || !tc_image_sees_member(ctx, sd.nominal, id)) continue;
            SdkDecl owner_sd;
            if (!sdk_decl(img, sd.nominal, &owner_sd)) continue;
            if (owner_sd.kind != DECL_CLASS && owner_sd.kind != DECL_PROTOCOL) continue;
            SdkForeign f;
            bool is_f = sdk_foreign(img, id, &f);
            if (is_f) {
                if (f.kind != SDK_FOREIGN_OBJC_METHOD && f.kind != SDK_FOREIGN_OBJC_PROPERTY) continue;
            } else {
                const AstDecl *ast = sdk_ast(img, id);
                if (!ast || has_decl_attr(ast, "@nonobjc")) continue;
                bool ok = has_decl_attr(ast, "@objc");
                if (!ok) {
                    const AstDecl *od = sdk_ast(img, sd.nominal);
                    if (od && (has_decl_attr(od, "@objcMembers") ||
                               (owner_sd.kind == DECL_PROTOCOL && has_decl_attr(od, "@objc")))) ok = true;
                }
                if (!ok) {
                    SdkForeign of;
                    if (sdk_foreign(img, sd.nominal, &of) && (of.flags & SDK_FOREIGN_OBJC_MEMBERS)) ok = true;
                }
                if (!ok) continue;
            }
            const TcMemberDef *m = tc_image_member(ctx, id);
            if (!m || m->owner_type_idx >= ctx->typedef_count) continue;
            if (!any_object_member_is_objc(ctx, &ctx->typedefs[m->owner_type_idx], m)) continue;
            any_object_push(ctx, &ms, &nm, &cap, m);
        }
    }
    *out = ms;
    return nm;
}

static TcType *any_object_owner_type(TcContext *ctx, TcType *bty, uint32_t oid) {
    if (oid >= ctx->typedef_count) return bty;
    return ctx->typedefs[oid].kind == TC_NOM_PROTOCOL
        ? tc_image_self(ctx, oid)
        : tc_build_owner_self_type(ctx, &ctx->typedefs[oid], oid);
}

static TcType *check_any_object_member(TcContext *ctx, const AstExpr *expr, TcType *bty,
                                       StrView mname, const char *nbuf, TcType *expected,
                                       bool is_called, const AstCallArg *args, uint32_t arg_count,
                                       const AstTrailingClosure *trailers, uint32_t trailer_count,
                                       bool wrap_opt) {
    TcMemberDef *ms = NULL;
    uint32_t nm = collect_any_object_members(ctx, mname, &ms);
    if (!nm) {
        tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc, "value of type '%s' has no member '%.*s'",
                     tc_ty_str(ctx, bty), (int)mname.len, mname.ptr);
        return tc_mk_error(ctx);
    }
    if (is_called) {
        uint32_t nc = 0;
        TcSpecCand *cands = TC_SCRATCH_N(ctx, TcSpecCand, nm);
        for (uint32_t i = 0; i < nm; ++i) {
            if (ms[i].kind != TC_MEM_FUNC) continue;
            uint32_t oid = ms[i].owner_type_idx;
            cands[nc++] = tc_member_to_cand(ctx, &ms[i], any_object_owner_type(ctx, bty, oid), oid, nbuf);
        }
        if (nc == 0) {
            for (uint32_t i = 0; i < nm; ++i) {
                if (ms[i].kind != TC_MEM_VAR && ms[i].kind != TC_MEM_LET) continue;
                uint32_t oid = ms[i].owner_type_idx;
                TcType *oty = any_object_owner_type(ctx, bty, oid);
                TcSubst sub;
                tc_receiver_subst(ctx, &sub, oty, oid, &ms[i]);
                TcType *pt = tc_subst(ctx, ms[i].type, &sub, 0);
                TcDeclRef ref = tc_member_ref(ctx, &ms[i]);
                tc_set_expr_type(ctx, expr, pt);
                tc_record_decl(ctx, expr, ref);
                TcType *rt = tc_call_value(ctx, nbuf, ctx->current_expr, pt, ref, wrap_opt ? NULL : expected);
                return wrap_opt ? tc_flatten_opt(ctx, rt) : rt;
            }
            tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                         "member '%s' of type '%s' is not callable", nbuf, tc_ty_str(ctx, bty));
            return tc_mk_error(ctx);
        }
        bool saved_cl_chain = ctx->in_implicit_chain_base;
        ctx->in_implicit_chain_base = false;
        bool lifted = wrap_opt && expected && tc_resolve(ctx, expected)->kind == TC_TY_VAR;
        TcType *call_exp = lifted ? NULL : expected;
        TcType *rt = tc_resolve_overload_call(ctx, nbuf, cands, nc, args, arg_count,
                                              trailers, trailer_count,
                                              call_exp, expr->loc);
        ctx->in_implicit_chain_base = saved_cl_chain;
        return wrap_opt ? tc_flatten_opt(ctx, rt) : rt;
    }
    for (uint32_t i = 0; i < nm; ++i) {
        if (ms[i].kind != TC_MEM_VAR && ms[i].kind != TC_MEM_LET) continue;
        uint32_t oid = ms[i].owner_type_idx;
        TcType *oty = any_object_owner_type(ctx, bty, oid);
        TcSubst sub;
        tc_receiver_subst(ctx, &sub, oty, oid, &ms[i]);
        TcType *pt = tc_subst(ctx, ms[i].type, &sub, 0);
        if (tc_resolve(ctx, pt)->kind != TC_TY_OPTIONAL) pt = tc_mk_iuo(ctx, pt);
        TcType *final_pt = wrap_opt ? tc_flatten_opt(ctx, pt) : pt;
        tc_record_decl(ctx, expr, tc_member_ref(ctx, &ms[i]));
        return final_pt;
    }
    uint32_t oid = ms[0].owner_type_idx;
    TcType *fn = member_function(ctx, expr, ms, nm, any_object_owner_type(ctx, bty, oid), oid, nbuf,
                                 wrap_opt ? NULL : expected);
    if (fn) {
        if (tc_resolve(ctx, fn)->kind != TC_TY_OPTIONAL) fn = tc_mk_iuo(ctx, fn);
        return wrap_opt ? tc_flatten_opt(ctx, fn) : fn;
    }
    return tc_mk_error(ctx);
}

/* A call on a T! may be to a method of Optional or to one of T. Prefer
 * Optional only when the arguments and result fit without forcing the base. */
static bool accepts_optional_call(TcContext *ctx, TcType *base, StrView name, const char *spelling,
                                  const AstCallArg *args, uint32_t count, const AstTrailingClosure *trailers,
                                  uint32_t trailing, TcType *expected) {
    const uint32_t tid = tc_get_type_def_for_type(ctx, base);
    if (tid == TC_NO_INDEX) return false;
    uint32_t n;
    TcMemberDef *ms = tc_all_members(ctx, tid, name, false, true, &n);
    n = tc_filter_conditional_refs(ctx, base, tid, ms, n, true);
    for (uint32_t i = 0; i < n; ++i) {
        /* Lookup by nominal type includes protocol extensions from conditional conformances.
         * Test the actual optional before letting such a member hide one on its payload. */
        const uint32_t owner = ms[i].owner_type_idx;
        if (owner < ctx->typedef_count && ctx->typedefs[owner].kind == TC_NOM_PROTOCOL &&
            !tc_image_conforms_to_def(ctx, base, owner)) continue;
        if (ms[i].kind != TC_MEM_FUNC) {
            if (ms[i].type && can_be_called(ctx, ms[i].type)) return true;
            continue;
        }
        TcSpecCand cand = tc_member_to_cand(ctx, &ms[i], base, tid, spelling);
        if (tc_match_and_check_candidate(ctx, &cand, args, count, trailers, trailing, expected) && !cand.is_useless) return true;
    }
    return false;
}

static bool single_expr_closure_on_open_range(const TcContext *ctx, const TcType *bty, StrView mname,
                                                const AstCallArg *args, uint32_t arg_count,
                                                const AstTrailingClosure *trailers, uint32_t trailer_count);

static TcType *check_member_access_step(TcContext *ctx, const AstExpr *expr, TcType *expected,
                                   bool is_called, const AstCallArg *args, uint32_t arg_count,
                                   const AstTrailingClosure *trailers, uint32_t trailer_count,
                                   bool continuing) {
    const AstExpr *base = expr->as.member.base;
    StrView mname = expr->as.member.member.name;
    char nbuf[128];
    copy_call_name(nbuf, sizeof(nbuf), mname);

    /* Unwrap optional-chain marker */
    bool is_opt_chain_step = false;
    bool prev_chained = false;
    if (base->kind == EXPR_OPTIONAL_CHAIN && !tc_names_type(ctx, base)) {
        is_opt_chain_step = true;
        base = base->as.unary.inner;
    } else if (tc_expr_has_optional_chain(ctx, base)) {
        prev_chained = true;
    }

    /* `Builtin` is a module without declarations, visible in library bodies and in source files that import it. */
    if (is_called && tc_builtin_expr_visible(ctx, base)) {
        TcSymbol *function = tc_builtin_symbol(ctx, mname);
        if (!function) {
            tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc, "the type of 'Builtin.%s' is not known", nbuf);
            return tc_mk_error(ctx);
        }
        tc_record_decl(ctx, base, tc_named_ref(TC_REF_MODULE, base->as.ident.name));
        TcSpecCand only = tc_sym_to_cand(function, nbuf);
        return tc_resolve_overload_call(ctx, nbuf, &only, 1, args, arg_count, trailers, trailer_count, expected,
                                        expr->loc);
    }

    /* `Builtin.RawPointer.self` */
    if (!is_called && tc_builtin_expr_visible(ctx, base)) {
        TcType *type = sv_eq_cstr(mname, "AnyObject") ? tc_mk_any_object(ctx) : tc_builtin_named(ctx, mname);
        if (type) {
            tc_record_decl(ctx, base, tc_named_ref(TC_REF_MODULE, base->as.ident.name));
            tc_record_decl(ctx, expr, tc_named_ref(TC_REF_TYPE, mname));
            return tc_mk_meta_of(ctx, type);
        }
    }

    /* Module-qualified expression access: e.g. ModA.Item, ModA.Item(...), ModB.makeOrder(...) */
    const bool selector = base->kind == EXPR_IDENT && base->as.ident.is_module;
    TcNameRef visible_base = {0};
    if (selector || (!is_opt_chain_step && !sv_eq_cstr(mname, "self") && base->kind == EXPR_IDENT &&
                     !tc_lookup_var_only(ctx, base->as.ident.name) &&
                     !tc_lookup_type_owner(ctx, base->as.ident.name, &visible_base, NULL))) {
        const bool own = tc_is_own_module(ctx, base->as.ident.name), is_mod = own || tc_names_module(ctx, base->as.ident.name);
        /* An imported module can export others, and macros name those. */
        bool exported = !is_mod && ctx->import_count && ctx->opts.sdk_v2 &&
                        sdk_v2_find_module(ctx->opts.sdk_v2, tc_sv_to_cstr(&ctx->arena, base->as.ident.name), NULL);
        bool self_member = false;
        if (!selector && (is_mod || exported) && ctx->cur_self_type && ctx->cur_owner_idx < ctx->typedef_count) {
            bool on_type = tc_resolve(ctx, ctx->cur_self_type)->kind == TC_TY_METATYPE;
            uint32_t nm = 0;
            TcMemberDef *ms = tc_all_members(ctx, ctx->cur_owner_idx, base->as.ident.name, on_type, !on_type, &nm);
            for (uint32_t i = 0; i < nm; ++i)
                if (ms[i].kind == TC_MEM_VAR || ms[i].kind == TC_MEM_LET || ms[i].kind == TC_MEM_FUNC) {
                    self_member = true;
                    break;
                }
        }
        if (!self_member && (is_mod || exported)) {
            StrView mod_name = base->as.ident.name;
            uint32_t tid = own ? tc_find_own_type(ctx, mname) : tc_image_type_in(ctx, mod_name, mname);
            if (!own && tid == TC_NO_INDEX) {
                tid = tc_find_typedef_idx_in_mod(ctx, mod_name, mname);
                if (tid != TC_NO_INDEX && !sv_eq(ctx->typedefs[tid].module, mod_name)) tid = TC_NO_INDEX;
                if (tid == TC_NO_INDEX) tid = tc_find_reexported_type(ctx, mod_name, mname);
            }
            if (tid == TC_NO_INDEX) {
                tid = tc_sdk_find_and_register_type(ctx, mod_name, mname);
            }
            if (tid != TC_NO_INDEX) {
                TcTypeDef *td = &ctx->typedefs[tid];
                TcType *st = tc_build_owner_self_type(ctx, td, tid);
                if (is_called) {
                    tc_record_decl(ctx, base, tc_named_ref(TC_REF_MODULE, mod_name));
                    uint32_t nm, nc = 0;
                    TcMemberDef *ms = collect_inits(ctx, tid, args, arg_count, &nm);
                    TcSpecCand *cands = TC_SCRATCH_N(ctx, TcSpecCand, nm);
                    for (uint32_t i = 0; i < nm; i++) {
                        if (ms[i].kind == TC_MEM_INIT) {
                            TcSpecCand cc = tc_member_to_cand(ctx, &ms[i], st, tid, nbuf);
                            cc.ret_type = tc_init_result(ctx, st, ms[i].is_failable_init, ms[i].is_forced_init);
                            cands[nc++] = cc;
                        }
                    }
                    return tc_resolve_overload_call(ctx, nbuf, cands, nc, args, arg_count,
                                                    trailers, trailer_count, expected, expr->loc);
                }
                tc_record_decl(ctx, base, tc_named_ref(TC_REF_MODULE, mod_name));
                tc_record_decl(ctx, expr, tc_type_ref(ctx, tid));
                return tc_mk_meta_of(ctx, st);
            }
            if (is_called) {
                TcSymbol *fs[TC_MAX_OVERLOAD_CANDS];
                const uint32_t nf = top_functions(ctx, mod_name, own, mname, fs);
                if (nf > 0) {
                    tc_record_decl(ctx, base, tc_named_ref(TC_REF_MODULE, mod_name));
                    if (sv_eq_cstr(mod_name, "Swift") && sv_eq_cstr(mname, "type") && nf == 1 &&
                        arg_count == 1u && !trailer_count && sv_eq_cstr(args[0].label, "of") &&
                        fs[0]->image_id && fs[0]->gen_param_count == 2u && fs[0]->param_count == 1u) {
                        const AstDecl *fd = fs[0]->ast_decl;
                        bool is_type_of = false;
                        for (uint32_t k = 0; fd && k < fd->attrs.count; ++k)
                            if (sv_eq_cstr(fd->attrs.items[k].name, "@_semantics") &&
                                sv_eq_cstr(fd->attrs.items[k].raw_args, "(\"typechecker.type(of:)\")"))
                                is_type_of = true;
                        if (is_type_of) {
                            TcType *value = tc_check_expr(ctx, args[0].value, NULL, false);
                            if (tc_resolve(ctx, value)->kind == TC_TY_ERROR) return tc_mk_error(ctx);
                            TcType *result = tc_mk_meta(ctx, value);
                            tc_record_type_of(ctx, ctx->current_expr, fs[0], value, result);
                            return result;
                        }
                    }
                    TcSpecCand *cands = TC_SCRATCH_N(ctx, TcSpecCand, nf);
                    for (uint32_t i = 0; i < nf; i++) cands[i] = tc_sym_to_cand(fs[i], nbuf);
                    return tc_resolve_overload_call(ctx, nbuf, cands, nf, args, arg_count,
                                                    trailers, trailer_count, expected, expr->loc);
                }
                TcSymbol *vs = own ? tc_find_own_symbol(ctx, mname, TC_SYM_VAR) : top_variable(ctx, mod_name, mname);
                if (vs && vs->type) {
                    tc_record_decl(ctx, base, tc_named_ref(TC_REF_MODULE, mod_name));
                    TcDeclRef ref = tc_symbol_ref(vs);
                    tc_set_expr_type(ctx, expr, vs->type);
                    tc_record_decl(ctx, expr, ref);
                    return tc_call_value(ctx, nbuf, ctx->current_expr, vs->type, ref, expected);
                }
            } else {
                TcSymbol *vs = own ? tc_find_own_symbol(ctx, mname, TC_SYM_VAR) : top_variable(ctx, mod_name, mname);
                if (vs) {
                    tc_record_decl(ctx, base, tc_named_ref(TC_REF_MODULE, mod_name));
                    tc_record_decl(ctx, expr, tc_symbol_ref(vs));
                    return vs->type;
                }
                TcSymbol *fs[TC_MAX_OVERLOAD_CANDS];
                const uint32_t nf = top_functions(ctx, mod_name, own, mname, fs);
                TcSpecCand *cands = TC_SCRATCH_N(ctx, TcSpecCand, nf + 1u);
                for (uint32_t i = 0; i < nf; ++i) cands[i] = tc_sym_to_cand(fs[i], NULL);
                if (nf) {
                    tc_record_decl(ctx, base, tc_named_ref(TC_REF_MODULE, mod_name));
                    return tc_function_value(ctx, expr, cands, nf, false, expected);
                }
            }
            if (own) {
                tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc, "module '%.*s' has no member named '%s'", (int)mod_name.len,
                             mod_name.ptr, nbuf);
                return tc_mk_error(ctx);
            }
            if (exported) return tc_mk_unknown(ctx);
            if (sv_eq_cstr(mod_name, "Swift") && tc_find_typedef_idx(ctx, mod_name) == TC_NO_INDEX) {
                /* A library function that is not declared here. */
                TcType *none = tc_mk_error(ctx);
                for (uint32_t i = 0; i < arg_count; ++i) (void)tc_check_expr(ctx, args[i].value, none, false);
                return tc_mk_unknown(ctx);
            }
        }
    }

    /* Contextual dot-chain propagation (e.g. `.red.opacity(0.5)`, `.system.bold()`) */
    TcType *base_expected = is_called ? array_receiver_context(ctx, base, mname, expected) : NULL;
    if (!base_expected && is_called) base_expected = result_receiver_context(ctx, base, mname, expected);
    /* In `(.zero ... .nine).contains(self)`, the operands have no type alone; derive the range type from the argument. */
    if (!base_expected && is_called && arg_count == 1u && !trailer_count && sv_eq_cstr(mname, "contains")) {
        const AstExpr *core = tc_unwrap_parens(base);
        if (core && core->kind == EXPR_BINARY && core->as.op_expr.lhs && core->as.op_expr.rhs &&
            (sv_eq_cstr(core->as.op_expr.op, "...") || sv_eq_cstr(core->as.op_expr.op, "..<")) &&
            (tc_unwrap_parens(core->as.op_expr.lhs)->kind == EXPR_IMPLICIT_MEMBER ||
             tc_unwrap_parens(core->as.op_expr.rhs)->kind == EXPR_IMPLICIT_MEMBER) &&
            args[0].value && !tc_awaits_context(args[0].value, 0)) {
            TcType *want = tc_try_context(ctx, args[0].value, NULL);
            want = want ? tc_unwrap_alias(ctx, tc_resolve(ctx, tc_literal_default(ctx, want))) : NULL;
            if (want && want->kind != TC_TY_VAR && want->kind != TC_TY_FUNC && want->kind != TC_TY_ERROR &&
                !tc_type_has_unknown(ctx, want, 0)) {
                StrView rname = sv_from_cstr(sv_eq_cstr(core->as.op_expr.op, "...") ? "ClosedRange" : "Range");
                uint32_t rtid = ctx->opts.image ? tc_image_type_in(ctx, sv_from_cstr("Swift"), rname)
                                                : tc_find_typedef_idx(ctx, rname);
                if (rtid != TC_NO_INDEX) {
                    TcType *asked = tc_mk_nominal(ctx, sv_from_cstr("Swift"), rname, &want, 1u, rtid);
                    if (can_be(ctx, base, asked)) base_expected = asked;
                }
            }
        }
    }
    bool is_imp_chain = tc_expr_starts_with_implicit_member(base);
    const bool given = ctx->receiver == base && ctx->receiver_given;
    if (is_imp_chain && expected) {
        TcType *re = tc_unwrap_alias(ctx, tc_resolve(ctx, expected));
        if (re->kind == TC_TY_OPTIONAL && !tc_expr_is_optional_implicit_case(base)) {
            TcType *inner = tc_unwrap_alias(ctx, tc_resolve(ctx, re->as.inner));
            /* `S?` says nothing about an open S; see check_implicit_member. */
            if (!ctx->opts.image || inner->kind != TC_TY_VAR || ctx->tvars[inner->as.var.id].lit_kind != TC_LIT_NONE) re = inner;
        }
        base_expected = re;
    }

    if ((base->kind == EXPR_ARRAY ? base->as.array.elem_count
                                  : base->kind == EXPR_DICT ? base->as.dict.elem_count : 0) &&
        !names_type(ctx, base)) {
        const ListCall call = {expr, expected, is_called, args, arg_count, trailers, trailer_count, continuing, false};
        if (ctx->receiver == base) {
            base_expected = ctx->receiver_type;
        } else {
            TcType *asked = is_called && (arg_count || trailer_count) ? list_for_arguments(ctx, &call, base) : NULL;
            if (!asked && expected && !base_expected) {
                ListCall place = call;
                place.check_expected = true;
                asked = list_for_place(ctx, &place, base);
            }
            if (!asked && !base_expected && base->kind == EXPR_ARRAY)
                asked = list_for_extension(ctx, &call, base, mname);
            if (asked) base_expected = asked;
        }
    }
    if (!is_called && !given && base->kind == EXPR_CALL && ctx->opts.image && !is_imp_chain) {
        if (ctx->receiver == base) base_expected = ctx->receiver_type;
        else if (!ctx->in_made_for && (!expected || (!tc_type_has_variable(ctx, expected, 0) && !tc_type_has_unknown(ctx, expected, 0)))) {
            const ListCall call = {expr, expected, false, args, arg_count, trailers, trailer_count, continuing, expected != NULL};
            base_expected = made_for_overload(ctx, &call, base, NULL);
        }
    }
    bool use_sync_base = false;
    if (is_called && !given && base->kind == EXPR_CALL && ctx->opts.image && !is_imp_chain) {
        const ListCall call = {expr, expected, true, args, arg_count, trailers, trailer_count, continuing, false};
        TcType *asked = NULL;
        if (ctx->receiver == base) asked = ctx->receiver_type;
        else if (!ctx->in_made_for) {
            ctx->in_made_for = true;
            /* Even a discarded result can constrain the preceding closure through a
             * same-type requirement on an argument of this call. */
            bool closure = base->as.call.trailer_count != 0;
            for (uint32_t i = 0; !expected && arg_count && !closure && i < base->as.call.arg_count; ++i) {
                const AstExpr *arg = tc_unwrap_parens(base->as.call.args[i].value);
                closure = arg && arg->kind == EXPR_CLOSURE;
            }
            if (expected || (closure && arg_count)) asked = made_for_place(ctx, &call, base);
            if (!asked && tc_result_awaits_context(base)) {
                ListCall place = call;
                place.check_expected = true;
                asked = list_for_extension(ctx, &place, base, mname);
            }
            if (!asked && expected && tc_resolve(ctx, expected)->kind == TC_TY_NOMINAL &&
                !tc_type_has_variable(ctx, expected, 0) && !tc_type_has_unknown(ctx, expected, 0) &&
                !tc_try_context(ctx, base, NULL)) {
                TcType *exp_nom = tc_unwrap_alias(ctx, tc_resolve(ctx, expected));
                if (exp_nom->kind == TC_TY_NOMINAL && exp_nom->as.nominal.type_arg_count &&
                    !exp_nom->opaque && !tc_is_existential(ctx, exp_nom)) {
                    const uint32_t narg = exp_nom->as.nominal.type_arg_count;
                    TcType **open = ARENA_ALLOC_N(&ctx->arena, TcType *, narg);
                    TcType **got_args = ARENA_ALLOC_N(&ctx->arena, TcType *, narg);
                    const uint32_t vars = ctx->tvar_count;
                    for (uint32_t k = 0; k < narg; ++k) open[k] = tc_mk_tvar(ctx, TC_LIT_NONE, false);
                    TcType *probe = tc_mk_nominal(ctx, exp_nom->as.nominal.module, exp_nom->as.nominal.name,
                                                  open, narg, exp_nom->as.nominal.type_def_idx);
                    ListCall place = call;
                    place.check_expected = true;
                    bool fits = list_call_fits(ctx, &place, base, probe, got_args);
                    tc_drop_tvars(ctx, vars);
                    for (uint32_t k = 0; fits && k < narg; ++k)
                        if (!got_args[k]) fits = false;
                    if (fits) {
                        TcType *cand_ty = tc_mk_nominal(ctx, exp_nom->as.nominal.module, exp_nom->as.nominal.name,
                                                        got_args, narg, exp_nom->as.nominal.type_def_idx);
                        ctx->in_made_for = false;
                        if (can_be(ctx, base, cand_ty)) asked = cand_ty;
                        ctx->in_made_for = true;
                    }
                }
            }
            if (!asked && expected && tc_resolve(ctx, expected)->kind == TC_TY_VAR &&
                !tc_try_context(ctx, base, NULL)) {
                bool silent = ctx->silent, failed = ctx->spec_had_error;
                int32_t cost = ctx->spec_cost;
                uint32_t mark = tc_trail_mark(ctx), vars = ctx->tvar_count;
                uint32_t dots = ctx->dot_resolutions, overloads = ctx->overload_resolutions;
                ctx->silent = true;
                ctx->spec_had_error = false;
                TcType *with_exp = tc_check_expr(ctx, base, expected, false);
                TcType *frozen = !ctx->spec_had_error && with_exp && with_exp->kind != TC_TY_ERROR
                               ? without_variables(ctx, with_exp) : NULL;
                tc_trail_rollback(ctx, mark);
                tc_drop_tvars(ctx, vars);
                ctx->silent = silent;
                ctx->spec_had_error = failed;
                ctx->spec_cost = cost;
                ctx->dot_resolutions = dots;
                ctx->overload_resolutions = overloads;
                if (frozen) asked = frozen;
            }
            if (!asked && arg_count) asked = made_for_arguments(ctx, &call, base);
            if (!asked && arg_count) asked = made_for_chained_arg_context(ctx, &call, base);
            if (!asked && trailer_count == 1u) asked = made_for_trailing_any_object(ctx, &call, base);
            if (!asked && (trailer_count == 1u || arg_count > 0 || ctx->in_await)) asked = made_for_overload(ctx, &call, base, &use_sync_base);
            if (!asked && trailer_count == 1u) asked = made_for_trailing_context(ctx, &call, base);
            ctx->in_made_for = false;
        }
        if (asked) base_expected = asked;
    }

    bool saved_chain = ctx->in_implicit_chain_base;
    if (is_imp_chain) ctx->in_implicit_chain_base = true;
    const AstExpr *outer_member = ctx->member_of;
    bool outer_needs_opt = ctx->member_of_needs_opt;
    bool use_opt = false;
    ctx->member_of_needs_opt = !is_called && outer_member &&
                               tc_used_base(outer_member, &use_opt) == expr && use_opt;
    const AstExpr *outer_call = ctx->member_call;
    ctx->member_call = is_called ? ctx->current_expr : NULL;
    ctx->member_of = expr;
    bool saved_base_await = ctx->in_await;
    if (use_sync_base) ctx->in_await = false;
    TcType *bty = given ? ctx->receiver_type : check_chain_base(ctx, base, base_expected);
    ctx->in_await = saved_base_await;
    ctx->member_of = outer_member;
    ctx->member_call = outer_call;
    ctx->member_of_needs_opt = outer_needs_opt;
    ctx->in_implicit_chain_base = saved_chain;
    bty = tc_unwrap_alias(ctx, tc_resolve(ctx, bty));

    if (bty->kind == TC_TY_ERROR) return tc_mk_error(ctx);
    if (ctx->opts.image && bty->kind == TC_TY_NOMINAL) {
        bool closures = trailer_count > 0;
        for (uint32_t i = 0; i < arg_count; ++i) closures |= args[i].value->kind == EXPR_CLOSURE;
        if (closures && !single_expr_closure_on_open_range(ctx, bty, mname, args, arg_count, trailers, trailer_count))
            tc_image_settle_literals(ctx, bty);
    }
    if (base->kind == EXPR_CALL && (bty->kind == TC_TY_ARRAY || bty->kind == TC_TY_SET)) {
        /* Array(view) has the elements of the view. When the library does not
         * say which, the closure of a following filter must not decide it. */
        TcType *elem = tc_resolve(ctx, bty->as.inner);
        if (elem->kind == TC_TY_VAR && ctx->tvars[elem->as.var.id].open && base->as.call.arg_count &&
            ctx->tvars[elem->as.var.id].lit_kind == TC_LIT_NONE) tc_accept_unknown(ctx, elem);
    }

    if (is_opt_chain_step) {
        if (bty->kind != TC_TY_OPTIONAL) {
            if (bty->kind != TC_TY_ERROR) {
                tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                             "cannot use optional chaining on non-optional value of type '%s'",
                             tc_ty_str(ctx, bty));
            }
            return tc_mk_error(ctx);
        }
        bty = tc_resolve(ctx, bty->as.inner);
        /* The marker x? stands for the value the rest of the chain works on. */
        tc_set_expr_type(ctx, expr->as.member.base, bty);
    } else if (is_called && ctx->opts.image && bty->kind == TC_TY_OPTIONAL && bty->implicit_unwrap) {
        if (!accepts_optional_call(ctx, bty, mname, nbuf, args, arg_count, trailers, trailer_count, expected))
            bty = tc_force_implicit(ctx, bty);
    } else if (!sv_eq_cstr(mname, "map") && !sv_eq_cstr(mname, "flatMap") &&
               !sv_eq_cstr(mname, "unsafelyUnwrapped")) {
        bty = tc_force_implicit(ctx, bty);
    }
    bool wrap_opt = !continuing && (is_opt_chain_step || prev_chained);

    /* Handle `.self` on any value or metatype */
    if (sv_eq_cstr(mname, "self") && !expr->as.member.member.backticked && !is_called) {
        tc_record_decl(ctx, expr, tc_named_ref(TC_REF_SELF, mname));
        if (bty->kind == TC_TY_METATYPE) return becomes_protocol_object(ctx, bty, expected) ? tc_resolve(ctx, expected) : bty;
        /* When a metatype is expected and a bare identifier names both a free function and a type, prefer the type. */
        if (bty->kind == TC_TY_FUNC && base->kind == EXPR_IDENT && expected &&
            tc_unwrap_alias(ctx, tc_resolve(ctx, expected))->kind == TC_TY_METATYPE &&
            !tc_lookup_var_only(ctx, base->as.ident.name)) {
            TcSymbol *fn = NULL;
            TcNameRef named;
            TcType *alias_owner = NULL;
            if (tc_lookup_funcs(ctx, base->as.ident.name, &fn, 1) > 0 &&
                tc_lookup_type_owner(ctx, base->as.ident.name, &named, &alias_owner)) {
                TcType *mt = type_name_value(ctx, base, &named, alias_owner);
                tc_set_expr_type(ctx, base, mt);
                return becomes_protocol_object(ctx, mt, expected) ? tc_resolve(ctx, expected) : mt;
            }
        }
        /* [Key: Value].self with a name that is not known here, or (repeat each P).self / (T, U).self. */
        TcType *shape = tuple_type_of_meta(ctx, base, bty);
        if (!shape) shape = bracketed_type(ctx, base, bty, false, 0);
        if (shape) return tc_mk_meta(ctx, shape);
        return wrap_opt ? tc_flatten_opt(ctx, bty) : bty;
    }

    /* Metatype static access (Type.foo, Type.init, Type.self) */
    if (bty->kind == TC_TY_METATYPE) {
        /* In `.Mix(3).color` the place wants the color, and says nothing about the Mix. */
        if (is_imp_chain && ctx->in_implicit_chain_base) expected = NULL;
        if (!is_called && (sv_eq_cstr(mname, "Type") || sv_eq_cstr(mname, "Protocol")) && tc_names_type(ctx, base)) {
            tc_record_decl(ctx, expr, tc_named_ref(TC_REF_TYPE, mname));
            /* `P.Type` for a bare protocol/existential (or a metatype `T.Type.Type`) names the existential
             * metatype `any P.Type`, whereas `(any P).Type` and `P.Protocol` name the concrete metatype. */
            if ((bty->exist & TC_EXIST_ITSELF) && sv_eq_cstr(mname, "Type")) {
                TcType *inst = tc_unwrap_alias(ctx, tc_resolve(ctx, bty->as.inner));
                bool is_written_exist = false;
                if (inst->kind != TC_TY_METATYPE) {
                    const AstExpr *core = tc_unwrap_parens(base);
                    if (core && core->kind == EXPR_TYPE && core->as.type_expr.type) {
                        is_written_exist = core->as.type_expr.type->kind == TYPE_EXISTENTIAL;
                    } else if (core && core->kind == EXPR_IDENT) {
                        AstType named = {.kind = TYPE_NAMED, .as.named.name = core->as.ident};
                        is_written_exist = !tc_is_bare_protocol(ctx, &named);
                    }
                }
                if (!is_written_exist) return tc_mk_meta_of(ctx, tc_mk_meta(ctx, bty->as.inner));
            }
            return tc_mk_meta(ctx, bty);
        }
        TcType *inner = tc_unwrap_alias(ctx, tc_resolve(ctx, bty->as.inner));
        uint32_t td_idx = tc_get_type_def_for_type(ctx, inner);
        if (td_idx == TC_NO_INDEX)
            return tc_missing_member(ctx, expr->loc, "type", inner, td_idx, mname);
        for (uint32_t i = 0; i < ctx->typedefs[td_idx].gen_param_count; ++i) {
            /* Ring<3>.n is the argument of the parameter `let n: Int`. */
            const TcGenParamInfo *g = &ctx->typedefs[td_idx].gen_params[i];
            if (!g->is_value || !sv_eq(g->name, mname)) continue;
            tc_record_decl(ctx, expr, tc_named_ref(TC_REF_TYPE, mname));
            return wrap_opt ? tc_mk_opt(ctx, tc_mk_int(ctx)) : tc_mk_int(ctx);
        }
        uint32_t nm;
        TcMemberDef *ms = tc_all_members(ctx, td_idx, mname, true, false, &nm);
        nm = tc_filter_conditional_refs(ctx, inner, td_idx, ms, nm, is_called);
        /* When an imported module's type shadows an SDK type of the same name and lacks the requested static member,
         * fall back to the SDK type if it declares that member. */
        if (nm == 0 && ctx->opts.image && base->kind == EXPR_IDENT && td_idx < ctx->typedef_count &&
            tc_is_imported(ctx->typedefs[td_idx].file)) {
            TcNameRef lib;
            if (tc_image_library_type(ctx, base->as.ident.name, &lib) && lib.tid != TC_NO_INDEX && lib.tid != td_idx) {
                TcType *lib_inner = tc_build_owner_self_type(ctx, &ctx->typedefs[lib.tid], lib.tid);
                uint32_t lnm = 0;
                TcMemberDef *lms = tc_all_members(ctx, lib.tid, mname, true, false, &lnm);
                lnm = tc_filter_conditional_refs(ctx, lib_inner, lib.tid, lms, lnm, is_called);
                if (lnm > 0) {
                    td_idx = lib.tid;
                    inner = lib_inner;
                    ms = lms;
                    nm = lnm;
                    tc_record_decl(ctx, expr->as.member.base, tc_type_ref(ctx, lib.tid));
                }
            }
        }
        if (nm && !(nm = tc_usable_members(ctx, inner, ms, nm, expr->loc))) return tc_mk_error(ctx);
        TcNameRef nested;
        if (nm == 0 && tc_lookup_nested_type(ctx, td_idx, mname, &nested)) {
            if (ctx->opts.image && nested.alias && nested.decl && inner->kind == TC_TY_NOMINAL) {
                TcImageAnswer applies = tc_image_alias_applies(ctx, inner, td_idx, mname);
                if (applies == TC_IMAGE_UNKNOWN) return tc_mk_unknown(ctx);
                if (applies == TC_IMAGE_NO) {
                    TcType *alternate = tc_image_inferred_alias(ctx, inner, td_idx, mname);
                    if (alternate && tc_resolve(ctx, alternate)->kind == TC_TY_ERROR) return tc_mk_unknown(ctx);
                    if (!alternate) {
                        tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc, "type '%s' does not meet the requirements for member type '%.*s'",
                                     tc_ty_str(ctx, inner), (int)mname.len, mname.ptr);
                        return tc_mk_error(ctx);
                    }
                    nested = (TcNameRef){.alias = alternate, .tid = TC_NO_INDEX};
                }
            }
            /* T.Item of a T that is a Box<Int> is an Int, not the parameter of Box. */
            TcType *of_param = ctx->opts.image && nested.alias && inner->kind == TC_TY_GEN_PARAM ? tc_project_type(ctx, inner, mname) : NULL;
            if (of_param && of_param->kind != TC_TY_ERROR) nested.alias = of_param;
            TcType *named = type_name_value(ctx, expr, &nested, inner);
            if (!is_called) return named;
            return check_construction(ctx, expr, named->as.inner, nbuf, args, arg_count,
                                      trailers, trailer_count, expected);
        }
        if (nm == 0 && !is_called) {
            TcIndexSelection chosen = {0};
            AstKeyPathComp named = {.kind = KEYPATH_MEMBER, .loc = expr->loc, .name = expr->as.member.member};
            TcType *value = tc_dynamic_member(ctx, inner, td_idx, &named, true, false,
                                              wrap_opt ? NULL : expected, &chosen);
            if (chosen.candidate) tc_record_decl(ctx, expr, chosen.candidate->ref);
            tc_keep_dynamic(ctx, expr, expr->as.member.base, value ? chosen.made : NULL);
            if (value) return wrap_opt ? tc_flatten_opt(ctx, value) : value;
        }
        if (nm == 0) {
            TcType *method = unapplied_method(ctx, expr, inner, td_idx, mname, nbuf, is_called ? NULL : expected);
            if (!method && !is_called && sv_eq_cstr(mname, "init")) return tc_mk_unknown(ctx);
            /* The associated type that a requirement of a protocol decides, as in Box.Element.self. */
            TcType *inferred = method || is_called ? NULL : tc_project_type(ctx, inner, mname);
            if (inferred && tc_resolve(ctx, inferred)->kind != TC_TY_ERROR) {
                uint32_t tid = tc_get_type_def_for_type(ctx, inferred);
                tc_record_decl(ctx, expr, tid == TC_NO_INDEX ? tc_named_ref(TC_REF_TYPE, mname) : tc_type_ref(ctx, tid));
                return tc_mk_meta(ctx, inferred);
            }
            if (!method) return tc_missing_member(ctx, expr->loc, "type", inner, td_idx, mname);
            if (!is_called) return wrap_opt ? tc_flatten_opt(ctx, method) : method;
            const TcDeclRef *named = tc_expr_decl(ctx, expr);
            tc_set_expr_type(ctx, expr, method);
            TcType *rt = tc_call_value(ctx, nbuf, ctx->current_expr, method, named ? *named : (TcDeclRef){0},
                                       wrap_opt ? NULL : expected);
            return wrap_opt ? tc_flatten_opt(ctx, rt) : rt;
        }
        if (!is_called && ms[0].may_be_property) return tc_mk_unknown(ctx);
        if (is_called) {
            uint32_t nc = 0;
            nm = keep_callable(ctx, ms, nm, inner, td_idx, args, arg_count, trailers, trailer_count,
                               wrap_opt ? NULL : expected);
            if (calls_optional(ctx, expr, ms, nm, inner, td_idx, nbuf)) return tc_mk_error(ctx);
            TcSpecCand *cands = TC_SCRATCH_N(ctx, TcSpecCand, nm);
            for (uint32_t i = 0; i < nm; i++) {
                if (ms[i].kind == TC_MEM_FUNC || ms[i].kind == TC_MEM_INIT ||
                    (ms[i].kind == TC_MEM_CASE && ms[i].param_count > 0)) {
                    cands[nc] = tc_member_to_cand(ctx, &ms[i], inner, td_idx, nbuf);
                    if (ms[i].kind == TC_MEM_INIT)
                        cands[nc].ret_type = tc_init_result(ctx, cands[nc].self_type, ms[i].is_failable_init, ms[i].is_forced_init);
                    ++nc;
                } else if ((ms[i].kind == TC_MEM_VAR || ms[i].kind == TC_MEM_LET) && !nc) {
                    TcSpecCand owner = tc_member_to_cand(ctx, &ms[i], inner, td_idx, nbuf);
                    TcSubst sub = {.self_type = owner.self_type};
                    for (uint32_t g = 0; g < owner.owner_gen_param_count && g < owner.owner_type_arg_count; ++g)
                        tc_subst_add(&sub, owner.owner_gen_params[g].id, owner.owner_type_args[g]);
                    TcType *pt = tc_subst(ctx, ms[i].type ? ms[i].type : inner, &sub, 0);
                    tc_set_expr_type(ctx, expr, pt);
                    tc_record_decl(ctx, expr, owner.ref);
                    tc_name_receiver(ctx, base, owner.self_type);
                    TcType *rt = tc_call_value(ctx, nbuf, ctx->current_expr, pt, owner.ref, wrap_opt ? NULL : expected);
                    return wrap_opt ? tc_flatten_opt(ctx, rt) : rt;
                }
            }
            TcType *rt = tc_resolve_overload_call(ctx, nbuf, cands, nc, args, arg_count,
                                                  trailers, trailer_count,
                                                  wrap_opt ? NULL : expected, expr->loc);
            return wrap_opt ? tc_flatten_opt(ctx, rt) : rt;
        }
        const bool may_lack = tc_optional_requirement(ctx, ms, nm, td_idx);
        TcType *property = constrained_property(ctx, ms, nm, inner, td_idx, nbuf,
                                                wrap_opt || may_lack ? NULL : expected, expr->loc);
        if (property) {
            if (may_lack) property = tc_mk_opt(ctx, property);
            return wrap_opt ? tc_flatten_opt(ctx, property) : property;
        }
        for (uint32_t i = 0; i < nm; i++) {
            if (ms[i].kind == TC_MEM_VAR || ms[i].kind == TC_MEM_LET ||
                (ms[i].kind == TC_MEM_CASE && ms[i].param_count == 0)) {
                TcType *owner = tc_open_owner(ctx, inner, td_idx);
                TcType *mt = static_member_type(ctx, &ms[i], owner, td_idx);
                if (may_lack) mt = tc_mk_opt(ctx, mt);
                TcType *final_mt = wrap_opt ? tc_flatten_opt(ctx, mt) : mt;
                if (prefer_member_func(ctx, ms, nm, final_mt, expected)) break;
                if (expected && tc_type_has_variable(ctx, final_mt, 0)) {
                    uint32_t mark = tc_trail_mark(ctx);
                    int32_t cost = 0;
                    if (!tc_assignable(ctx, final_mt, expected, &cost)) tc_trail_rollback(ctx, mark);
                }
                tc_name_receiver(ctx, base, owner);
                tc_record_decl(ctx, expr, tc_member_ref(ctx, &ms[i]));
                return final_mt;
            }
        }
        TcType *fn = member_function(ctx, expr, ms, nm, inner, td_idx, nbuf, wrap_opt || may_lack ? NULL : expected);
        if (fn && may_lack) fn = tc_mk_opt(ctx, fn);
        if (fn) return wrap_opt ? tc_flatten_opt(ctx, fn) : fn;
    }

    /* An @isolated(any) function can be asked for the actor it runs on. */
    if (bty->kind == TC_TY_FUNC && bty->as.func.is_isolated_any && !is_called && sv_eq_cstr(mname, "isolation")) {
        StrView actor = sv_from_cstr("Actor");
        uint32_t tid = tc_find_typedef_idx(ctx, actor);
        if (tid == TC_NO_INDEX) tid = tc_sdk_find_and_register_type(ctx, sv_from_cstr("_Concurrency"), actor);
        if (tid == TC_NO_INDEX) return tc_mk_unknown(ctx);
        tc_record_decl(ctx, expr, tc_named_ref(TC_REF_PROPERTY, mname));
        return tc_mk_opt(ctx, tc_mk_nominal(ctx, sv_from_cstr("_Concurrency"), actor, NULL, 0, tid));
    }

    /* Tuple member access (.0, .1, or named .label) */
    if (bty->kind == TC_TY_TUPLE) {
        if (mname.len > 0 && isdigit((unsigned char)mname.ptr[0])) {
            uint32_t idx = 0;
            bool ok_num = true;
            for (uint32_t i = 0; i < mname.len; i++) {
                if (!isdigit((unsigned char)mname.ptr[i])) { ok_num = false; break; }
                idx = idx * 10u + (uint32_t)(mname.ptr[i] - '0');
            }
            if (ok_num && idx < bty->as.tuple.count) {
                TcType *et = bty->as.tuple.elems[idx].type;
                TcDeclRef element = tc_named_ref(TC_REF_TUPLE_ELEMENT, mname);
                element.index = idx;
                tc_record_decl(ctx, expr, element);
                if (is_called) {
                    tc_set_expr_type(ctx, expr, et);
                    et = tc_call_value(ctx, nbuf, ctx->current_expr, et, element, wrap_opt ? NULL : expected);
                }
                return wrap_opt ? tc_flatten_opt(ctx, et) : et;
            }
        }
        for (uint32_t i = 0; i < bty->as.tuple.count; i++) {
            if (sv_eq(bty->as.tuple.elems[i].label, mname)) {
                TcType *et = bty->as.tuple.elems[i].type;
                TcDeclRef element = tc_named_ref(TC_REF_TUPLE_ELEMENT, mname);
                element.index = i;
                tc_record_decl(ctx, expr, element);
                if (is_called) {
                    tc_set_expr_type(ctx, expr, et);
                    et = tc_call_value(ctx, nbuf, ctx->current_expr, et, element, wrap_opt ? NULL : expected);
                }
                return wrap_opt ? tc_flatten_opt(ctx, et) : et;
            }
        }
        tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                     "value of tuple type '%s' has no member '%s'", tc_ty_str(ctx, bty), nbuf);
        return tc_mk_error(ctx);
    }

    /* Unresolved type var: cannot know members yet */
    bty = tc_open_collection(ctx, bty);
    if (bty->kind == TC_TY_VAR) {
        if (ctx->tvars[bty->as.var.id].lit_kind == TC_LIT_INT) {
            TcType *orig_bty = bty;
            TcType *int_ty = tc_mk_int(ctx);
            bty = int_ty;
            uint32_t int_td = tc_get_type_def_for_type(ctx, int_ty);
            uint32_t int_nm = 0;
            if (int_td != TC_NO_INDEX) {
                TcMemberDef *ims = tc_all_members(ctx, int_td, mname, false, true, &int_nm);
                int_nm = tc_filter_conditional_refs(ctx, int_ty, int_td, ims, int_nm, is_called);
            }
            if (int_nm == 0) {
                TcType *dbl_ty = tc_mk_double(ctx);
                uint32_t dbl_td = tc_get_type_def_for_type(ctx, dbl_ty);
                uint32_t dbl_nm = 0;
                if (dbl_td != TC_NO_INDEX) {
                    TcMemberDef *dms = tc_all_members(ctx, dbl_td, mname, false, true, &dbl_nm);
                    dbl_nm = tc_filter_conditional_refs(ctx, dbl_ty, dbl_td, dms, dbl_nm, is_called);
                }
                if (dbl_nm > 0) {
                    (void)tc_unify(ctx, orig_bty, dbl_ty, NULL);
                    bty = dbl_ty;
                }
            }
        } else if (ctx->tvars[bty->as.var.id].lit_kind == TC_LIT_FLOAT) {
            bty = tc_mk_double(ctx);
        } else if (ctx->tvars[bty->as.var.id].lit_kind == TC_LIT_STRING) {
            bty = tc_mk_string(ctx);
        } else if (ctx->tvars[bty->as.var.id].open) {
            return tc_mk_unknown(ctx);
        } else {
            if (!ctx->silent || ctx->in_made_for) {
                tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                             "cannot infer type for member access '.%s'", nbuf);
            }
            return tc_mk_error(ctx);
        }
    }

    bty = tc_unwrap_alias(ctx, bty);
    if (!ctx->opts.image && !is_called && (sv_eq_cstr(mname, "startIndex") || sv_eq_cstr(mname, "endIndex")) &&
        tc_indexed_collection(ctx, bty, "Collection")) {
        TcType *idx = tc_project_type(ctx, bty, sv_from_cstr("Index"));
        if (idx) {
            tc_record_decl(ctx, expr, tc_named_ref(TC_REF_PROPERTY, mname));
            return wrap_opt ? tc_flatten_opt(ctx, idx) : idx;
        }
    }
    /* Apply the same element substitution to constrained parameters and
     * standard sequence wrappers. A concrete declaration takes precedence. The image has the real declarations. */
    bool generic = !ctx->opts.image && bty->kind == TC_TY_GEN_PARAM;
    bool wrapper = !ctx->opts.image && bty->kind == TC_TY_NOMINAL &&
                   bty->as.nominal.type_def_idx < ctx->typedef_count &&
                   ctx->typedefs[bty->as.nominal.type_def_idx].is_builtin &&
                   tc_check_type_conforms(ctx, bty, sv_from_cstr("Sequence"), 0);
    if (wrapper) {
        const TcTypeDef *td = &ctx->typedefs[bty->as.nominal.type_def_idx];
        for (uint32_t i = 0; i < td->member_count; ++i) {
            if (sv_eq(td->members[i].name, mname)) { wrapper = false; break; }
        }
    }
    if (wrapper || generic) {
        TcType *elem = tc_iteration_element(ctx, bty);
        if (elem) {
            bool collection = generic ? tc_gen_param_satisfies_proto(ctx, bty, "Collection")
                                      : tc_check_type_conforms(ctx, bty, sv_from_cstr("Collection"), 0);
            bool bidirectional = generic ? tc_gen_param_satisfies_proto(ctx, bty, "BidirectionalCollection")
                                         : tc_check_type_conforms(ctx, bty, sv_from_cstr("BidirectionalCollection"), 0);
            TcType *result = NULL;
            if (!is_called && collection) {
                if (sv_eq_cstr(mname, "count")) result = tc_mk_int(ctx);
                else if (sv_eq_cstr(mname, "isEmpty")) result = tc_mk_bool(ctx);
                else if (sv_eq_cstr(mname, "first") || (bidirectional && sv_eq_cstr(mname, "last")))
                    result = tc_mk_opt(ctx, elem);
            } else if (is_called && !arg_count && !trailer_count) {
                if (sv_eq_cstr(mname, "enumerated"))
                    result = tc_iteration_type(ctx, "EnumeratedSequence", bty);
                else if (sv_eq_cstr(mname, "reversed"))
                    result = bidirectional ? tc_iteration_type(ctx, "ReversedCollection", bty)
                                           : tc_mk_array(ctx, elem);
            }
            if (result) {
                tc_record_decl(ctx, expr, tc_named_ref(is_called ? TC_REF_METHOD : TC_REF_PROPERTY, mname));
                return wrap_opt ? tc_flatten_opt(ctx, result) : result;
            }
            if (is_called && (sv_eq_cstr(mname, "map") || sv_eq_cstr(mname, "compactMap") ||
                sv_eq_cstr(mname, "flatMap") || sv_eq_cstr(mname, "filter") ||
                sv_eq_cstr(mname, "allSatisfy") || sv_eq_cstr(mname, "forEach") ||
                sv_eq_cstr(mname, "sorted") || sv_eq_cstr(mname, "reduce") ||
                sv_eq_cstr(mname, "contains") || sv_eq_cstr(mname, "first") ||
                sv_eq_cstr(mname, "min") || sv_eq_cstr(mname, "max"))) {
                bool saved = ctx->in_implicit_chain_base;
                ctx->in_implicit_chain_base = false;
                result = resolve_gen_seq_member(ctx, bty, elem, mname, nbuf, expected, args,
                                                arg_count, trailers, trailer_count, wrap_opt, expr->loc);
                ctx->in_implicit_chain_base = saved;
                if (result) return result;
            }
        }
    }
    uint32_t td_idx = tc_get_type_def_for_type(ctx, bty);
    if (bty->kind == TC_TY_NOMINAL && !bty->as.nominal.module.len &&
        sv_eq_cstr(bty->as.nominal.name, "Self") &&
        ctx->cur_owner_idx < ctx->typedef_count &&
        ctx->typedefs[ctx->cur_owner_idx].part_count > 0 &&
        td_idx != ctx->cur_owner_idx) {
        const TcTypeDef *owner = &ctx->typedefs[ctx->cur_owner_idx];
        for (uint32_t i = 0; i < owner->part_count; ++i) {
            if (tc_get_type_def_for_type(ctx, owner->parts[i]) == td_idx) {
                td_idx = ctx->cur_owner_idx;
                bty = tc_mk_nominal(ctx, sv_empty(), sv_from_cstr("Self"), NULL, 0, td_idx);
                break;
            }
        }
    }
    if (td_idx == TC_NO_INDEX) {
        if (bty->kind == TC_TY_OPTIONAL) {
            tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                         "value of optional type '%s' must be unwrapped to refer to member '%s'",
                         tc_ty_str(ctx, bty), nbuf);
        } else if (bty->kind == TC_TY_ANY && (bty->exist & TC_EXIST_ANY_OBJECT)) {
            return check_any_object_member(ctx, expr, bty, mname, nbuf, expected,
                                           is_called, args, arg_count, trailers, trailer_count, wrap_opt);
        } else {
            return tc_missing_member(ctx, expr->loc, "value of type", bty, td_idx, mname);
        }
        return tc_mk_error(ctx);
    }

    uint32_t nm;
    TcMemberDef *ms = tc_all_members(ctx, td_idx, mname, false, true, &nm);
    if (base->kind == EXPR_SELF) local_actor_entries(ctx, td_idx, ms, nm);
    nm = tc_filter_conditional_refs(ctx, bty, td_idx, ms, nm, is_called);
    if (nm && !(nm = tc_usable_members(ctx, bty, ms, nm, expr->loc))) return tc_mk_error(ctx);
    if (is_called && tc_keypath_rank(ctx, bty) >= 0 &&
        arg_count == 1 && !trailer_count && !ctx->opts.image && sv_eq_cstr(mname, "appending") && sv_eq_cstr(args[0].label, "path")) {
        tc_record_decl(ctx, expr, tc_named_ref(TC_REF_METHOD, mname));
        TcType *joined = tc_append_keypath(ctx, bty, args[0].value);
        return wrap_opt ? tc_flatten_opt(ctx, joined) : joined;
    }
    bool dynamic = false;
    if (nm == 0) {
        /* A called member can be a function found in the same way. */
        TcIndexSelection chosen = {0};
        AstKeyPathComp named = {.kind = KEYPATH_MEMBER, .loc = expr->loc, .name = expr->as.member.member};
        /* `record.height = 190`: the value chooses among subscripts that differ in their result. */
        TcType *in_place = expected || !ctx->assigned || ctx->assigned->as.op_expr.lhs != expr ? expected
                                                                                              : type_alone(ctx, ctx->assigned->as.op_expr.rhs);
        TcType *value = tc_dynamic_member(ctx, bty, td_idx, &named, false, is_called,
                                          wrap_opt || is_called ? NULL : in_place, &chosen);
        if (chosen.candidate) tc_record_decl(ctx, expr, chosen.candidate->ref);
        tc_keep_dynamic(ctx, expr, expr->as.member.base, value ? chosen.made : NULL);
        if (value && (!is_called || tc_resolve(ctx, value)->kind == TC_TY_ERROR))
            return wrap_opt ? tc_flatten_opt(ctx, value) : value;
        if (value) {
            ms[0] = (TcMemberDef){.name = mname, .kind = TC_MEM_VAR, .type = value,
                                  .owner_type_idx = td_idx, .ast_decl = chosen.candidate ? chosen.candidate->declaration : NULL};
            nm = 1;
            dynamic = true;
        }
    }
    if (nm == 0) return tc_missing_member(ctx, expr->loc, "value of type", bty, td_idx, mname);
    if (!is_called && ms[0].may_be_property) return tc_mk_unknown(ctx);

    if (is_called) {
        uint32_t nc = 0;
        nm = keep_callable(ctx, ms, nm, bty, td_idx, args, arg_count, trailers, trailer_count,
                           wrap_opt ? NULL : expected);
        if (calls_optional(ctx, expr, ms, nm, bty, td_idx, nbuf)) return tc_mk_error(ctx);
        TcSpecCand *cands = TC_SCRATCH_N(ctx, TcSpecCand, nm);
        for (uint32_t i = 0; i < nm; i++) {
            if (ms[i].kind == TC_MEM_FUNC || (ms[i].kind == TC_MEM_INIT && (base->kind == EXPR_SUPER || base->kind == EXPR_SELF))) {
                cands[nc] = tc_member_to_cand(ctx, &ms[i], bty, td_idx, nbuf);
                if (base->kind == EXPR_SUPER && ms[i].kind == TC_MEM_FUNC && ctx->cur_self_type) {
                    TcType *own = tc_resolve(ctx, ctx->cur_self_type);
                    cands[nc].self_type = (ms[i].is_static && own->kind != TC_TY_METATYPE) ? tc_mk_meta(ctx, own)
                                        : (!ms[i].is_static && own->kind == TC_TY_METATYPE) ? own->as.inner
                                        : own;
                }
                nc++;
            }
        }
        tc_give_main_queue(ctx, base, cands, nc);
        /* Also allow calling a closure-typed stored property: obj.handler(x) */
        if (nc == 0) {
            for (uint32_t i = 0; i < nm; i++) {
                if (ms[i].kind == TC_MEM_VAR || ms[i].kind == TC_MEM_LET) {
                    TcSubst sub;
                    tc_receiver_subst(ctx, &sub, bty, td_idx, &ms[i]);
                    TcType *pt = tc_subst(ctx, ms[i].type, &sub, 0);
                    TcDeclRef ref = tc_member_ref(ctx, &ms[i]);
                    if (dynamic) ref.kind = TC_REF_SUBSCRIPT;
                    tc_set_expr_type(ctx, expr, pt);
                    tc_record_decl(ctx, expr, ref);
                    TcType *rt = tc_call_value(ctx, nbuf, ctx->current_expr, pt, ref, wrap_opt ? NULL : expected);
                    return wrap_opt ? tc_flatten_opt(ctx, rt) : rt;
                }
            }
        }
        if (nc == 0) {
            tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                         "member '%s' of type '%s' is not callable", nbuf, tc_ty_str(ctx, bty));
            return tc_mk_error(ctx);
        }
        bool saved_cl_chain = ctx->in_implicit_chain_base;
        ctx->in_implicit_chain_base = false;
        /* An unbound enclosing result must receive the fully lifted type. */
        bool lifted = wrap_opt && expected && tc_resolve(ctx, expected)->kind == TC_TY_VAR;
        TcType *call_exp = lifted ? NULL : expected;
        if (saved_cl_chain) {
            if (call_exp && call_exp->kind == TC_TY_VAR) {
                call_exp = NULL;
            } else if (call_exp && !resolves_as(ctx, nbuf, cands, nc, args, arg_count, trailers, trailer_count, call_exp, expr->loc)) {
                call_exp = NULL;
            }
        }
        TcType *rt = tc_resolve_overload_call(ctx, nbuf, cands, nc, args, arg_count,
                                              trailers, trailer_count,
                                              call_exp, expr->loc);
        ctx->in_implicit_chain_base = saved_cl_chain;
        return wrap_opt ? tc_flatten_opt(ctx, rt) : rt;
    }

    /* Non-call property access */
    const bool may_lack = tc_optional_requirement(ctx, ms, nm, td_idx);
    if (!may_lack) {
        TcType *dynamic_prop = dynamic_for_constrained_property(ctx, expr, ms, nm, bty, td_idx, nbuf,
                                                                expected, wrap_opt);
        if (dynamic_prop) return wrap_opt ? tc_flatten_opt(ctx, dynamic_prop) : dynamic_prop;
    }
    TcType *property = constrained_property(ctx, ms, nm, bty, td_idx, nbuf,
                                            wrap_opt || may_lack ? NULL : expected, expr->loc);
    if (property) {
        if (may_lack) property = tc_mk_opt(ctx, property);
        return wrap_opt ? tc_flatten_opt(ctx, property) : property;
    }
    for (uint32_t i = 0; i < nm; i++) {
        if (ms[i].kind == TC_MEM_VAR || ms[i].kind == TC_MEM_LET) {
            TcSubst sub;
            tc_receiver_subst(ctx, &sub, bty, td_idx, &ms[i]);
            TcType *pt = tc_subst(ctx, ms[i].type, &sub, 0);
            if (may_lack) pt = tc_mk_opt(ctx, pt);
            TcType *final_pt = wrap_opt ? tc_flatten_opt(ctx, pt) : pt;
            if (prefer_member_func(ctx, ms, nm, final_pt, expected)) break;
            tc_record_decl(ctx, expr, tc_member_ref(ctx, &ms[i]));
            return final_pt;
        }
    }
    /* Method referenced as first-class function value */
    TcType *fn = member_function(ctx, expr, ms, nm, bty, td_idx, nbuf, wrap_opt || may_lack ? NULL : expected);
    if (fn && may_lack) fn = tc_mk_opt(ctx, fn);
    if (fn) return wrap_opt ? tc_flatten_opt(ctx, fn) : fn;
    return tc_mk_error(ctx);
}

static bool single_expr_closure_on_open_range(const TcContext *ctx, const TcType *bty, StrView mname,
                                                const AstCallArg *args, uint32_t arg_count,
                                                const AstTrailingClosure *trailers, uint32_t trailer_count) {
    if (!bty || bty->kind != TC_TY_NOMINAL || bty->as.nominal.type_arg_count != 1) return false;
    if (!sv_eq_cstr(bty->as.nominal.name, "Range") && !sv_eq_cstr(bty->as.nominal.name, "ClosedRange")) return false;
    const TcType *bound = tc_resolve((TcContext *)ctx, bty->as.nominal.type_args[0]);
    if (bound->kind != TC_TY_VAR || ctx->tvars[bound->as.var.id].lit_kind != TC_LIT_INT) return false;
    if (!sv_eq_cstr(mname, "map") && !sv_eq_cstr(mname, "compactMap") && !sv_eq_cstr(mname, "flatMap")) return false;
    bool saw_closure = false;
    for (uint32_t i = 0; i < arg_count + trailer_count; ++i) {
        const AstExpr *c = i < arg_count ? args[i].value : trailers[i - arg_count].closure;
        if (!c || c->kind != EXPR_CLOSURE) continue;
        saw_closure = true;
        if (c->as.closure.body_count != 1) return false;
        const AstStmt *s = c->as.closure.body[0];
        if (!s || (s->kind != STMT_EXPR && s->kind != STMT_RETURN)) return false;
    }
    return saw_closure;
}

static TcType *check_member_access(TcContext *ctx, const AstExpr *expr, TcType *expected,
                                   bool is_called, const AstCallArg *args, uint32_t arg_count,
                                   const AstTrailingClosure *trailers, uint32_t trailer_count) {
    return check_member_access_step(ctx, expr, expected, is_called, args, arg_count,
                                    trailers, trailer_count, false);
}

static TcType *check_subscript_expr(TcContext *ctx, const AstExpr *expr, TcType *expected,
                                     bool continuing) {
    const AstExpr *receiver = expr->as.call.callee;
    bool optional = receiver->kind == EXPR_OPTIONAL_CHAIN;
    bool wrap_opt = !continuing && tc_expr_has_optional_chain(ctx, receiver);
    if (optional) receiver = receiver->as.unary.inner;
    /* An unbound enclosing result must receive the fully lifted type. */
    if (wrap_opt && expected && tc_resolve(ctx, expected)->kind == TC_TY_VAR) expected = NULL;

    /* Literal receivers can use their subscript's contextual result to
     * resolve empty collections and unqualified element expressions. */
    TcType *hint = NULL;
    TcType *index = NULL;
    if (expected) {
        TcType *result = tc_unwrap_alias(ctx, tc_resolve(ctx, expected));
        if (receiver->kind == EXPR_ARRAY && expr->as.call.arg_count == 1 &&
            !expr->as.call.args[0].label.len) {
            /* Distinguish an array of slices from a slice of an array.
             * The latter supplies only its element as the literal hint. */
            if (tc_unbounded_range_arg(expr->as.call.args, 1)) {
                if (result->kind == TC_TY_NOMINAL && result->as.nominal.type_arg_count == 1 &&
                    sv_eq_cstr(result->as.nominal.name, "ArraySlice"))
                    hint = tc_mk_array(ctx, result->as.nominal.type_args[0]);
            } else {
                index = tc_collection_position(ctx, expr->as.call.args[0].value, tc_mk_int(ctx));
                if (!tc_binary_range_bound(ctx, tc_resolve(ctx, index))) hint = tc_mk_array(ctx, result);
                else if (result->kind == TC_TY_NOMINAL && result->as.nominal.type_arg_count == 1 &&
                         sv_eq_cstr(result->as.nominal.name, "ArraySlice"))
                    hint = tc_mk_array(ctx, result->as.nominal.type_args[0]);
            }
        } else if (receiver->kind == EXPR_DICT && expr->as.call.arg_count &&
                   !expr->as.call.args[0].label.len && result->kind != TC_TY_VAR) {
            if (expr->as.call.arg_count == 1 && result->kind == TC_TY_OPTIONAL)
                result = result->as.inner;
            hint = tc_mk_dict(ctx, tc_mk_tvar(ctx, TC_LIT_NONE, false), result);
        } else if (tc_expr_starts_with_implicit_member(receiver)) {
            hint = result;
        }
    }
    bool saved_chain = ctx->in_implicit_chain_base;
    if (tc_expr_starts_with_implicit_member(receiver)) ctx->in_implicit_chain_base = true;
    const AstExpr *outer_use = ctx->member_of;
    bool outer_needs_opt = ctx->member_of_needs_opt;
    ctx->member_of_needs_opt = false;
    ctx->member_of = expr;
    TcType *base = check_chain_base(ctx, receiver, hint);
    ctx->member_of = outer_use;
    ctx->member_of_needs_opt = outer_needs_opt;
    ctx->in_implicit_chain_base = saved_chain;
    base = tc_unwrap_alias(ctx, tc_resolve(ctx, base));
    if (base->kind == TC_TY_VAR && ctx->tvars[base->as.var.id].lit_kind == TC_LIT_STRING) {
        if (!tc_unify(ctx, base, tc_mk_string(ctx), NULL)) return tc_mk_error(ctx);
        base = tc_resolve(ctx, base);
    }
    if (base->kind == TC_TY_VAR && (ctx->tvars[base->as.var.id].lit_kind == TC_LIT_INT ||
                                    ctx->tvars[base->as.var.id].lit_kind == TC_LIT_FLOAT)) {
        tc_default_literal(ctx, base->as.var.id, receiver->loc); /* a member is looked up in one type */
        base = tc_resolve(ctx, base);
    }
    base = tc_open_collection(ctx, base);
    if (base->kind == TC_TY_ERROR) return tc_mk_error(ctx);
    if (optional) {
        if (base->kind != TC_TY_OPTIONAL) {
            tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                         "cannot use optional chaining on non-optional value of type '%s'", tc_ty_str(ctx, base));
            return tc_mk_error(ctx);
        }
        base = tc_unwrap_alias(ctx, tc_resolve(ctx, base->as.inner));
        tc_set_expr_type(ctx, expr->as.call.callee, base);
    } else {
        base = tc_force_implicit(ctx, base);
    }
    /* Universal KeyPath subscript: base[keyPath: kp] */
    if (expr->as.call.arg_count == 1 &&
        sv_eq_cstr(expr->as.call.args[0].label, "keyPath")) {
        TcType *declared = tc_declared_subscript(ctx, base, expr->as.call.args, 1, expr->loc,
                                                 expected, NULL, true);
        if (declared) return wrap_opt ? tc_flatten_opt(ctx, declared) : declared;
        /* No library declares this one. Its name says so to who asks. */
        tc_record_decl(ctx, expr, tc_named_ref(TC_REF_SUBSCRIPT, sv_from_cstr("keyPath")));
        /* What the place wants is a matter of the value: `print(x[keyPath: p])` does not want a key path to an Any. */
        TcType *kp_hint = tc_mk_keypath_type(ctx, "KeyPath", base, tc_mk_tvar(ctx, TC_LIT_NONE, false));
        const AstExpr *applied = ctx->applied_path;
        ctx->applied_path = tc_unwrap_parens(expr->as.call.args[0].value);
        /* Only where the path leaves a choice, as between two subscripts, does the place decide. */
        if (expected && !tc_try_context(ctx, ctx->applied_path, kp_hint)) {
            TcType *wanted = tc_mk_keypath_type(ctx, "KeyPath", base, expected);
            if (tc_try_context(ctx, ctx->applied_path, wanted)) kp_hint = wanted;
        }
        TcType *kp_ty = tc_check_expr(ctx, expr->as.call.args[0].value, kp_hint, false);
        ctx->applied_path = applied;
        kp_ty = tc_keypath_class(ctx, kp_ty);
        if (kp_ty->kind == TC_TY_ERROR) return tc_mk_error(ctx);
        int rank = tc_keypath_rank(ctx, kp_ty);
        if (rank < 0) {
            tc_diag_emit(ctx, TC_DIAG_ERROR, expr->as.call.args[0].value->loc,
                         "cannot convert value of type '%s' to expected argument type 'KeyPath<%s, _>'",
                         tc_ty_str(ctx, kp_ty), tc_ty_str(ctx, base));
            return tc_mk_error(ctx);
        }
        if (rank == 0) { /* AnyKeyPath */
            return wrap_opt ? tc_flatten_opt(ctx, tc_mk_opt(ctx, tc_mk_any(ctx))) : tc_mk_opt(ctx, tc_mk_any(ctx));
        }
        if (kp_ty->as.nominal.type_arg_count >= 1) {
            int32_t c = 0;
            if (!tc_assignable(ctx, base, kp_ty->as.nominal.type_args[0], &c)) {
                tc_diag_emit(ctx, TC_DIAG_ERROR, expr->as.call.args[0].value->loc,
                             "key path value type '%s' cannot be converted to contextual base type '%s'",
                             tc_ty_str(ctx, kp_ty->as.nominal.type_args[0]), tc_ty_str(ctx, base));
                return tc_mk_error(ctx);
            }
        }
        if (rank == 1) { /* PartialKeyPath<Root> */
            return wrap_opt ? tc_flatten_opt(ctx, tc_mk_any(ctx)) : tc_mk_any(ctx);
        }
        TcType *vty = (kp_ty->as.nominal.type_arg_count >= 2)
            ? kp_ty->as.nominal.type_args[1] : tc_mk_any(ctx);
        return wrap_opt ? tc_flatten_opt(ctx, vty) : vty;
    }

    TcIndexSelection chosen = {0};
    TcType *value = tc_dynamic_subscript(ctx, base, expr->as.call.args, expr->as.call.arg_count, expr->loc,
                                         wrap_opt ? NULL : expected, &chosen);
    if (chosen.candidate) tc_record_decl(ctx, expr, chosen.candidate->ref);
    tc_keep_dynamic(ctx, expr, expr->as.call.callee, value ? chosen.made : NULL);
    if (!value) {
        value = tc_indexed_value(ctx, base, expr->as.call.args, expr->as.call.arg_count,
                                 expr->loc, expected, index, NULL);
        if (!expected && !wrap_opt && ctx->assigned && ctx->assigned->as.op_expr.lhs == expr &&
            sv_eq_cstr(ctx->assigned->as.op_expr.op, "=")) {
            TcType *rhs = type_alone(ctx, ctx->assigned->as.op_expr.rhs);
            TcType *cur = value ? tc_unwrap_alias(ctx, tc_resolve(ctx, value)) : NULL;
            rhs = rhs ? tc_unwrap_alias(ctx, tc_resolve(ctx, rhs)) : NULL;
            int32_t cost = 0;
            if (rhs && rhs->kind != TC_TY_ERROR && rhs->kind != TC_TY_VAR && !tc_type_has_unknown(ctx, rhs, 0) &&
                cur && cur->kind != TC_TY_ERROR && cur->kind != TC_TY_VAR && !tc_type_has_unknown(ctx, cur, 0) &&
                !tc_assignable(ctx, rhs, cur, &cost)) {
                uint32_t mark = tc_trail_mark(ctx);
                bool silent = ctx->silent, failed = ctx->spec_had_error;
                int32_t scost = ctx->spec_cost;
                uint32_t dots = ctx->dot_resolutions, overloads = ctx->overload_resolutions;
                ctx->silent = true;
                ctx->spec_had_error = false;
                TcType *alt = tc_indexed_value(ctx, base, expr->as.call.args, expr->as.call.arg_count,
                                               expr->loc, rhs, index, NULL);
                TcType *alt_r = alt ? tc_unwrap_alias(ctx, tc_resolve(ctx, alt)) : NULL;
                int32_t acost = 0;
                bool ok = !ctx->spec_had_error && alt_r && alt_r->kind != TC_TY_ERROR &&
                          tc_assignable(ctx, rhs, alt_r, &acost);
                tc_trail_rollback(ctx, mark);
                ctx->silent = silent;
                ctx->spec_had_error = failed;
                ctx->spec_cost = scost;
                ctx->dot_resolutions = dots;
                ctx->overload_resolutions = overloads;
                if (ok) {
                    value = tc_indexed_value(ctx, base, expr->as.call.args, expr->as.call.arg_count,
                                             expr->loc, rhs, index, NULL);
                }
            }
        }
    }
    if (tc_resolve(ctx, value)->kind != TC_TY_ERROR) tc_record_library_subscript(ctx, expr, base, value);
    return wrap_opt ? tc_flatten_opt(ctx, value) : value;
}

/* A resolved call has given its callee the type of the function. */
static void set_callee_type(TcContext *ctx, const AstExpr *callee, TcType *result) {
    const TcExprMapSlot *slot = ctx->silent ? NULL : tc_expr_slot(ctx, callee);
    TcType *known = slot && slot->val && slot->decl ? slot->val : result;
    tc_set_expr_type(ctx, callee, known);
}

/* A chain can fail before accessing a nonoptional member, or the member
 * itself may be optional. Keep those distinct until the final projection.
 * Intermediate queries still expose the lifted type of the prefix. */
static TcType *check_chain_base(TcContext *ctx, const AstExpr *expr, TcType *hint) {
    if (!tc_expr_has_optional_chain(ctx, expr)) return tc_check_expr(ctx, expr, hint, false);
    if (expr->kind == EXPR_OPTIONAL_CHAIN) {
        /* `list.first??.name`: the second mark works on the value behind the first one. */
        TcType *whole = tc_unwrap_alias(ctx, tc_resolve(ctx, check_chain_base(ctx, expr->as.unary.inner, NULL)));
        if (whole->kind == TC_TY_ERROR) {
            tc_set_expr_type(ctx, expr, tc_mk_error(ctx));
            return tc_mk_error(ctx);
        }
        if (whole->kind != TC_TY_OPTIONAL) {
            tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                         "cannot use optional chaining on non-optional value of type '%s'",
                         tc_ty_str(ctx, whole));
            tc_set_expr_type(ctx, expr, tc_mk_error(ctx));
            return tc_mk_error(ctx);
        }
        TcType *value = tc_unwrap_alias(ctx, tc_resolve(ctx, whole->as.inner));
        tc_set_expr_type(ctx, expr, value);
        return value;
    }
    if (expr->kind == EXPR_FORCE_UNWRAP) {
        /* `a?.b!.c`: `!` force-unwraps the step's optional while the enclosing chain keeps Optional. */
        TcType *whole = tc_unwrap_alias(ctx, tc_resolve(ctx, check_chain_base(ctx, expr->as.unary.inner, NULL)));
        if (whole->kind == TC_TY_ERROR) {
            tc_set_expr_type(ctx, expr, tc_mk_error(ctx));
            return tc_mk_error(ctx);
        }
        if (whole->kind != TC_TY_OPTIONAL) {
            tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                         "cannot force unwrap value of non-optional type '%s'",
                         tc_ty_str(ctx, whole));
            tc_set_expr_type(ctx, expr, tc_mk_error(ctx));
            return tc_mk_error(ctx);
        }
        TcType *value = tc_unwrap_alias(ctx, tc_resolve(ctx, whole->as.inner));
        tc_set_expr_type(ctx, expr, tc_flatten_opt(ctx, value));
        return value;
    }
    bool member_call = expr->kind == EXPR_CALL && expr->as.call.callee->kind == EXPR_MEMBER;
    if (expr->kind == EXPR_CALL && !member_call) {
        const AstExpr *outer = ctx->inner_call;
        ctx->inner_call = expr;
        TcType *given = tc_check_expr(ctx, expr, NULL, false);
        ctx->inner_call = outer;
        tc_set_expr_type(ctx, expr, tc_flatten_opt(ctx, given));
        return given;
    }
    if (expr->kind != EXPR_MEMBER && expr->kind != EXPR_SUBSCRIPT && !member_call)
        return tc_check_expr(ctx, expr, hint, false);

    const AstExpr *parent = ctx->current_expr;
    uint32_t errors = ctx->error_count;
    ctx->current_expr = expr;
    TcType *raw;
    if (expr->kind == EXPR_SUBSCRIPT) {
        raw = check_subscript_expr(ctx, expr, hint, true);
    } else if (member_call) {
        raw = check_member_access_step(ctx, expr->as.call.callee, hint, true, expr->as.call.args,
                                       expr->as.call.arg_count, expr->as.call.trailers,
                                       expr->as.call.trailer_count, true);
    } else {
        raw = check_member_access_step(ctx, expr, hint, false, NULL, 0, NULL, 0, true);
    }
    ctx->current_expr = parent;
    tc_check_skipped_args(ctx, expr, errors);
    raw = tc_apply_body_eqs(ctx, raw);
    TcType *lifted = tc_flatten_opt(ctx, raw);
    if (member_call) set_callee_type(ctx, expr->as.call.callee, lifted);
    tc_set_expr_type(ctx, expr, lifted);
    if (!ctx->silent && tc_resolve(ctx, raw)->kind == TC_TY_ERROR) tc_check_unvisited(ctx, expr);
    return raw;
}

static const AstExpr *in_parentheses(const AstExpr *e) {
    while (e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1) e = e->as.tuple.elems[0].value;
    return e;
}

typedef enum OwnType { TYPE_OF_PLACE, OWN_TYPE, NOT_MEASURED } OwnType;

/* An init of a type without type arguments makes that type, whatever the place wants. */
static bool names_plain_type(TcContext *ctx, const AstExpr *call) {
    TcType *made = tc_expr_type(ctx, call);
    made = made ? tc_unwrap_alias(ctx, tc_resolve(ctx, made)) : NULL;
    if (made && made->kind == TC_TY_OPTIONAL) made = tc_unwrap_alias(ctx, tc_resolve(ctx, made->as.inner));
    return made && (made->kind == TC_TY_PRIM || (made->kind == TC_TY_NOMINAL && !made->as.nominal.type_arg_count));
}

/* Whether the type of a value follows from the value alone, before the place around it is looked at. */
static OwnType own_type_of(TcContext *ctx, const AstExpr *e) {
    e = in_parentheses(e);
    if (tc_expr_starts_with_implicit_member(e)) return TYPE_OF_PLACE;
    const TcDeclRef *ref = tc_expr_decl(ctx, e);
    switch (e->kind) {
        case EXPR_INT: case EXPR_FLOAT: case EXPR_STRING: case EXPR_STRING_INTERP: case EXPR_BOOL: case EXPR_NIL:
        case EXPR_ARRAY: case EXPR_DICT: return TYPE_OF_PLACE;
        case EXPR_IDENT: case EXPR_MEMBER:
            return ref ? (ref->kind == TC_REF_VAR || ref->kind == TC_REF_PROPERTY || ref->kind == TC_REF_TUPLE_ELEMENT
                          ? OWN_TYPE : NOT_MEASURED)
                       : (ctx->silent ? OWN_TYPE : NOT_MEASURED);
        case EXPR_SELF: case EXPR_SUBSCRIPT: case EXPR_CAST: case EXPR_BINARY: return OWN_TYPE;
        case EXPR_PREFIX: {
            const AstExpr *x = e->as.op_expr.rhs ? e->as.op_expr.rhs : e->as.op_expr.lhs;
            return x->kind == EXPR_INT || x->kind == EXPR_FLOAT ? TYPE_OF_PLACE : OWN_TYPE;
        }
        case EXPR_FORCE_UNWRAP: case EXPR_OPTIONAL_CHAIN: case EXPR_AWAIT:
            return own_type_of(ctx, e->as.unary.inner);
        case EXPR_TRY: return own_type_of(ctx, e->as.try_expr.expr);
        case EXPR_TUPLE:
            for (uint32_t i = 0; i < e->as.tuple.elem_count; ++i)
                if (own_type_of(ctx, e->as.tuple.elems[i].value) != OWN_TYPE) return NOT_MEASURED;
            return OWN_TYPE;
        case EXPR_TERNARY: {
            OwnType yes = own_type_of(ctx, e->as.ternary.then_expr), no = own_type_of(ctx, e->as.ternary.else_expr);
            return yes == NOT_MEASURED || no == NOT_MEASURED ? NOT_MEASURED : yes == OWN_TYPE ? yes : no;
        }
        case EXPR_CALL:
            if (ref && ref->kind == TC_REF_INIT) return names_plain_type(ctx, e) ? OWN_TYPE : NOT_MEASURED;
            /* `gen(x)` takes the type of the place, but `x.map { .. }` has one of its own. */
            if (!ref && ctx->silent) {
                TcType *alone = type_alone(ctx, e);
                return alone && !tc_type_has_variable(ctx, alone, 0) && !tc_type_has_unknown(ctx, alone, 0) ? OWN_TYPE : NOT_MEASURED;
            }
            return ref && (ref->kind == TC_REF_FUNC || ref->kind == TC_REF_METHOD || ref->kind == TC_REF_VAR ||
                           ref->kind == TC_REF_PROPERTY) && !ref->generic_count ? OWN_TYPE : NOT_MEASURED;
        default: return NOT_MEASURED;
    }
}

/* `c ? x : nil` where the place has two Optionals or more. The nil has the Optionals of x if x has a type of its own,
 * so it ends up inside of the others; else it is the nil of the place. `.none` does so beside an Optional only.
 * NULL: this is no such choice. */
static TcType *nil_beside_value(TcContext *ctx, const AstExpr *value, const AstExpr *other, TcType *type, TcType *place) {
    type = tc_unwrap_alias(ctx, tc_resolve(ctx, type));
    if (type->kind == TC_TY_ERROR || type->kind == TC_TY_VAR) return place;
    TcType *x = type, *wanted = tc_unwrap_alias(ctx, tc_resolve(ctx, place));
    while (x->kind == TC_TY_OPTIONAL) x = tc_unwrap_alias(ctx, tc_resolve(ctx, x->as.inner));
    while (wanted->kind == TC_TY_OPTIONAL) wanted = tc_unwrap_alias(ctx, tc_resolve(ctx, wanted->as.inner));
    const OwnType own = own_type_of(ctx, value);
    if (own == TYPE_OF_PLACE || !tc_type_same(ctx, x, wanted)) return place;
    if (own == NOT_MEASURED) return tc_mk_error(ctx);
    return in_parentheses(other)->kind == EXPR_NIL ? tc_flatten_opt(ctx, type) : type->kind == TC_TY_OPTIONAL ? type : place;
}

static bool is_doubly_optional(TcContext *ctx, TcType *type) {
    type = type ? tc_unwrap_alias(ctx, tc_resolve(ctx, type)) : NULL;
    if (!type || type->kind != TC_TY_OPTIONAL) return false;
    return tc_unwrap_alias(ctx, tc_resolve(ctx, type->as.inner))->kind == TC_TY_OPTIONAL;
}

/* `nil` or `.none`. */
static bool is_bare(const AstExpr *e) {
    e = in_parentheses(e);
    return e->kind == EXPR_NIL || e->kind == EXPR_IMPLICIT_MEMBER;
}

/* In a ternary or collection, delay elements that need their sibling's
 * context. This also applies when the shorthand is nested in a tuple. */
static bool needs_sibling_context(const AstExpr *e, unsigned depth) {
    if (!e || depth > 32) return false;
    if (tc_expr_starts_with_implicit_member(e)) return true;
    if (e->kind == EXPR_KEYPATH) return !e->as.keypath.root_type;
    if (e->kind == EXPR_CLOSURE) return tc_closure_lacks_types(e);
    if (e->kind == EXPR_ARRAY) {
        if (!e->as.array.elem_count) return true;
        for (uint32_t i = 0; i < e->as.array.elem_count; ++i)
            if (needs_sibling_context(e->as.array.elems[i], depth + 1)) return true;
    } else if (e->kind == EXPR_TUPLE) {
        for (uint32_t i = 0; i < e->as.tuple.elem_count; ++i)
            if (needs_sibling_context(e->as.tuple.elems[i].value, depth + 1)) return true;
    } else if (e->kind == EXPR_DICT) {
        if (!e->as.dict.elem_count) return true;
        for (uint32_t i = 0; i < e->as.dict.elem_count; ++i)
            if (needs_sibling_context(e->as.dict.elems[i].key, depth + 1) ||
                needs_sibling_context(e->as.dict.elems[i].value, depth + 1)) return true;
    } else if (e->kind == EXPR_STRING_INTERP) {
        return tc_awaits_context(e, depth);
    } else if (e->kind == EXPR_PREFIX) {
        return needs_sibling_context(e->as.op_expr.rhs, depth + 1);
    } else if (e->kind == EXPR_TERNARY) {
        /* A branch that names its type gives it to the other one. */
        const AstExpr *yes = e->as.ternary.then_expr, *no = e->as.ternary.else_expr;
        bool a = needs_sibling_context(yes, depth + 1), b = needs_sibling_context(no, depth + 1);
        return (a && (b || no->kind == EXPR_NIL)) || (b && yes->kind == EXPR_NIL);
    }
    return false;
}

/* Any, or an NSDictionary or CFArray, takes a literal of values that have
 * nothing in common. */
static TcType *mixed_elements(TcContext *ctx, TcType *expected) {
    if (!expected) return NULL;
    TcType *type = tc_unwrap_alias(ctx, tc_resolve(ctx, expected));
    if (type->kind == TC_TY_OPTIONAL) type = tc_unwrap_alias(ctx, tc_resolve(ctx, type->as.inner));
    if (type->kind == TC_TY_ERROR) return type;
    bool boxed = type->kind == TC_TY_ANY || (type->kind == TC_TY_NOMINAL && type->as.nominal.type_def_idx < ctx->typedef_count &&
        !ctx->typedefs[type->as.nominal.type_def_idx].ast_decl && ctx->typedefs[type->as.nominal.type_def_idx].kind == TC_NOM_CLASS);
    return boxed ? tc_mk_any(ctx) : NULL;
}

/* The same holds for the literals inside such a literal. */
static TcType *nested_context(const AstExpr *item, TcType *any) {
    return any && any->kind == TC_TY_ANY && (item->kind == EXPR_ARRAY || item->kind == EXPR_DICT) ? any : NULL;
}

/* Whether a value fits among the elements of a literal. When nothing `fixed` their type, that
 * becomes one which covers the value too: a shared one, or else what `any` says. Without that it is
 * Any, which has to be written out where the literal is the whole initial value. */
static bool fits_elements(TcContext *ctx, const AstExpr *literal, const AstExpr *item, TcType *value, TcType **element, bool fixed,
                          TcType *any) {
    int32_t cost = 0;
    if (fixed) {
        if (!tc_assignable(ctx, value, *element, &cost)) return false;
        /* Each element counts between two overloads; a long literal must not run out of the number. */
        if (ctx->opts.image && ctx->spec_cost < 1 << 28) ctx->spec_cost += cost;
        return true;
    }
    /* A closure without attributes beside a function whose type is written: nothing is left to say about it (measured). */
    const TcType *before = tc_unwrap_alias(ctx, tc_resolve(ctx, *element));
    TcType *made = tc_resolve(ctx, value);
    item = tc_unwrap_parens(item);
    if (item->kind == EXPR_CLOSURE && !item->as.closure.attrs.count && made->kind == TC_TY_FUNC && before->kind == TC_TY_FUNC &&
        before->as.func.is_written) {
        value = ARENA_ALLOC(&ctx->arena, TcType);
        *value = *made;
        value->as.func.is_written = true;
    }
    if (tc_join_element(ctx, element, value)) return true;
    if (!any && literal == ctx->whole_value) {
        tc_diag_emit(ctx, TC_DIAG_ERROR, literal->loc,
                     "heterogeneous collection literal could only be inferred to a collection of 'Any'; "
                     "add an explicit type annotation if this is intentional");
        /* One message is enough for the literal. */
        ctx->whole_value = NULL;
    }
    *element = any ? any : tc_mk_any(ctx);
    return true;
}

/* When an unannotated collection literal widens to Any or Any?, charge each element
 * the same conversion cost it pays under an explicit Any/Any? contextual type so
 * generic Sequence overloads cannot undercut concrete [Any] / [K: Any] overloads. */
static void charge_widened_any(TcContext *ctx, TcType *element, TcType *const *items, uint32_t count) {
    if (!ctx->opts.image || !element || !items || !count) return;
    TcType *target = tc_unwrap_alias(ctx, tc_resolve(ctx, element));
    TcType *base = target->kind == TC_TY_OPTIONAL ? tc_unwrap_alias(ctx, tc_resolve(ctx, target->as.inner)) : target;
    if (base->kind != TC_TY_ANY) return;
    for (uint32_t i = 0; i < count && ctx->spec_cost < 1 << 28; ++i) {
        if (!items[i]) continue;
        TcType *it = tc_resolve(ctx, items[i]);
        if (it->kind == TC_TY_ERROR || it->kind == TC_TY_ANY) continue;
        uint32_t mark = tc_trail_mark(ctx);
        int32_t cost = 0;
        if (tc_assignable(ctx, it, target, &cost)) ctx->spec_cost += cost;
        tc_trail_rollback(ctx, mark);
    }
}

/* Whether a call or a closure has something that only the type of its siblings can settle, as the
 * second one in [Pair(1, Unit.metre), Pair(2, .foot)] or in [Int?.some, { _ in nil }]. */
static bool fails_alone(TcContext *ctx, const AstExpr *e) {
    /* A generic parameter can occur only in the result, even if all
     * arguments have types of their own. Probe the whole call. */
    return ctx->opts.image && (e->kind == EXPR_CALL || e->kind == EXPR_CLOSURE) && !tc_try_context(ctx, e, NULL);
}

static bool is_existential(TcContext *ctx, TcType *type) {
    type = tc_unwrap_alias(ctx, tc_resolve(ctx, type));
    return type->kind == TC_TY_NOMINAL && type->as.nominal.type_def_idx < ctx->typedef_count &&
           ctx->typedefs[type->as.nominal.type_def_idx].kind == TC_NOM_PROTOCOL;
}

/* The type that e has in this context, or NULL if it does not fit. Nothing is
 * reported or kept. */
static TcType *try_context(TcContext *ctx, const AstExpr *e, TcType *context, const AstExpr *sibling, bool keep_bindings) {
    bool silent = ctx->silent, failed = ctx->spec_had_error;
    int32_t cost = ctx->spec_cost;
    uint32_t mark = tc_trail_mark(ctx), vars = ctx->tvar_count;
    uint32_t dots = ctx->dot_resolutions, overloads = ctx->overload_resolutions;
    ctx->silent = true;
    ctx->spec_had_error = false;
    const AstExpr *outer = ctx->branch_call;
    if (sibling) ctx->branch_call = e;
    TcType *type = tc_check_expr(ctx, e, context, false);
    ctx->branch_call = outer;
    /* The branches can determine complementary arguments of a single
     * generic result. Only keep a type when the trial leaves no holes. */
    if (sibling) {
        TcType *other = !ctx->spec_had_error && type && tc_type_has_variable(ctx, type, 0)
                      ? tc_check_expr(ctx, sibling, type, false) : NULL;
        type = other && !ctx->spec_had_error && tc_unify(ctx, type, other, NULL) ? without_variables(ctx, type) : NULL;
    }
    if (ctx->spec_had_error) type = NULL;
    else if (keep_bindings && type) type = with_bindings(ctx, type);
    tc_trail_rollback(ctx, mark);
    if (!type || !tc_type_has_variable(ctx, type, 0)) tc_drop_tvars(ctx, vars);
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    ctx->spec_cost = cost;
    ctx->dot_resolutions = dots;
    ctx->overload_resolutions = overloads;
    return type;
}

TcType *tc_try_context(TcContext *ctx, const AstExpr *e, TcType *context) {
    return try_context(ctx, e, context, NULL, false);
}

static bool fits_place(TcContext *ctx, const AstExpr *value, TcType *place) {
    TcType *t = tc_try_context(ctx, value, place);
    const uint32_t mark = tc_trail_mark(ctx);
    int32_t cost = 0;
    const bool fits = t && t->kind != TC_TY_ERROR && tc_assignable(ctx, t, place, &cost);
    tc_trail_rollback(ctx, mark);
    return fits;
}

/* The type of a place that several subscript(dynamicMember:) can give, and through which it was found. NULL: it is none. */
static TcType *place_type(TcContext *ctx, const AstExpr *place, const TcDynamicChoice **chosen) {
    const TcDynamicChoice **outer = ctx->dynamic_chosen;
    *chosen = NULL;
    ctx->dynamic_chosen = chosen;
    TcType *t = type_alone(ctx, place);
    ctx->dynamic_chosen = outer;
    if (!t) return NULL;
    return tc_expr_has_optional_chain(ctx, place) ? chain_payload(ctx, place, t) : t;
}

/* Leaves out one of the choices after the other, the innermost first, until the place takes the value. Then
 * `ctx->dynamic_skipped` holds those that are left out. */
static bool find_place(TcContext *ctx, const AstExpr *place, const AstExpr *value, const TcDynamicChoice *chosen) {
    const TcDynamicChoice *skipped = ctx->dynamic_skipped;
    unsigned deepest = 0;
    for (const TcDynamicChoice *c = chosen; c; c = c->next) if (c->depth > deepest) deepest = c->depth;
    for (unsigned depth = deepest; depth; --depth) {
        for (const TcDynamicChoice *c = chosen; c; c = c->next) {
            if (c->depth != depth) continue;
            TcDynamicChoice *without = ARENA_ALLOC(&ctx->arena, TcDynamicChoice);
            const TcDynamicChoice *next;
            *without = *c;
            without->next = skipped;
            ctx->dynamic_skipped = without;
            TcType *t = place_type(ctx, place, &next);
            if (t && (fits_place(ctx, value, t) || find_place(ctx, place, value, next))) return true;
        }
    }
    ctx->dynamic_skipped = skipped;
    return false;
}

/* `container.font = value` where several subscript(dynamicMember:) have a member of that name, each of another type: the
 * place is the best of those that take the value (measured). In `a?.font` it is no Optional for the chain. `chosen`: what
 * `found` was found through. */
static TcType *place_for_value(TcContext *ctx, const AstExpr *place, const AstExpr *value, TcType *found,
                               const TcDynamicChoice *chosen) {
    const TcDynamicChoice *outer = ctx->dynamic_skipped;
    if (tc_expr_has_optional_chain(ctx, place)) found = chain_payload(ctx, place, found);
    TcType *other = !fits_place(ctx, value, found) && find_place(ctx, place, value, chosen) ? tc_check_expr(ctx, place, NULL, true) : NULL;
    if (other && tc_expr_has_optional_chain(ctx, place)) other = chain_payload(ctx, place, other);
    ctx->dynamic_skipped = outer;
    return other;
}

static const AstExpr *in_parens(const AstExpr *e) {
    while (e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1 && !e->as.tuple.elems[0].label.len) e = e->as.tuple.elems[0].value;
    return e;
}

/* A literal, also one behind a minus. */
static bool is_literal_value(const AstExpr *e) {
    e = in_parens(e);
    if (e->kind == EXPR_PREFIX && sv_eq_cstr(e->as.op_expr.op, "-")) {
        const AstExpr *number = in_parens(e->as.op_expr.rhs);
        return number->kind == EXPR_INT || number->kind == EXPR_FLOAT;
    }
    return e->kind == EXPR_INT || e->kind == EXPR_FLOAT || e->kind == EXPR_STRING || e->kind == EXPR_STRING_INTERP ||
           e->kind == EXPR_BOOL || e->kind == EXPR_ARRAY || e->kind == EXPR_DICT;
}

/* The type of this value can follow from the place, as those of `1 + 2` and `make(1)` can. */
static bool has_open_literal(const AstExpr *e) {
    e = in_parens(e);
    if (is_literal_value(e) || e->kind == EXPR_NIL) return true;
    if (e->kind == EXPR_BINARY) return has_open_literal(e->as.op_expr.lhs) || has_open_literal(e->as.op_expr.rhs);
    if (e->kind == EXPR_PREFIX || e->kind == EXPR_POSTFIX) {
        const AstExpr *side = e->kind == EXPR_PREFIX ? e->as.op_expr.rhs : e->as.op_expr.lhs;
        return side && has_open_literal(side);
    }
    if (e->kind == EXPR_CALL) {
        for (uint32_t i = 0; i < e->as.call.arg_count; ++i)
            if (e->as.call.args[i].value && has_open_literal(e->as.call.args[i].value)) return true;
    }
    return false;
}

static bool has_kind(const TcType *a, const TcType *b, TcTypeKind kind) { return a->kind == kind && b->kind == kind; }

/* Whether a literal can be written where a value of this type is wanted. */
static bool can_be(TcContext *ctx, const AstExpr *literal, TcType *type) {
    TcType *own = tc_try_context(ctx, literal, type);
    int32_t cost = 0;
    uint32_t mark = tc_trail_mark(ctx);
    bool fits = own && tc_assignable(ctx, own, type, &cost);
    tc_trail_rollback(ctx, mark);
    return fits;
}

/* An AnyHashable takes `c ? 1 : x` of a Double x as a Double, so the two go in as they are only where neither
 * can be written with the literal of the other. */
static bool stand_alone(TcContext *ctx, const AstExpr *yes, TcType *a, const AstExpr *no, TcType *b) {
    if (yes->kind == EXPR_TERNARY || no->kind == EXPR_TERNARY || a->kind == TC_TY_OPTIONAL || b->kind == TC_TY_OPTIONAL) return false;
    if (has_open_literal(yes) && (!is_literal_value(yes) || can_be(ctx, yes, b))) return false;
    return !has_open_literal(no) || (is_literal_value(no) && !can_be(ctx, no, a));
}

/* `let x: Any = c ? a : b`. The two settle on one type if they can, and else each goes into the box as it is.
 * Measured with 31 kinds of values on each side: a literal beside an Optional takes the type of it, an Int beside an
 * Int? does not. In an Optional of a box both give the same value. *sure is false where the answer was not measured. */
static TcType *choice_in_box(TcContext *ctx, const AstExpr *yes, TcType *a, const AstExpr *no, TcType *b, TcType *expected,
                             bool *sure) {
    uint32_t optionals = 0;
    for (TcType *t = tc_unwrap_alias(ctx, tc_resolve(ctx, expected)); t->kind == TC_TY_OPTIONAL; ++optionals)
        t = tc_unwrap_alias(ctx, tc_resolve(ctx, t->as.inner));
    a = tc_unwrap_alias(ctx, tc_resolve(ctx, tc_literal_default(ctx, a)));
    b = tc_unwrap_alias(ctx, tc_resolve(ctx, tc_literal_default(ctx, b)));
    *sure = true;
    yes = in_parens(yes), no = in_parens(no);
    const bool nested = yes->kind == EXPR_TERNARY || no->kind == EXPR_TERNARY, same = tc_type_same(ctx, a, b);
    if (nested) {
        const bool open_a = is_literal_value(yes), open_b = is_literal_value(no);
        if (same && !tc_is_existential(ctx, a)) return a;
        if (optionals || tc_is_existential(ctx, a) || tc_is_existential(ctx, b) ||
            a->kind == TC_TY_VAR || b->kind == TC_TY_VAR)
            return *sure = false, expected;
        if (a->kind == TC_TY_OPTIONAL && b->kind != TC_TY_OPTIONAL && open_b && yes->kind == EXPR_TERNARY) {
            TcType *inner = a;
            while (inner->kind == TC_TY_OPTIONAL) inner = tc_unwrap_alias(ctx, tc_resolve(ctx, inner->as.inner));
            if (b->kind == TC_TY_OPTIONAL || inner->kind == TC_TY_ERROR) return *sure = false, expected;
            return can_be(ctx, no, inner) ? a : expected;
        }
        if (b->kind == TC_TY_OPTIONAL && a->kind != TC_TY_OPTIONAL && open_a && no->kind == EXPR_TERNARY) {
            TcType *inner = b;
            while (inner->kind == TC_TY_OPTIONAL) inner = tc_unwrap_alias(ctx, tc_resolve(ctx, inner->as.inner));
            if (a->kind == TC_TY_OPTIONAL || inner->kind == TC_TY_ERROR) return *sure = false, expected;
            return can_be(ctx, yes, inner) ? b : expected;
        }
        if (a->kind != TC_TY_OPTIONAL && b->kind != TC_TY_OPTIONAL) {
            if (open_b && can_be(ctx, no, a)) return *sure = false, expected;
            if (open_a && can_be(ctx, yes, b)) return *sure = false, expected;
            if (has_kind(a, b, TC_TY_FUNC) || has_kind(a, b, TC_TY_TUPLE) || has_kind(a, b, TC_TY_METATYPE) ||
                has_kind(a, b, TC_TY_ARRAY) || has_kind(a, b, TC_TY_DICT) ||
                (has_kind(a, b, TC_TY_NOMINAL) && a->as.nominal.type_def_idx == b->as.nominal.type_def_idx))
                return *sure = false, expected;
            return expected;
        }
        return *sure = false, expected;
    }
    if (has_kind(a, b, TC_TY_FUNC) && tc_join_marks(ctx, a, a, b) != a) return *sure = !optionals, tc_join_marks(ctx, a, a, b);
    if (optionals == 1) return expected;
    if (yes->kind == EXPR_NIL || no->kind == EXPR_NIL) {
        TcType *value = yes->kind == EXPR_NIL ? b : a;
        *sure = !optionals && !tc_is_existential(ctx, value) && yes->kind != no->kind;
        return tc_flatten_opt(ctx, value);
    }
    if (same) return a;
    if (optionals) return *sure = false, expected;
    const bool open_a = is_literal_value(yes), open_b = is_literal_value(no);
    if (has_kind(a, b, TC_TY_FUNC) || has_kind(a, b, TC_TY_TUPLE) || has_kind(a, b, TC_TY_METATYPE) || has_kind(a, b, TC_TY_ARRAY) ||
        has_kind(a, b, TC_TY_DICT) || (has_kind(a, b, TC_TY_NOMINAL) && a->as.nominal.type_def_idx == b->as.nominal.type_def_idx))
        return *sure = false, expected;
    if (a->kind != TC_TY_OPTIONAL && b->kind != TC_TY_OPTIONAL) return expected;
    if (open_a != open_b) {
        const AstExpr *literal = open_a ? yes : no;
        TcType *whole = open_a ? b : a, *inner = whole;
        while (inner->kind == TC_TY_OPTIONAL) inner = tc_unwrap_alias(ctx, tc_resolve(ctx, inner->as.inner));
        if (literal->kind == EXPR_ARRAY || literal->kind == EXPR_DICT || tc_type_has_unknown(ctx, inner, 0)) *sure = false;
        return can_be(ctx, literal, inner) ? whole : expected;
    }
    if (has_open_literal(yes) || has_open_literal(no)) return *sure = false, expected;
    if (has_kind(a, b, TC_TY_OPTIONAL)) {
        TcType *in_a = tc_unwrap_alias(ctx, tc_resolve(ctx, a->as.inner)), *in_b = tc_unwrap_alias(ctx, tc_resolve(ctx, b->as.inner));
        int32_t cost = 0;
        uint32_t mark = tc_trail_mark(ctx);
        *sure = in_a->kind != TC_TY_OPTIONAL && in_b->kind != TC_TY_OPTIONAL && !tc_is_existential(ctx, in_a) &&
                !tc_is_existential(ctx, in_b) && !tc_assignable(ctx, in_a, in_b, &cost) && !tc_assignable(ctx, in_b, in_a, &cost) &&
                !tc_join_branches(ctx, in_a, in_b);
        tc_trail_rollback(ctx, mark);
    }
    return expected;
}

static TcType *check_nested_in_box(TcContext *ctx, const AstExpr *branch, TcType *expected) {
    if (!expected || in_parens(branch)->kind != EXPR_TERNARY) return NULL;
    TcType *box = tc_unwrap_alias(ctx, tc_resolve(ctx, expected));
    if (box->kind == TC_TY_OPTIONAL || box->kind == TC_TY_METATYPE || !tc_is_existential(ctx, box)) return NULL;
    uint32_t tm = tc_trail_mark(ctx);
    bool silent = ctx->silent, failed = ctx->spec_had_error;
    ctx->silent = true;
    ctx->spec_had_error = false;
    TcType *own = tc_check_expr(ctx, branch, NULL, false);
    TcType *def = tc_literal_default(ctx, tc_resolve(ctx, own));
    bool ok = !ctx->spec_had_error && def->kind != TC_TY_ERROR && def->kind != TC_TY_VAR;
    tc_trail_rollback(ctx, tm);
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    return ok ? tc_check_expr(ctx, branch, NULL, false) : NULL;
}

static TcType *branch_value(TcContext *ctx, AstStmt *const *body, uint32_t count,
                            TcType *expected, SrcLoc loc) {
    if (count == 1) {
        if (body[0]->kind == STMT_EXPR) return tc_check_expr(ctx, body[0]->as.expr, expected, false);
        if (body[0]->kind == STMT_IF) return check_if_value(ctx, body[0], expected);
        if (body[0]->kind == STMT_SWITCH) return check_switch_value(ctx, body[0], expected);
        if (body[0]->kind == STMT_THROW) {
            tc_check_stmt(ctx, body[0]);
            return tc_mk_never(ctx);
        }
    }
    tc_diag_emit(ctx, TC_DIAG_ERROR, loc, "an expression branch must produce a single value");
    return tc_mk_error(ctx);
}

static bool never_type(const TcType *ty) {
    return ty->kind == TC_TY_PRIM && ty->as.prim == TC_PRIM_NEVER;
}

static TcType *check_if_value(TcContext *ctx, const AstStmt *stmt, TcType *expected) {
    tc_push_scope(ctx);
    tc_check_conditions(ctx, stmt->as.if_stmt.conds, stmt->as.if_stmt.cond_count);
    const uint32_t otherwise = ctx->cur_scope->otherwise;
    TcType *yes = branch_value(ctx, stmt->as.if_stmt.then_body, stmt->as.if_stmt.then_count,
                              expected, stmt->loc);
    tc_pop_scope(ctx);
    if (!stmt->as.if_stmt.else_if && !stmt->as.if_stmt.else_count) {
        tc_diag_emit(ctx, TC_DIAG_ERROR, stmt->loc, "if expression requires an else branch");
        return tc_mk_error(ctx);
    }
    /* Each branch gets the enclosing context independently. In particular,
     * a shorthand member cannot use a sibling branch as its base. */
    tc_push_scope(ctx);
    ctx->cur_scope->system = otherwise;
    TcType *no = stmt->as.if_stmt.else_if
        ? check_if_value(ctx, stmt->as.if_stmt.else_if, expected)
        : branch_value(ctx, stmt->as.if_stmt.else_body, stmt->as.if_stmt.else_count,
                       expected, stmt->loc);
    tc_pop_scope(ctx);
    yes = tc_resolve(ctx, yes);
    no = tc_resolve(ctx, no);
    int32_t cost = 0;
    uint32_t mark = tc_trail_mark(ctx);
    if (expected && (never_type(yes) || tc_assignable(ctx, yes, expected, &cost)) &&
        (never_type(no) || tc_assignable(ctx, no, expected, &cost))) return expected;
    tc_trail_rollback(ctx, mark);
    TcType *joined = expected ? NULL : tc_join_branches(ctx, yes, no);
    if (joined) return joined;
    tc_diag_emit(ctx, TC_DIAG_ERROR, stmt->loc, "branches have mismatching types '%s' and '%s'",
                 tc_ty_str(ctx, yes), tc_ty_str(ctx, no));
    return tc_mk_error(ctx);
}

static TcType *check_do_value(TcContext *ctx, const AstStmt *s, TcType *expected) {
    if (!s || s->kind != STMT_DO || !s->as.do_stmt.body_count || s->as.do_stmt.catch_count)
        return tc_mk_unknown(ctx);
    const AstStmt *last = s->as.do_stmt.body[s->as.do_stmt.body_count - 1u];
    if (!last || last->kind != STMT_EXPR) return tc_mk_unknown(ctx);
    tc_push_scope(ctx);
    if (s->as.do_stmt.body_count > 1u) tc_check_stmts(ctx, s->as.do_stmt.body, s->as.do_stmt.body_count - 1u);
    TcType *ty = tc_check_expr(ctx, last->as.expr, expected, false);
    tc_pop_scope(ctx);
    return ty;
}

/* Check each switch arm in the enclosing context. An unannotated
 * switch requires agreement between the independently inferred arms. */
static TcType *check_switch_value(TcContext *ctx, const AstStmt *s, TcType *expected) {
    if (!s || s->kind != STMT_SWITCH) return tc_mk_error(ctx);
    TcType *subject = tc_check_expr(ctx, s->as.switch_stmt.subject, NULL, false);
    bool missing = !s->as.switch_stmt.case_count || tc_init_switch_unmatched(ctx, s, subject);
    if (missing && !ctx->opts.flow_elsewhere) tc_diag_emit(ctx, TC_DIAG_ERROR, s->loc, "switch must be exhaustive");
    TcInitPath exits = tc_init_fork(ctx);
    if (missing) tc_init_join(ctx, &exits);
    TcType *result = expected;
    for (uint32_t i = 0; i < s->as.switch_stmt.case_count; ++i) {
        const AstSwitchCase *arm = &s->as.switch_stmt.cases[i];
        tc_init_restore(ctx, &exits);
        tc_push_scope(ctx);
        for (uint32_t j = 0; j < arm->pattern_count; ++j) {
            tc_bind_pattern(ctx, arm->patterns[j], subject, false, true);
            if (arm->where_clauses && arm->where_clauses[j]) {
                const AstExpr *guard = arm->where_clauses[j];
                TcType *condition = tc_check_expr(ctx, guard, tc_mk_bool(ctx), false);
                int32_t cost = 0;
                if (!tc_assignable(ctx, condition, tc_mk_bool(ctx), &cost))
                    tc_diag_emit(ctx, TC_DIAG_ERROR, guard->loc, "expected a Bool condition");
            }
        }
        tc_fix_names(ctx);
        TcType *type = branch_value(ctx, arm->stmts, arm->stmt_count, expected, s->loc);
        tc_pop_scope(ctx);
        tc_init_join(ctx, &exits);
        type = tc_resolve(ctx, type);
        if (type->kind == TC_TY_PRIM && type->as.prim == TC_PRIM_NEVER) continue;
        if (!result) {
            result = type;
        } else {
            int32_t cost = 0;
            uint32_t mark = tc_trail_mark(ctx);
            TcType *joined = expected ? (tc_assignable(ctx, type, expected, &cost) ? expected : NULL)
                                      : tc_join_branches(ctx, result, type);
            if (joined) {
                result = joined;
            } else {
                tc_trail_rollback(ctx, mark);
                tc_diag_emit(ctx, TC_DIAG_ERROR, arm->loc,
                             "cannot convert switch result of type '%s' to '%s'",
                             tc_ty_str(ctx, type), tc_ty_str(ctx, result));
                result = tc_mk_error(ctx);
            }
        }
    }
    tc_init_commit(ctx, &exits);
    return result ? result : tc_mk_never(ctx);
}

/* A type by its name alone, as in [Int](). Written as a value it would need `.self`. */
static bool names_type(TcContext *ctx, const AstExpr *e) {
    if (e->kind == EXPR_IDENT) return !tc_lookup_var_only(ctx, e->as.ident.name);
    if (e->kind == EXPR_SPECIALIZE || e->kind == EXPR_TYPE) return true;
    if (e->kind == EXPR_ARRAY) return e->as.array.elem_count == 1 && names_type(ctx, e->as.array.elems[0]);
    if (e->kind != EXPR_MEMBER || !e->as.member.base || !names_type(ctx, e->as.member.base)) return false;
    StrView name = e->as.member.member.name;
    if (sv_eq_cstr(name, "self")) return false;
    const TcDeclRef *ref = tc_expr_decl(ctx, e);
    return ref && ref->kind == TC_REF_TYPE;
}

/* Element type `E` when `Array<E>` satisfies a protocol part `P<E>` (such as `Sequence<String>`). */
static TcType *proto_part_array_element(TcContext *ctx, const AstType *part) {
    if (!part || part->kind != TYPE_NAMED || !part->as.named.generic_arg_count) return NULL;
    uint32_t idx = tc_find_typedef_idx(ctx, part->as.named.name.name);
    if (idx >= ctx->typedef_count || ctx->typedefs[idx].kind != TC_NOM_PROTOCOL) return NULL;
    StrView names[TC_MAX_PRIMARY];
    uint32_t np = tc_protocol_primary(ctx, idx, part->as.named.generic_arg_count, names);
    for (uint32_t i = 0; i < np; ++i) {
        if (!sv_eq_cstr(names[i], "Element")) continue;
        const AstType *arg = part->as.named.generic_args[i];
        if (!arg || arg->kind == TYPE_OPAQUE) return NULL;
        /* The constraint AST comes from the callee's generic header, so its type arguments
         * may name the callee's own generic parameters that are not in scope at the call site. */
        bool saved_silent = ctx->silent, saved_err = ctx->spec_had_error;
        int32_t saved_cost = ctx->spec_cost;
        ctx->silent = true;
        ctx->spec_had_error = false;
        TcType *elem = tc_unwrap_alias(ctx, tc_resolve(ctx, tc_resolve_ast_type(ctx, arg)));
        bool failed = ctx->spec_had_error;
        ctx->silent = saved_silent;
        ctx->spec_had_error = saved_err;
        ctx->spec_cost = saved_cost;
        if (failed || !elem || elem->opaque || elem->kind == TC_TY_ERROR || elem->kind == TC_TY_VAR ||
            elem->kind == TC_TY_GEN_PARAM || tc_type_has_unknown(ctx, elem, 0)) return NULL;
        TcType *arr = tc_mk_array(ctx, elem);
        if (tc_check_type_conforms(ctx, arr, part->as.named.name.name, 0)) return elem;
        return NULL;
    }
    return NULL;
}

/* An array literal in a place of type `any P<E>` or constrained `some P<E>` (such as
 * `any Collection<E>` or `some Sequence<E>`) takes `E` as its element type when
 * `Array<E>` conforms to `re`. */
static TcType *existential_array_element(TcContext *ctx, TcType *re) {
    if (re->kind == TC_TY_VAR && ctx->tvars[re->as.var.id].constraint) {
        const AstType *c = ctx->tvars[re->as.var.id].constraint;
        if (c->kind == TYPE_NAMED) return proto_part_array_element(ctx, c);
        if (c->kind == TYPE_COMPOSITION) {
            for (uint32_t i = 0; i < c->as.comp.type_count; ++i) {
                TcType *elem = proto_part_array_element(ctx, c->as.comp.types[i]);
                if (elem) return elem;
            }
        }
        return NULL;
    }
    if (re->kind != TC_TY_NOMINAL || !re->as.nominal.type_arg_count ||
        re->as.nominal.type_def_idx >= ctx->typedef_count ||
        ctx->typedefs[re->as.nominal.type_def_idx].kind != TC_NOM_PROTOCOL) return NULL;
    StrView names[TC_MAX_PRIMARY];
    uint32_t np = tc_protocol_primary(ctx, re->as.nominal.type_def_idx, re->as.nominal.type_arg_count, names);
    for (uint32_t i = 0; i < np; ++i) {
        if (!sv_eq_cstr(names[i], "Element")) continue;
        TcType *elem = re->as.nominal.type_args[i];
        uint32_t mark = tc_trail_mark(ctx);
        int32_t cost = 0;
        bool fits = tc_assignable(ctx, tc_mk_array(ctx, elem), re, &cost);
        tc_trail_rollback(ctx, mark);
        return fits ? elem : NULL;
    }
    return NULL;
}

/* The table lists option sets from headers as enums and does not say which they are. */
static bool header_option_set(const TcContext *ctx, const TcType *ty) {
    if (!ctx->opts.sdk_v2 || ty->kind != TC_TY_NOMINAL || ty->as.nominal.type_def_idx >= ctx->typedef_count) return false;
    const TcTypeDef *td = &ctx->typedefs[ty->as.nominal.type_def_idx];
    return td->kind == TC_NOM_ENUM && td->sdk_v2_type_idx != TC_NO_INDEX &&
           (ctx->opts.sdk_v2->types[td->sdk_v2_type_idx].flags & SDK_V2_TYPE_FLAG_FROM_C_HEADER);
}

static TcType *default_empty_collection(TcContext *ctx, TcType *tv) {
    TcType *resolved = tc_resolve(ctx, tv);
    if (resolved->kind != TC_TY_VAR) return NULL;
    uint32_t id = resolved->as.var.id;
    TcLitKind lk = ctx->tvars[id].lit_kind;
    TcType *def = NULL;
    if (lk == TC_LIT_EMPTY_ARRAY) {
        def = tc_mk_array(ctx, tc_mk_any(ctx));
    } else if (lk == TC_LIT_EMPTY_DICT) {
        uint32_t ah = ctx->opts.image ? tc_image_named_def(ctx, sv_from_cstr("AnyHashable")) : TC_NO_INDEX;
        if (ah == TC_NO_INDEX) ah = tc_sdk_find_and_register_type(ctx, sv_from_cstr("Swift"), sv_from_cstr("AnyHashable"));
        TcType *key = ah != TC_NO_INDEX
            ? tc_mk_nominal(ctx, sv_from_cstr("Swift"), sv_from_cstr("AnyHashable"), NULL, 0, ah)
            : tc_mk_any(ctx);
        def = tc_mk_dict(ctx, key, tc_mk_any(ctx));
    } else {
        return NULL;
    }
    tc_trail_push(ctx, id);
    ctx->tvars[id].bound = def;
    return def;
}

static bool accepts_collection_hint(TcContext *ctx, TcType *hint, bool is_dict) {
    if (!hint) return false;
    TcType *re = tc_unwrap_alias(ctx, tc_resolve(ctx, hint));
    if (re->kind == TC_TY_OPTIONAL) re = tc_unwrap_alias(ctx, tc_resolve(ctx, re->as.inner));
    if (re->kind == TC_TY_ANY || re->kind == TC_TY_ERROR || re->kind == TC_TY_VAR) return true;
    if (is_dict) return re->kind == TC_TY_DICT || tc_literal_element(ctx, re, true, NULL) != NULL;
    return re->kind == TC_TY_ARRAY || re->kind == TC_TY_SET ||
           tc_literal_element(ctx, re, false, NULL) != NULL ||
           header_option_set(ctx, re) || existential_array_element(ctx, re) != NULL;
}

static TcType *sibling_hint_for(TcContext *ctx, const AstExpr *item, TcType *hint, TcType *any) {
    if (any && any->kind == TC_TY_ANY && (item->kind == EXPR_ARRAY || item->kind == EXPR_DICT) &&
        !accepts_collection_hint(ctx, hint, item->kind == EXPR_DICT)) {
        return any;
    }
    return hint;
}

/* `f(a:_:)` names a function by its labels. The parser keeps the labels as
 * arguments without values, so nothing here may be checked as a call. */
static bool is_bare_placeholder(const AstType *at) {
    while (at && at->kind == TYPE_TUPLE && at->as.tuple.elem_count == 1 && !at->as.tuple.elems[0].label.len)
        at = at->as.tuple.elems[0].type;
    return at && at->kind == TYPE_NAMED && !at->as.named.base &&
           !at->as.named.generic_arg_count && sv_eq_cstr(at->as.named.name.name, "_");
}

static bool is_compound_name(const AstExpr *e) {
    return e->kind == EXPR_CALL && e->as.call.arg_count && !e->as.call.args[0].value;
}

static bool labels_match(const TcSpecCand *c, const AstCallArg *args, uint32_t count) {
    if (c->param_count != count) return false;
    for (uint32_t i = 0; i < count; ++i) {
        StrView want = c->params[i].label, have = args[i].label;
        bool plain = !have.len || sv_eq_cstr(have, "_");
        if (!plain && c->declaration && tc_projected_label(have, sv_eq_cstr(want, "_") ? sv_empty() : want)) continue;
        if (plain ? want.len && !sv_eq_cstr(want, "_") : !sv_eq(want, have)) return false;
    }
    return true;
}

/* The type of a function used as a value. Its own parameters become fresh
 * variables for the context to fix; labels are not part of the type. */
static TcType *candidate_function(TcContext *ctx, const TcSpecCand *c, bool curried) {
    TcSubst sub = {.self_type = c->self_type};
    for (uint32_t i = 0; i < c->owner_gen_param_count && i < c->owner_type_arg_count; ++i)
        tc_subst_add(&sub, c->owner_gen_params[i].id, c->owner_type_args[i]);
    for (uint32_t i = 0; i < c->gen_param_count; ++i) {
        TcType *fresh = tc_mk_tvar(ctx, TC_LIT_NONE, false);
        ctx->tvars[fresh->as.var.id].open = c->is_from_sdk;
        tc_subst_add(&sub, c->gen_params[i].id, fresh);
    }
    TcFuncParam *ps = c->param_count ? ARENA_ALLOC_N(&ctx->arena, TcFuncParam, c->param_count) : NULL;
    for (uint32_t i = 0; i < c->param_count; ++i) {
        TcType *type = tc_subst(ctx, c->params[i].type, &sub, 0);
        ps[i] = (TcFuncParam){.type = type, .is_inout = c->params[i].is_inout,
                              .is_variadic = c->params[i].is_variadic, .facts = c->params[i].facts};
    }
    TcType *ret = c->is_init && c->self_type
        ? (c->is_failable_init ? tc_mk_opt(ctx, c->self_type) : c->self_type)
        : tc_subst(ctx, c->ret_type ? c->ret_type : tc_mk_void(ctx), &sub, 0);
    TcType *fn = tc_mk_func(ctx, ps, c->param_count, ret, c->is_throws, c->ref.is_async);
    fn->as.func.is_caller_isolated = c->ref.is_async && c->declaration && (c->declaration->mods & MOD_NONSENDING);
    if (!curried) return fn;
    TcFuncParam receiver = {.type = c->self_type};
    return tc_mk_func(ctx, &receiver, 1, fn, false, false);
}

/* Among the functions with these labels the context chooses, as for a name without labels. The first `bound` of `found`
 * are called with their arguments, the others take the instance first. The name in front of the labels has the answer. */
static TcType *labelled_function(TcContext *ctx, const AstExpr *expr, TcSpecCand *found, uint32_t bound, uint32_t count,
                                 TcType *expected) {
    const AstExpr *name = expr->as.call.callee;
    TcType *want = expected ? tc_unwrap_alias(ctx, tc_resolve(ctx, expected)) : NULL;
    if (want && want->kind == TC_TY_OPTIONAL) want = tc_unwrap_alias(ctx, tc_resolve(ctx, want->as.inner));
    if (want && want->kind != TC_TY_FUNC) want = NULL;
    bool curried = !bound || (want && bound < count &&
                              tc_pick_function(ctx, found, bound, false, false, want) == TC_NO_INDEX &&
                              tc_pick_function(ctx, found + bound, count - bound, true, false, want) != TC_NO_INDEX);
    TcType *type = tc_function_value(ctx, name, curried ? found + bound : found, curried ? count - bound : bound, curried, expected);
    if (tc_expr_has_optional_chain(ctx, name)) type = tc_flatten_opt(ctx, type);
    const TcDeclRef *chosen = ctx->silent ? NULL : tc_expr_decl(ctx, name);
    if (!chosen) return type;
    tc_set_expr_type(ctx, name, type);
    tc_record_decl(ctx, expr, *chosen);
    return type;
}

/* Copy the resolved callee type onto any single-element parentheses wrapping it. */
static void propagate_paren_type(TcContext *ctx, const AstExpr *outer, const AstExpr *inner) {
    if (ctx->silent || outer == inner) return;
    TcType *type = tc_expr_type(ctx, inner);
    if (!type) return;
    for (const AstExpr *e = outer; e && e != inner && e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1 &&
         !e->as.tuple.elems[0].label.len; e = e->as.tuple.elems[0].value) {
        tc_set_expr_type(ctx, e, type);
    }
}

/* `(self.init)(...)` or `(super.init)(...)` inside an initializer is rejected as a function value. */
static bool is_init_delegation(const TcContext *ctx, const AstExpr *e) {
    if (e->kind != EXPR_MEMBER || !sv_eq_cstr(e->as.member.member.name, "init")) return false;
    if (ctx->cur_self_type && ctx->cur_self_type->kind == TC_TY_METATYPE) return false;
    const AstExpr *base = tc_unwrap_parens(e->as.member.base);
    return base->kind == EXPR_SELF || base->kind == EXPR_SUPER;
}

typedef struct CompoundFound {
    TcSpecCand *cands;
    uint32_t count, unbound;
    TcType *receiver;
    uint32_t tid;
    StrView name;
    const char *text;
    bool error, unknown;
} CompoundFound;

static CompoundFound collect_compound_candidates(TcContext *ctx, const AstExpr *expr) {
    CompoundFound out = {.unbound = UINT32_MAX, .tid = TC_NO_INDEX};
    const AstExpr *callee = tc_unwrap_parens(expr->as.call.callee);
    const AstCallArg *labels = expr->as.call.args;
    uint32_t count = expr->as.call.arg_count, n = 0;
    uint32_t cap = TC_MAX_OVERLOAD_CANDS;
    TcSpecCand *found = TC_SCRATCH_N(ctx, TcSpecCand, cap);
    bool type_base = false;
    if (callee->kind == EXPR_IDENT) {
        out.name = callee->as.ident.name;
        TcSymbol *fs[TC_MAX_OVERLOAD_CANDS];
        uint32_t nf = tc_lookup_funcs(ctx, out.name, fs, TC_MAX_OVERLOAD_CANDS);
        for (uint32_t i = 0; i < nf; ++i) {
            TcSpecCand c = tc_sym_to_cand(fs[i], NULL);
            if (labels_match(&c, labels, count)) found[n++] = c;
        }
        out.receiver = ctx->cur_owner_idx != TC_NO_INDEX ? ctx->cur_self_type : NULL;
        if (out.receiver) out.tid = ctx->cur_owner_idx;
    } else if (callee->kind == EXPR_MEMBER) {
        out.name = callee->as.member.member.name;
        const AstExpr *base = tc_unwrap_parens(callee->as.member.base);
        TcNameRef base_type = {0};
        if (base && base->kind == EXPR_IDENT && !tc_lookup_var_only(ctx, base->as.ident.name) &&
            !tc_lookup_type_owner(ctx, base->as.ident.name, &base_type, NULL)) {
            const bool own = tc_is_own_module(ctx, base->as.ident.name);
            const bool is_mod = own || tc_names_module(ctx, base->as.ident.name);
            const bool selector = base->as.ident.is_module;
            if (selector || is_mod) {
                out.text = tc_sv_to_cstr(&ctx->arena, out.name);
                TcSymbol *fs[TC_MAX_OVERLOAD_CANDS];
                uint32_t nf = top_functions(ctx, base->as.ident.name, own, out.name, fs);
                for (uint32_t i = 0; i < nf; ++i) {
                    TcSpecCand c = tc_sym_to_cand(fs[i], out.text);
                    if (labels_match(&c, labels, count)) found[n++] = c;
                }
                if (n) {
                    tc_record_decl(ctx, base, tc_named_ref(TC_REF_MODULE, base->as.ident.name));
                    out.cands = found;
                    out.count = n;
                    return out;
                }
            }
        }
        out.receiver = tc_force_implicit(ctx, check_chain_base(ctx, callee->as.member.base, NULL));
        if (out.receiver->kind == TC_TY_ERROR) {
            out.error = true;
            return out;
        }
    } else {
        out.unknown = true;
        return out;
    }
    if (out.receiver) {
        out.receiver = tc_unwrap_alias(ctx, tc_resolve(ctx, out.receiver));
        type_base = out.receiver->kind == TC_TY_METATYPE;
        if (type_base) out.receiver = tc_unwrap_alias(ctx, tc_resolve(ctx, out.receiver->as.inner));
        if (out.tid == TC_NO_INDEX) out.tid = tc_get_type_def_for_type(ctx, out.receiver);
    }
    out.text = tc_sv_to_cstr(&ctx->arena, out.name);
    /* A method named through its type takes the receiver first. */
    for (unsigned pass = 0; out.tid != TC_NO_INDEX && pass < (type_base ? 2u : 1u); ++pass) {
        bool fixed = type_base && !pass;
        /* The first parameter of an unbound method can determine the type arguments of its receiver. */
        if (pass) out.receiver = tc_open_owner(ctx, out.receiver, out.tid);
        uint32_t nm = 0;
        TcMemberDef *ms = tc_all_members(ctx, out.tid, out.name, fixed, !fixed, &nm);
        if (callee->kind == EXPR_IDENT && n && nm && tc_hidden_member(ctx, &ms[0])) continue;
        if (n + nm > cap) {
            uint32_t next = n + nm;
            TcSpecCand *grown = TC_SCRATCH_N(ctx, TcSpecCand, next);
            memcpy(grown, found, sizeof(*found) * n);
            found = grown;
            cap = next;
        }
        for (uint32_t i = 0; i < nm; ++i) {
            if (ms[i].kind == TC_MEM_VAR || ms[i].kind == TC_MEM_LET || ms[i].kind == TC_MEM_SUBSCRIPT ||
                (pass && ms[i].kind == TC_MEM_INIT)) continue;
            TcSpecCand c = tc_member_to_cand(ctx, &ms[i], out.receiver, out.tid, out.text);
            if (ms[i].kind == TC_MEM_INIT)
                c.ret_type = tc_init_result(ctx, c.self_type, ms[i].is_failable_init, ms[i].is_forced_init);
            if (!labels_match(&c, labels, count)) continue;
            if (pass && out.unbound == UINT32_MAX) out.unbound = n;
            found[n++] = c;
        }
    }
    out.cands = found;
    out.count = n;
    return out;
}

static TcType *check_compound_name(TcContext *ctx, const AstExpr *expr, TcType *expected) {
    const AstExpr *callee = tc_unwrap_parens(expr->as.call.callee);
    CompoundFound cf = collect_compound_candidates(ctx, expr);
    if (cf.error) return tc_mk_error(ctx);
    if (cf.unknown) return tc_mk_unknown(ctx);
    uint32_t n = cf.count, unbound = cf.unbound;
    TcSpecCand *found = cf.cands;
    if (!n) {
        if (callee->kind == EXPR_MEMBER)
            return tc_missing_member(ctx, expr->loc, "value of type", cf.receiver, cf.tid, cf.name);
        if (tc_name_may_be_imported(ctx, cf.name)) return tc_mk_unknown(ctx);
        tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc, "cannot find '%s' with these labels in scope", cf.text);
        return tc_mk_error(ctx);
    }
    if (ctx->opts.image) return labelled_function(ctx, expr, found, unbound < n ? unbound : n, n, expected);
    /* Overloads that differ only in their types need the context. */
    TcType *type = NULL;
    uint32_t chosen = 0, fits = 0;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t mark = tc_trail_mark(ctx);
        int32_t cost = 0;
        TcType *t = candidate_function(ctx, &found[i], i >= unbound);
        bool fit = !expected || tc_assignable(ctx, t, expected, &cost);
        tc_trail_rollback(ctx, mark);
        /* A static method comes before one that would take the receiver first. */
        if (fits && chosen < unbound && i >= unbound) break;
        /* The nearest class or protocol that has a function of one type hides the others. */
        if (fit && type && (i < unbound) == (chosen < unbound) && tc_type_same(ctx, t, type)) continue;
        if (fit && !fits++) { chosen = i; type = t; }
    }
    if (n == 1 && !type) type = candidate_function(ctx, &found[0], !unbound);
    if (!type || fits > 1) return tc_mk_unknown(ctx);
    if (tc_expr_has_optional_chain(ctx, callee)) type = tc_flatten_opt(ctx, type);
    tc_set_expr_type(ctx, callee, type);
    tc_record_decl(ctx, callee, found[chosen].ref);
    tc_record_decl(ctx, expr, found[chosen].ref);
    return type;
}

/* `S.init(x:)(1)` or `String.init(_:)(42)`: resolve the compound-named overload directly against the call's arguments.
 * Returns NULL when only curried unbound instance methods match, letting step 4 call the function value. */
static TcType *call_compound_name(TcContext *ctx, const AstExpr *expr, const AstExpr *compound, TcType *expected) {
    const AstExpr *inner = tc_unwrap_parens(compound->as.call.callee);
    /* Parentheses end the chain, leaving an optional function for the outer call. */
    bool chain = tc_expr_has_optional_chain(ctx, compound);
    if (chain && expr->as.call.callee != compound) return NULL;
    CompoundFound cf = collect_compound_candidates(ctx, compound);
    if (cf.error) return tc_mk_error(ctx);
    if (cf.unknown) return NULL;
    uint32_t bound = cf.unbound < cf.count ? cf.unbound : cf.count;
    if (!cf.count) {
        if (inner->kind == EXPR_MEMBER)
            return tc_missing_member(ctx, compound->loc, "value of type", cf.receiver, cf.tid, cf.name);
        if (tc_name_may_be_imported(ctx, cf.name)) return tc_mk_unknown(ctx);
        tc_diag_emit(ctx, TC_DIAG_ERROR, compound->loc, "cannot find '%s' with these labels in scope", cf.text);
        return tc_mk_error(ctx);
    }
    if (!bound) return NULL;
    TcSpecCand *pos = TC_SCRATCH_N(ctx, TcSpecCand, bound);
    for (uint32_t i = 0; i < bound; ++i) {
        pos[i] = cf.cands[i];
        if (!pos[i].param_count) continue;
        TcFuncParamInfo *ps = tc_alloc_params(ctx, pos[i].param_count);
        for (uint32_t k = 0; k < pos[i].param_count; ++k) {
            ps[k] = pos[i].params[k];
            ps[k].label = sv_from_cstr("_");
        }
        pos[i].params = ps;
    }
    TcType *rt = tc_resolve_overload_call(ctx, cf.text, pos, bound, expr->as.call.args, expr->as.call.arg_count,
                                          expr->as.call.trailers, expr->as.call.trailer_count, expected, expr->loc);
    set_callee_type(ctx, inner, rt);
    set_callee_type(ctx, compound, rt);
    propagate_paren_type(ctx, expr->as.call.callee, compound);
    return chain && ctx->inner_call != expr ? tc_flatten_opt(ctx, rt) : rt;
}

/* The property that `getter: Type.name` means. Elsewhere only static members are reached through the type. */
static bool record_instance_property(TcContext *ctx, const AstExpr *expr, TcType *base, uint32_t tid, StrView name) {
    uint32_t count = 0;
    const TcMemberDef *sm = tc_all_members(ctx, tid, name, true, false, &count);
    for (uint32_t i = 0; i < count; ++i)
        if (sm[i].kind == TC_MEM_VAR || sm[i].kind == TC_MEM_LET) return false;
    const TcMemberDef *ms = tc_all_members(ctx, tid, name, false, true, &count);
    for (uint32_t i = 0; i < count; ++i) {
        if (ms[i].kind != TC_MEM_VAR && ms[i].kind != TC_MEM_LET) continue;
        TcSubst sub;
        tc_receiver_subst(ctx, &sub, base, tid, &ms[i]);
        tc_set_expr_type(ctx, expr, tc_subst(ctx, ms[i].type, &sub, 0));
        tc_record_decl(ctx, expr, tc_member_ref(ctx, &ms[i]));
        return true;
    }
    return false;
}

static bool instance_property(TcContext *ctx, const AstExpr *member) {
    TcType *base = tc_unwrap_alias(ctx, tc_resolve(ctx, tc_check_expr(ctx, member->as.member.base, NULL, false)));
    if (base->kind != TC_TY_METATYPE) return false;
    base = tc_unwrap_alias(ctx, tc_resolve(ctx, base->as.inner));
    const uint32_t tid = tc_get_type_def_for_type(ctx, base);
    if (tid == TC_NO_INDEX) return false;
    return record_instance_property(ctx, member, base, tid, member->as.member.member.name);
}

static bool bare_instance_property(TcContext *ctx, const AstExpr *ident) {
    if (ctx->cur_owner_idx == TC_NO_INDEX || !ctx->cur_self_type) return false;
    TcType *self = tc_resolve(ctx, ctx->cur_self_type);
    if (self->kind != TC_TY_METATYPE) return false;
    if (tc_lookup_var_only(ctx, ident->as.ident.name)) return false;
    return record_instance_property(ctx, ident, self->as.inner, implicit_owner(ctx), ident->as.ident.name);
}

static void check_selector(TcContext *ctx, const AstCallArg *arg) {
    const AstExpr *named = arg->value;
    while (named->kind == EXPR_TUPLE && named->as.tuple.elem_count == 1) named = named->as.tuple.elems[0].value;
    if (arg->label.len && (sv_eq_cstr(arg->label, "getter") || sv_eq_cstr(arg->label, "setter"))) {
        if (named->kind == EXPR_MEMBER && named->as.member.base && instance_property(ctx, named)) return;
        if (named->kind == EXPR_IDENT && bare_instance_property(ctx, named)) return;
    }
    (void)tc_check_expr(ctx, arg->value, NULL, false);
}

/* Whether `value.name` names a method that conforming types may leave out, which `?` then asks for. */
static bool optional_requirement(TcContext *ctx, const AstExpr *member) {
    if (member->kind != EXPR_MEMBER) return false;
    bool silent = ctx->silent, failed = ctx->spec_had_error;
    int32_t cost = ctx->spec_cost;
    uint32_t mark = tc_trail_mark(ctx);
    ctx->silent = true;
    TcType *base = tc_unwrap_alias(ctx, tc_resolve(ctx, tc_check_expr(ctx, member->as.member.base, NULL, false)));
    if (base->kind == TC_TY_OPTIONAL) base = tc_unwrap_alias(ctx, tc_resolve(ctx, base->as.inner));
    bool on_type = base->kind == TC_TY_METATYPE;
    uint32_t tid = tc_get_type_def_for_type(ctx, on_type ? tc_resolve(ctx, base->as.inner) : base);
    tc_trail_rollback(ctx, mark);
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    ctx->spec_cost = cost;
    TcMemberDef found[8];
    uint32_t n = tid == TC_NO_INDEX ? 0 : tc_collect_members_rec(ctx, tid, member->as.member.member.name, on_type,
                                                                 !on_type, found, 8, 0);
    for (uint32_t i = 0; i < n; ++i)
        if (found[i].kind == TC_MEM_FUNC && found[i].ast_decl && (found[i].ast_decl->mods & MOD_OPTIONAL)) return true;
    return false;
}

/* A function of the file, or one around the local type that we are in: members of the type hide it. */
static bool is_outside(const TcContext *ctx, const TcSymbol *function) {
    for (const TcScope *in = ctx->cur_scope; in; in = in->parent) {
        for (const TcSymbol *s = in->parent ? in->syms : NULL; s; s = s->next) if (s == function) return false;
        if (in == ctx->type_scope) return true;
    }
    for (TcSymbol *s = tc_first_symbol_named(ctx, &ctx->global_scope, function->name); s;
         s = tc_next_symbol_named(ctx, &ctx->global_scope, s))
        if (s == function) return true;
    return false;
}

/* Whether nothing but a type outside of all functions and types has the name: one of a file or a library. */
static bool names_outer_type(TcContext *ctx, StrView name) {
    uint32_t parameter = 0;
    TcNameRef named;
    if (tc_lookup_active_gen(ctx, name, &parameter) || !tc_lookup_type(ctx, name, &named) || named.tid >= ctx->typedef_count) return false;
    const TcTypeDef *td = &ctx->typedefs[named.tid];
    return !td->is_local && !td->parent && !td->outer_name_len;
}

/* `count` or `reset` where a type around the current one declares it as static. NULL if none does. */
static TcType *outer_static_value(TcContext *ctx, const AstExpr *expr, StrView name, TcType *expected) {
    TcMemberDef ms[8];
    uint32_t tid = TC_NO_INDEX, count = tc_outer_static_members(ctx, name, ms, 8, &tid);
    if (!count) return NULL;
    TcType *owner = tc_build_owner_self_type(ctx, &ctx->typedefs[tid], tid);
    for (uint32_t i = 0; i < count; ++i) {
        if (ms[i].kind != TC_MEM_VAR && ms[i].kind != TC_MEM_LET && (ms[i].kind != TC_MEM_CASE || ms[i].param_count)) continue;
        tc_record_decl(ctx, expr, tc_member_ref(ctx, &ms[i]));
        return ms[i].type ? ms[i].type : owner;
    }
    TcType *function = ctx->opts.image ? member_function(ctx, expr, ms, count, owner, tid, NULL, expected) : NULL;
    return function ? function : tc_mk_unknown(ctx);
}

/* A method of the current type hides a global variable of the same name. */
static bool owner_can_call(TcContext *ctx, StrView name) {
    if (ctx->cur_owner_idx == TC_NO_INDEX || !ctx->cur_self_type) return false;
    TcMemberDef ms[4];
    bool on_type = ctx->cur_self_type->kind == TC_TY_METATYPE;
    uint32_t n = tc_collect_members_rec(ctx, implicit_owner(ctx), name, on_type, !on_type, ms, 4, 0);
    return n && (ms[0].kind == TC_MEM_FUNC || ms[0].kind == TC_MEM_VAR || ms[0].kind == TC_MEM_LET) &&
           !tc_hidden_member(ctx, &ms[0]);
}

/* Where a bare name is found first. Nothing further out is meant, whether it would fit or not. */
typedef enum { NAME_OUTSIDE, NAME_LOCAL, NAME_MEMBER, NAME_OTHER_MEMBER, NAME_AROUND } NameLevel;

typedef struct {
    NameLevel level;
    TcSymbol **functions;       /* NAME_LOCAL, unless it is a variable */
    uint32_t function_count;
    TcMemberDef *members;       /* NAME_MEMBER, NAME_OTHER_MEMBER, NAME_AROUND */
    uint32_t member_count;
    uint32_t tid;               /* the type that has the members */
} NameScope;

/* Locals of the function, members of the type, locals of the function around a local type, static members of the
 * types around it, and then the file and the modules. */
static NameScope find_name(TcContext *ctx, StrView name) {
    NameScope found = {.functions = TC_SCRATCH_N(ctx, TcSymbol *, TC_MAX_OVERLOAD_CANDS), .tid = TC_NO_INDEX};
    bool variable = false, in_type = ctx->cur_owner_idx != TC_NO_INDEX && ctx->cur_self_type;
    const TcScope *type = in_type ? ctx->type_scope : NULL;
    found.function_count = tc_scope_functions(ctx, ctx->cur_scope, type, name, found.functions, TC_MAX_OVERLOAD_CANDS, &variable);
    if (found.function_count || variable) {
        found.level = NAME_LOCAL;
        return found;
    }
    if (!in_type) return found;
    uint32_t generic = 0;
    if (tc_lookup_active_gen(ctx, name, &generic)) {
        for (uint32_t i = 0; i < ctx->active_gen_count; ++i)
            if (ctx->active_gens[i].id == generic && ctx->active_gens[i].is_value) return found;
    }
    bool on_type = tc_resolve(ctx, ctx->cur_self_type)->kind == TC_TY_METATYPE;
    found.tid = implicit_owner(ctx);
    found.members = tc_all_members(ctx, found.tid, name, on_type, !on_type, &found.member_count);
    if (any_seen(ctx, found.members, found.member_count)) {
        found.level = NAME_MEMBER;
        return found;
    }
    found.members = tc_all_members(ctx, found.tid, name, !on_type, on_type, &found.member_count);
    if (any_seen(ctx, found.members, found.member_count)) {
        found.level = NAME_OTHER_MEMBER;
        return found;
    }
    if (type) found.function_count = tc_scope_functions(ctx, type, NULL, name, found.functions, TC_MAX_OVERLOAD_CANDS, &variable);
    if (found.function_count || variable) {
        found.level = NAME_LOCAL;
        return found;
    }
    found.members = TC_SCRATCH_N(ctx, TcMemberDef, TC_MAX_OVERLOAD_CANDS);
    found.member_count = tc_outer_static_members(ctx, name, found.members, TC_MAX_OVERLOAD_CANDS, &found.tid);
    if (any_seen(ctx, found.members, found.member_count)) found.level = NAME_AROUND;
    return found;
}

/* A static member that code of an instance names bare, or the reverse, hides what stands outside. */
static TcType *other_member(TcContext *ctx, const AstExpr *expr, StrView name) {
    bool on_type = tc_resolve(ctx, ctx->cur_self_type)->kind == TC_TY_METATYPE;
    TcType *self = ctx->cur_self_type;
    if (on_type) self = tc_resolve(ctx, self)->as.inner;
    tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc, on_type ? "instance member '%.*s' cannot be used on type '%s'"
                 : "static member '%.*s' cannot be used on instance of type '%s'", (int)name.len, name.ptr, tc_ty_str(ctx, self));
    return tc_mk_error(ctx);
}

/* A value type knows Self without a receiver. In a class or actor Self is the dynamic type of self. */
void tc_check_dynamic_self(TcContext *ctx, SrcLoc loc) {
    if (!tc_without_self(ctx) || ctx->initial.kind == TC_INITIAL_LOCAL_DEFAULT || ctx->cur_owner_idx >= ctx->typedef_count) return;
    const TcNomKind kind = ctx->typedefs[ctx->cur_owner_idx].kind;
    if (kind != TC_NOM_CLASS && kind != TC_NOM_ACTOR) return;
    if (ctx->initial.closure) loc = ctx->initial.closure->loc;
    tc_diag_emit(ctx, TC_DIAG_ERROR, loc, "covariant 'Self' type cannot be referenced from a %s",
                 ctx->initial.kind == TC_INITIAL_PROPERTY ? "stored property initializer" : "default argument expression");
}

/* In Self.Nested the name qualifies a type and needs no dynamic metatype. */
static bool qualifies_type(TcContext *ctx, const AstExpr *expr) {
    const AstExpr *member = ctx->member_of;
    TcNameRef nested;
    return member && member->kind == EXPR_MEMBER && member->as.member.base == expr &&
           tc_lookup_nested_type(ctx, ctx->cur_owner_idx, member->as.member.member.name, &nested);
}

/* `reduce(into: 1, *=)`: a name that starts like this is an operator. */
static bool spells_operator(StrView name) { return name.len && strchr("/=-+!*%<>&|^~?.", name.ptr[0]) != NULL; }

/* The `try?` that a call like (try? read()).map { ... } takes its member from. */
static const AstExpr *tried_receiver(const AstExpr *call) {
    const AstExpr *callee = call->as.call.callee;
    if (!callee || callee->kind != EXPR_MEMBER || !(call->as.call.arg_count + call->as.call.trailer_count)) return NULL;
    const AstExpr *e = callee->as.member.base;
    if (e && e->kind == EXPR_OPTIONAL_CHAIN) e = e->as.unary.inner;
    while (e && e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1u && !e->as.tuple.elems[0].label.len) e = e->as.tuple.elems[0].value;
    return e && e->kind == EXPR_TRY && sv_eq_cstr(e->as.try_expr.qualifier, "?") ? e : NULL;
}

/* `try?` of a T? is a T?, but where that does not fit it can still be a T??: the operand converts
 * to an optional like any value. */
static TcType *check_tried_call(TcContext *ctx, const AstExpr *call, const AstExpr *receiver, TcType *expected) {
    const AstExpr *saved = ctx->optional_try;
    bool saved_twice = ctx->optional_twice;
    ctx->optional_try = receiver;
    ctx->optional_twice = false;
    /* A trial of a library function can end without an answer. Then a T?? that gives one is right. */
    TcType *once = tc_try_context(ctx, call, expected);
    if (!once || tc_type_has_unknown(ctx, once, 0)) {
        ctx->optional_twice = true;
        TcType *twice = tc_try_context(ctx, call, expected);
        ctx->optional_twice = twice && (!once || !tc_type_has_unknown(ctx, twice, 0));
    }
    TcType *type = tc_check_expr(ctx, call, expected, false);
    ctx->optional_try = saved;
    ctx->optional_twice = saved_twice;
    return type;
}

/* A bare name as a value that a nearer scope has than the file: local functions, and members of the types around.
 * NULL: it is a local variable, or something further out. */
static TcType *check_nearer_name(TcContext *ctx, const AstExpr *expr, bool is_variable, TcType *expected) {
    StrView name = expr->as.ident.name;
    NameScope at = find_name(ctx, name);
    if (at.function_count) {
        TcSpecCand *cands = TC_SCRATCH_N(ctx, TcSpecCand, at.function_count);
        for (uint32_t i = 0; i < at.function_count; ++i) cands[i] = tc_sym_to_cand(at.functions[i], NULL);
        return tc_function_value(ctx, expr, cands, at.function_count, false, expected);
    }
    if (at.level == NAME_OTHER_MEMBER) {
        TcSymbol *function = NULL;
        TcType *self = tc_resolve(ctx, ctx->cur_self_type);
        if (self->kind == TC_TY_METATYPE && at.members[0].kind == TC_MEM_FUNC)      /* it takes the instance first */
            return unapplied_method(ctx, expr, self->as.inner, at.tid, name, NULL, expected);
        return is_variable || tc_lookup_funcs(ctx, name, &function, 1) ? other_member(ctx, expr, name) : NULL;
    }
    if (at.level != NAME_MEMBER && at.level != NAME_AROUND) return NULL;
    TcMemberDef *ms = at.members;
    if (ms[0].may_be_property) return tc_mk_unknown(ctx);
    for (uint32_t i = 0; i < at.member_count; ++i) {
        if (ms[i].kind != TC_MEM_VAR && ms[i].kind != TC_MEM_LET) continue;
        if (at.level == NAME_MEMBER) {
            TcType *prop = bare_property(ctx, expr, ms, at.member_count, expected);
            if (prop) return prop;
            break;
        }
        if (prefer_member_func(ctx, ms, at.member_count, ms[i].type, expected)) break;
        tc_record_decl(ctx, expr, tc_member_ref(ctx, &ms[i]));
        return ms[i].type;
    }
    TcType *owner = at.level == NAME_AROUND ? tc_build_owner_self_type(ctx, &ctx->typedefs[at.tid], at.tid)
                                            : tc_resolve(ctx, ctx->cur_self_type);
    if (owner->kind == TC_TY_METATYPE) owner = owner->as.inner;
    if (ms[0].kind == TC_MEM_CASE && !ms[0].param_count) {
        tc_record_decl(ctx, expr, tc_member_ref(ctx, &ms[0]));
        return ms[0].type ? ms[0].type : owner;
    }
    const bool may_lack = at.level == NAME_MEMBER && tc_optional_requirement(ctx, ms, at.member_count, at.tid);
    TcType *fn = member_function(ctx, expr, ms, at.member_count, owner, at.tid, NULL, may_lack ? NULL : expected);
    return fn && may_lack ? tc_mk_opt(ctx, fn) : fn;
}

/* A literal takes the type of its place, if that can be. */
static TcType *settle_literal(TcContext *ctx, const AstExpr *expr, TcType *tv, TcType *expected) {
    tc_record_deferred_lit(ctx, tv->as.var.id, expr->loc);
    if (!expected) return tv;
    uint32_t mk = tc_trail_mark(ctx);
    int32_t c = 0;
    if (tc_assignable(ctx, tv, expected, &c)) {
        /* Boxing a literal to its default type inside Any/Any? leaves the conversion
         * to be charged once by the caller's tc_assignable (fits_elements / try_candidate). */
        TcType *re = tc_unwrap_alias(ctx, tc_resolve(ctx, expected));
        while (re->kind == TC_TY_OPTIONAL) re = tc_unwrap_alias(ctx, tc_resolve(ctx, re->as.inner));
        if (!(ctx->opts.image && re->kind == TC_TY_ANY && tc_resolve(ctx, tv)->kind != TC_TY_ANY))
            ctx->spec_cost += c;
    } else tc_trail_rollback(ctx, mk);
    return tv;
}

/* `#line` is a literal like 7, `#function` one like "f()". TC_LIT_NONE: another word. */
static TcLitKind magic_literal(StrView name) {
    static const char *const texts[] = {"#file", "#fileID", "#filePath", "#function"};
    for (size_t i = 0; i < sizeof(texts) / sizeof(*texts); ++i)
        if (sv_eq_cstr(name, texts[i])) return TC_LIT_STRING;
    return sv_eq_cstr(name, "#line") || sv_eq_cstr(name, "#column") ? TC_LIT_INT : TC_LIT_NONE;
}

/* In language mode 5, arguments written on a function name do not bind
 * generic parameters. Let the ordinary call choose the declaration and
 * infer its substitutions. A type initializer keeps its arguments. */
static bool legacy_function_name(TcContext *ctx, const AstExpr *callee) {
    if (ctx->opts.language_mode != 5 || callee->kind != EXPR_SPECIALIZE) return false;
    const AstExpr *base = callee->as.specialize.base;
    if (base->kind == EXPR_MEMBER)
        return !tc_names_type(ctx, base);
    if (base->kind != EXPR_IDENT) return false;
    StrView name = base->as.ident.name;
    const TcSymbol *var = tc_lookup_var_only(ctx, name);
    if (ctx->cur_self_type || var) {
        const NameScope at = find_name(ctx, name);
        if (at.level == NAME_LOCAL) return at.function_count != 0;
        if (at.level == NAME_MEMBER || at.level == NAME_AROUND) {
            for (uint32_t i = 0; i < at.member_count; ++i)
                if (at.members[i].kind == TC_MEM_FUNC && tc_member_is_seen(ctx, &at.members[i])) return true;
            return false;
        }
    }
    return !var && !tc_names_type(ctx, base);
}

static bool infers_argument(TcContext *ctx, const AstExpr *test) {
    if (test->kind != EXPR_CALL) return false;
    for (uint32_t i = 0; i < test->as.call.arg_count; ++i) {
        const AstExpr *e = test->as.call.args[i].value;
        if (!e || e->kind != EXPR_IDENT) continue;
        const TcSymbol *s = tc_lookup_var_only(ctx, e->as.ident.name);
        TcType *t = s && s->type ? tc_resolve(ctx, s->type) : NULL;
        if (t && t->kind == TC_TY_VAR && ctx->tvars[t->as.var.id].lit_kind == TC_LIT_NONE) return true;
    }
    return false;
}

static TcType *check_expr_inner(TcContext *ctx, const AstExpr *expr, TcType *expected, bool is_mut_ctx) {
    (void)is_mut_ctx;
    if (!expr) return tc_mk_void(ctx);
    TcType *written = tc_type_expression(ctx, expr);
    if (written) return written;

    /* A conditional literal conformance belongs to the specialization.
     * Look it up with the arguments supplied by the surrounding expression. */
    if (ctx->opts.image && expected && (expr->kind == EXPR_BOOL || expr->kind == EXPR_INT ||
                                        expr->kind == EXPR_FLOAT || expr->kind == EXPR_STRING)) {
        TcType *own = tc_unwrap_alias(ctx, tc_resolve(ctx, expected));
        while (own->kind == TC_TY_OPTIONAL) own = tc_unwrap_alias(ctx, tc_resolve(ctx, own->as.inner));
        if (own->kind == TC_TY_NOMINAL && own->as.nominal.type_arg_count) {
            uint32_t id = tc_get_type_def_for_type(ctx, own);
            uint32_t mark = tc_trail_mark(ctx);
            tc_image_settle_literals(ctx, own);
            if (id != TC_NO_INDEX && ctx->typedefs[id].kind != TC_NOM_PROTOCOL &&
                !tc_type_has_variable(ctx, own, 0) && !tc_type_has_unknown(ctx, own, 0) &&
                takes_scalar_literal(ctx, own, expr)) {
                ctx->spec_cost += tc_literal_cost(ctx, false, 2);
                return own;
            }
            tc_trail_rollback(ctx, mark);
        }
    }

    switch (expr->kind) {
        case EXPR_ERROR:
            return tc_mk_error(ctx);

        case EXPR_INT: {
            TcType *tv = tc_mk_tvar(ctx, TC_LIT_INT, true);
            uint64_t lit_abs = 0;
            bool lit_ovf = false;
            if (tc_parse_swift_int_lit(expr->as.lit, &lit_abs, &lit_ovf)) {
                ctx->tvars[tv->as.var.id].has_int_lit = true;
                ctx->tvars[tv->as.var.id].int_lit_abs = lit_abs;
                ctx->tvars[tv->as.var.id].int_lit_overflow = lit_ovf;
            }
            return settle_literal(ctx, expr, tv, expected);
        }
        case EXPR_FLOAT: return settle_literal(ctx, expr, tc_mk_tvar(ctx, TC_LIT_FLOAT, true), expected);
        case EXPR_STRING: {
            TcType *tv = tc_mk_tvar(ctx, TC_LIT_STRING, true);
            TcTypeVar *var = &ctx->tvars[tv->as.var.id];
            text_measure(&ctx->arena, expr->as.lit, &var->one_scalar, &var->one_cluster);
            return settle_literal(ctx, expr, tv, expected);
        }
        case EXPR_STRING_INTERP:
            if (ctx->opts.interpolate) return tc_check_interpolation(ctx, expr, expected);
            /* A type with its own interpolation chooses the segment types. */
            for (uint32_t i = 0; i < expr->as.interp.part_count; i++) {
                const AstExpr *part = expr->as.interp.parts[i];
                TcType *own = expected ? tc_unwrap_alias(ctx, tc_resolve(ctx, expected)) : NULL;
                bool custom = own && (own->kind == TC_TY_NOMINAL || unknown_context(ctx, own));
                (void)tc_check_expr(ctx, part, custom && tc_awaits_context(part, 0) ? tc_mk_error(ctx) : NULL, false);
            }
            if (expected) {
                TcType *own = tc_unwrap_alias(ctx, tc_resolve(ctx, expected));
                if (own->kind == TC_TY_OPTIONAL) own = tc_unwrap_alias(ctx, tc_resolve(ctx, own->as.inner));
                uint32_t tid = own->kind == TC_TY_NOMINAL ? tc_get_type_def_for_type(ctx, own) : TC_NO_INDEX;
                if (tid != TC_NO_INDEX && ctx->typedefs[tid].kind != TC_NOM_PROTOCOL &&
                    tc_extended_conforms(ctx, tid, sv_from_cstr("ExpressibleByStringInterpolation"))) {
                    ctx->spec_cost += tc_literal_cost(ctx, false, 2);
                    return own;
                }
            }
            return tc_mk_string(ctx);

        case EXPR_BOOL: {
            TcType *own = expected ? tc_unwrap_alias(ctx, tc_resolve(ctx, expected)) : NULL;
            while (own && own->kind == TC_TY_OPTIONAL) own = tc_unwrap_alias(ctx, tc_resolve(ctx, own->as.inner));
            if (own && own->kind == TC_TY_GEN_PARAM &&
                tc_gen_param_satisfies_proto(ctx, own, "ExpressibleByBooleanLiteral")) {
                ctx->spec_cost += tc_literal_cost(ctx, false, 1);
                return own;
            }
            uint32_t tid = own && own->kind == TC_TY_NOMINAL ? tc_get_type_def_for_type(ctx, own) : TC_NO_INDEX;
            const bool proto_self = own && tc_is_protocol_self(ctx, own);
            const StrView proto = sv_from_cstr("ExpressibleByBooleanLiteral");
            if (tid != TC_NO_INDEX &&
                (proto_self ? (ctx->opts.image ? tc_image_conforms_to(ctx, own, proto)
                                               : (sv_eq(ctx->typedefs[tid].name, proto) ||
                                                  tc_extended_conforms(ctx, tid, proto)))
                            : (ctx->typedefs[tid].kind != TC_NOM_PROTOCOL &&
                               tc_extended_conforms(ctx, tid, proto)))) {
                ctx->spec_cost += tc_literal_cost(ctx, false, proto_self ? 1 : 2);
                return own;
            }
            return tc_mk_bool(ctx);
        }

        case EXPR_NIL: {
            /* Whatever it stands for is as unknown as the context. */
            if (expected && tc_resolve(ctx, expected)->kind == TC_TY_ERROR) return tc_mk_error(ctx);
            TcType *tv = tc_mk_tvar(ctx, TC_LIT_NIL, true);
            tc_record_deferred_lit(ctx, tv->as.var.id, expr->loc);
            if (expected) {
                TcType *re = tc_resolve(ctx, expected);
                if (re->kind == TC_TY_OPTIONAL) {
                    int32_t c = 0;
                    (void)tc_unify(ctx, tv, re, &c);
                    return re;
                }
            }
            return tv;
        }

        case EXPR_WILDCARD:
            return expected ? expected : tc_mk_tvar(ctx, TC_LIT_NONE, false);

        case EXPR_SELF: {
            tc_record_decl(ctx, expr, tc_named_ref(TC_REF_SELF, sv_from_cstr("self")));
            /* A capture such as [weak self], or `guard let self`, declares
             * a new self with its own type. */
            TcSymbol *captured = tc_lookup_var_only(ctx, sv_from_cstr("self"));
            if (captured && captured->type) return captured->type;
            if (ctx->cur_self_type && !tc_without_self(ctx)) return ctx->cur_self_type;
            /* In a stored property initializer of an NSObject subclass, `self` resolves to the unbound method `self()`. */
            if (ctx->cur_owner_idx != TC_NO_INDEX && ctx->initial.kind == TC_INITIAL_PROPERTY) {
                uint32_t owner_tid = implicit_owner(ctx);
                TcMemberDef ms[4];
                uint32_t nm = tc_collect_members_rec(ctx, owner_tid, sv_from_cstr("self"), false, true, ms, 4, 0);
                for (uint32_t i = 0; i < nm; i++) {
                    if (ms[i].kind != TC_MEM_FUNC || ms[i].param_count) continue;
                    TcTypeDef *td = &ctx->typedefs[ctx->cur_owner_idx];
                    TcType *st = tc_build_owner_self_type(ctx, td, ctx->cur_owner_idx);
                    TcSpecCand cand = tc_member_to_cand(ctx, &ms[i], st, ctx->cur_owner_idx, "self");
                    tc_diag_emit(ctx, TC_DIAG_WARNING, expr->loc,
                                 "'self' refers to the method '%.*s.self', which may be unexpected",
                                 (int)td->name.len, td->name.ptr);
                    return tc_function_value(ctx, expr, &cand, 1, true, expected);
                }
            }
            tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc, "cannot find 'self' in scope");
            return tc_mk_error(ctx);
        }

        case EXPR_SUPER: {
            if (tc_without_self(ctx) && ctx->initial.kind == TC_INITIAL_PROPERTY) {
                tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc, "'super' cannot be used in a stored property initializer");
                return tc_mk_error(ctx);
            }
            if (ctx->cur_owner_idx == TC_NO_INDEX) {
                tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc, "'super' cannot be referenced outside of a class");
                return tc_mk_error(ctx);
            }
            TcTypeDef *td = &ctx->typedefs[ctx->cur_owner_idx];
            if (td->kind != TC_NOM_CLASS) {
                tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc, "'super' cannot be used in a non-class type");
                return tc_mk_error(ctx);
            }
            TcType *above = ctx->opts.image ? tc_image_superclass(ctx, tc_build_owner_self_type(ctx, td, ctx->cur_owner_idx),
                                                                  ctx->cur_owner_idx) : NULL;
            if (above) {
                tc_record_decl(ctx, expr, tc_named_ref(TC_REF_SELF, sv_from_cstr("super")));
                bool meta = ctx->cur_self_type && tc_resolve(ctx, ctx->cur_self_type)->kind == TC_TY_METATYPE;
                return meta && above->kind != TC_TY_ERROR ? tc_mk_meta(ctx, above) : above;
            }
            td = &ctx->typedefs[ctx->cur_owner_idx];
            uint32_t parents = td->inherit_count;
            const StrView *names = td->inherits, own = td->name;
            above = tc_superclass(ctx, ctx->cur_owner_idx); /* with its arguments */
            if (above) {
                tc_record_decl(ctx, expr, tc_named_ref(TC_REF_SELF, sv_from_cstr("super")));
                bool type = ctx->cur_self_type && tc_resolve(ctx, ctx->cur_self_type)->kind == TC_TY_METATYPE;
                return type ? tc_mk_meta(ctx, above) : above;
            }
            for (uint32_t i = 0; i < parents; i++) {
                StrView inh = names[i];
                uint32_t p_idx = tc_find_typedef_idx(ctx, inh);
                if (p_idx == TC_NO_INDEX) p_idx = tc_sdk_find_and_register_type(ctx, sv_empty(), inh);
                if (p_idx != TC_NO_INDEX && ctx->typedefs[p_idx].kind == TC_NOM_CLASS) {
                    TcType *st = tc_build_owner_self_type(ctx, &ctx->typedefs[p_idx], p_idx);
                    tc_record_decl(ctx, expr, tc_named_ref(TC_REF_SELF, sv_from_cstr("super")));
                    if (ctx->cur_self_type && tc_resolve(ctx, ctx->cur_self_type)->kind == TC_TY_METATYPE) {
                        return tc_mk_meta(ctx, st);
                    }
                    return st;
                }
            }
            if (tc_unread_superclass(ctx, ctx->cur_owner_idx) || !ctx->typedefs[ctx->cur_owner_idx].ast_decl)
                return tc_mk_unknown(ctx);
            tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                         "'%.*s' has no superclass", (int)own.len, own.ptr);
            return tc_mk_error(ctx);
        }

        case EXPR_KEYPATH:
            return tc_check_keypath_expr(ctx, expr, expected);

        case EXPR_IDENT: {
            StrView name = expr->as.ident.name;
            if (tc_is_builtin_binary_op_name(name) || (ctx->opts.image && spells_operator(name))) {
                return tc_check_bare_operator_ref(ctx, expr, name, expected);
            }
            bool is_glob = false;
            TcSymbol *vs = tc_lookup_var_with_scope(ctx, name, &is_glob);
            if (ctx->opts.image || tc_without_self(ctx)) {
                TcType *nearer = check_nearer_name(ctx, expr, vs != NULL, expected);
                if (nearer) return nearer;
            }
            if (vs && !is_glob) {
                tc_init_reference(ctx, vs, expr);
                tc_record_decl(ctx, expr, tc_symbol_ref(vs));
                return vs->type;
            }

            /* Members of the enclosing type shadow global vars, lets, functions and types: those of an
             * instance in a method, those of the type itself in a static one. The types around it follow. */
            TcSymbol *function = NULL;
            bool by_function = !vs && tc_lookup_funcs(ctx, name, &function, 1) &&
                               (is_outside(ctx, function) || (ctx->opts.image && function->origin == TC_ORIGIN_IMAGE));
            if ((is_glob || by_function || (!vs && !function && ctx->opts.image && names_outer_type(ctx, name))) &&
                ctx->cur_owner_idx != TC_NO_INDEX && ctx->cur_self_type) {
                TcMemberDef ms[8];
                bool fixed = ctx->cur_self_type->kind == TC_TY_METATYPE;
                uint32_t nm = tc_collect_members_rec(ctx, implicit_owner(ctx), name, fixed, !fixed, ms, 8, 0);
                for (uint32_t i = 0; i < nm; ++i) {
                    if ((ms[i].kind == TC_MEM_VAR || ms[i].kind == TC_MEM_LET) && !tc_hidden_member(ctx, &ms[i])) {
                        if (ctx->opts.image) {
                            TcType *prop = bare_property(ctx, expr, ms, nm, expected);
                            if (prop) return prop;
                            break;
                        }
                        if (prefer_member_func(ctx, ms, nm, ms[i].type, expected)) break;
                        tc_record_decl(ctx, expr, tc_member_ref(ctx, &ms[i]));
                        return ms[i].type;
                    }
                }
                if (ctx->opts.image) {
                    if (nm && (tc_member_marker(ms) || tc_hidden_member(ctx, &ms[0]))) nm = 0;
                    TcType *self = fixed ? ctx->cur_self_type->as.inner : ctx->cur_self_type;
                    TcType *hides = nm ? member_function(ctx, expr, ms, nm, self, implicit_owner(ctx), NULL, expected)
                                       : outer_static_value(ctx, expr, name, expected);
                    if (hides) return hides;
                }
            }
            if (vs) {
                /* A nested type declared inside an enclosing type shadows a global variable. */
                TcNameRef nested_ref;
                TcType *nested_owner = NULL;
                if (ctx->cur_owner_idx != TC_NO_INDEX && is_glob &&
                    tc_lookup_type_owner(ctx, name, &nested_ref, &nested_owner) &&
                    nested_ref.tid < ctx->typedef_count &&
                    (ctx->typedefs[nested_ref.tid].parent || ctx->typedefs[nested_ref.tid].outer_name_len)) {
                    return type_name_value(ctx, expr, &nested_ref, nested_owner);
                }
                tc_init_reference(ctx, vs, expr);
                tc_record_decl(ctx, expr, tc_symbol_ref(vs));
                return vs->type;
            }

            /* Free function referenced as a value */
            TcSymbol *fs[TC_MAX_OVERLOAD_CANDS];
            uint32_t nf = tc_lookup_funcs(ctx, name, fs, TC_MAX_OVERLOAD_CANDS);
            if (nf > 0) {
                TcSpecCand *cands = TC_SCRATCH_N(ctx, TcSpecCand, nf);
                for (uint32_t i = 0; i < nf; ++i) cands[i] = tc_sym_to_cand(fs[i], NULL);
                return tc_function_value(ctx, expr, cands, nf, false, expected);
            }

            uint32_t generic = 0;
            if (tc_lookup_active_gen(ctx, name, &generic)) {
                tc_record_decl(ctx, expr, tc_named_ref(TC_REF_TYPE, name));
                for (uint32_t i = 0; i < ctx->active_gen_count; ++i)
                    if (ctx->active_gens[i].id == generic && ctx->active_gens[i].is_value) return tc_mk_int(ctx);
                return tc_mk_meta(ctx, tc_mk_gen(ctx, name, generic));
            }

            /* Nominal type name used as metatype (e.g. Color.blue, Int(3.5)) */
            if (sv_eq_cstr(name, "Self") && ctx->cur_self_type) {
                if (tc_without_self(ctx) && !qualifies_type(ctx, expr)) tc_check_dynamic_self(ctx, expr->loc);
                tc_record_decl(ctx, expr, tc_named_ref(TC_REF_TYPE, name));
                return ctx->cur_self_type->kind == TC_TY_METATYPE ? ctx->cur_self_type
                                                                   : tc_mk_meta(ctx, ctx->cur_self_type);
            }
            TcNameRef named;
            TcType *alias_owner = NULL;
            if (tc_lookup_type_owner(ctx, name, &named, &alias_owner)) return type_name_value(ctx, expr, &named, alias_owner);
            if (sv_eq_cstr(name, "Any") || sv_eq_cstr(name, "AnyObject")) {
                tc_record_decl(ctx, expr, tc_named_ref(TC_REF_TYPE, name));
                return tc_mk_meta_of(ctx, sv_eq_cstr(name, "Any") ? tc_mk_any(ctx) : tc_mk_any_object(ctx));
            }

            /* Implicit self member lookup inside methods/initializers/computed properties */
            if (ctx->cur_owner_idx != TC_NO_INDEX && ctx->cur_self_type) {
                TcMemberDef ms[8];
                /* In a static context the bare name is a static member. */
                bool fixed = ctx->cur_self_type->kind == TC_TY_METATYPE;
                uint32_t nm = tc_collect_members_rec(ctx, implicit_owner(ctx), name, fixed, !fixed, ms, 8, 0);
                if (!nm && fixed) nm = tc_collect_members_rec(ctx, implicit_owner(ctx), name, false, true, ms, 8, 0);
                if (nm > 0) {
                    if (ms[0].may_be_property) return tc_mk_unknown(ctx);
                    for (uint32_t i = 0; i < nm; ++i) {
                        if (ms[i].kind != TC_MEM_VAR && ms[i].kind != TC_MEM_LET) continue;
                        if (!ms[i].is_static && tc_without_self(ctx)) return other_member(ctx, expr, name);
                        if (ctx->opts.image) {
                            TcType *prop = bare_property(ctx, expr, ms, nm, expected);
                            if (prop) return prop;
                            break;
                        }
                        TcType *pt = tc_inherited_type(ctx, &ms[i]);
                        if (prefer_member_func(ctx, ms, nm, pt, expected)) break;
                        tc_record_decl(ctx, expr, tc_member_ref(ctx, &ms[i]));
                        return pt;
                    }
                    TcType *self = ctx->cur_self_type;
                    if (self->kind == TC_TY_METATYPE) self = self->as.inner;
                    TcType *fn = member_function(ctx, expr, ms, nm, self, implicit_owner(ctx), NULL, expected);
                    if (fn) return fn;
                }
            }
            {
                TcSpecCand *cands = TC_SCRATCH_N(ctx, TcSpecCand, TC_MAX_OVERLOAD_CANDS);
                uint32_t n = tc_library_functions(ctx, tc_sv_to_cstr(&ctx->arena, name), cands, TC_MAX_OVERLOAD_CANDS);
                if (n) return tc_function_value(ctx, expr, cands, n, false, expected);
            }

            /* A nested type sees the static members of the types around it. */
            TcType *outer = outer_static_value(ctx, expr, name, expected);
            if (outer) return outer;

            /* $x and _x of a wrapped local variable. */
            if (name.len > 1 && (name.ptr[0] == '$' || name.ptr[0] == '_')) {
                TcSymbol *wrapped = tc_lookup_var_only(ctx, sv_make(name.ptr + 1, name.len - 1));
                if (wrapped && wrapped->is_wrapped) return tc_mk_unknown(ctx);
            }
            if (tc_name_may_be_imported(ctx, name)) return tc_mk_unknown(ctx);
            tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                         "cannot find '%.*s' in scope", (int)name.len, name.ptr);
            return tc_mk_error(ctx);
        }

        case EXPR_IMPLICIT_MEMBER:
            return check_implicit_member(ctx, expr, expected, false, NULL, 0, NULL, 0);

        case EXPR_MEMBER:
            return check_member_access(ctx, expr, expected, false, NULL, 0, NULL, 0);

        case EXPR_OPTIONAL_CHAIN: {
            bool in_chain = tc_expr_has_optional_chain(ctx, expr->as.unary.inner);
            TcType *it = in_chain ? check_chain_base(ctx, expr->as.unary.inner, NULL)
                                  : tc_check_expr(ctx, expr->as.unary.inner, NULL, false);
            it = tc_unwrap_alias(ctx, tc_resolve(ctx, it));
            if (it->kind != TC_TY_OPTIONAL && it->kind != TC_TY_ERROR) {
                tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                             "cannot use optional chaining on non-optional value of type '%s'",
                             tc_ty_str(ctx, it));
                return tc_mk_error(ctx);
            }
            return it;
        }

        case EXPR_FORCE_UNWRAP: {
            if (tc_expr_has_optional_chain(ctx, expr->as.unary.inner)) {
                TcType *it = check_chain_base(ctx, expr->as.unary.inner, NULL);
                it = tc_unwrap_alias(ctx, tc_resolve(ctx, it));
                if (it->kind == TC_TY_ERROR) return tc_mk_error(ctx);
                if (it->kind != TC_TY_OPTIONAL) {
                    tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                                 "cannot force unwrap value of non-optional type '%s'",
                                 tc_ty_str(ctx, it));
                    return tc_mk_error(ctx);
                }
                return tc_flatten_opt(ctx, it->as.inner);
            }
            /* In `.init(x)!` or `[.a, .b].randomElement()!` the context says which type has the member. */
            const AstExpr *lead = expected ? tc_leading_implicit_member(expr->as.unary.inner) : NULL, *outer = ctx->forced_member;
            const bool list_ctx = !lead && expected && array_member_needs_context(expr->as.unary.inner);
            TcType *opt_want = NULL;
            /* A force unwrap separates a nested call from the receiver
             * trial around it. Its own receiver may need a different result
             * to satisfy a constraint on the unwrapped value. */
            const bool saved_made_for = ctx->in_made_for;
            const bool call = expected && ctx->opts.image && expr->as.unary.inner->kind == EXPR_CALL;
            if (call) ctx->in_made_for = false;
            if (lead || list_ctx || (call && ctx->outer_call && tc_unwrap_parens(ctx->outer_call->arg) == expr &&
                                     tc_resolve(ctx, expected)->kind == TC_TY_VAR)) {
                opt_want = tc_mk_opt(ctx, expected);
            } else if (expected && expr->as.unary.inner->kind == EXPR_CALL) {
                TcType *probe = tc_try_context(ctx, expr->as.unary.inner, NULL);
                TcType *rp = probe ? tc_unwrap_alias(ctx, tc_resolve(ctx, probe)) : NULL;
                int32_t ucost = 0;
                TcType *want_opt = tc_mk_opt(ctx, expected);
                if (!rp || rp->kind == TC_TY_ERROR || rp->kind == TC_TY_VAR || tc_type_has_unknown(ctx, rp, 0) ||
                    (rp->kind == TC_TY_OPTIONAL && tc_unwrap_alias(ctx, tc_resolve(ctx, rp->as.inner))->kind == TC_TY_VAR) ||
                    (rp->kind == TC_TY_OPTIONAL && !tc_assignable(ctx, rp->as.inner, expected, &ucost) &&
                     tc_try_context(ctx, expr->as.unary.inner, want_opt)))
                    opt_want = want_opt;
            }
            if (lead) ctx->forced_member = lead;
            TcType *it = tc_check_expr(ctx, expr->as.unary.inner, opt_want, false);
            ctx->in_made_for = saved_made_for;
            ctx->forced_member = outer;
            it = tc_unwrap_alias(ctx, tc_resolve(ctx, it));
            if (it->kind == TC_TY_ERROR) return tc_mk_error(ctx);
            if (it->kind != TC_TY_OPTIONAL) {
                tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                             "cannot force unwrap value of non-optional type '%s'",
                             tc_ty_str(ctx, it));
                return tc_mk_error(ctx);
            }
            return it->as.inner;
        }

        case EXPR_ARRAY: {
            uint32_t n = expr->as.array.elem_count;
            /* An outer same-type requirement can give even an empty literal its element type. */
            TcType *open = expected ? tc_resolve(ctx, expected) : NULL;
            if (open && open->kind == TC_TY_VAR && ctx->tvars[open->as.var.id].lit_kind == TC_LIT_NONE) {
                TcType *made = tc_mk_array(ctx, tc_mk_tvar(ctx, TC_LIT_NONE, false));
                if (tc_ask_outer_call(ctx, expected, made)) expected = made;
            }
            if (n == 0) {
                if (expected && tc_inline_array_element(ctx, expected, 0, expr->loc)) return tc_resolve(ctx, expected);
                if (expected && tc_resolve(ctx, expected)->kind == TC_TY_ERROR) return tc_mk_error(ctx);
                TcType *tv = tc_mk_tvar(ctx, TC_LIT_EMPTY_ARRAY, true);
                tc_record_deferred_lit(ctx, tv->as.var.id, expr->loc);
                if (expected) {
                    TcType *re = tc_unwrap_alias(ctx, tc_resolve(ctx, expected));
                    if (re->kind == TC_TY_OPTIONAL) re = tc_unwrap_alias(ctx, tc_resolve(ctx, re->as.inner));
                    if (re->kind == TC_TY_ARRAY || re->kind == TC_TY_SET) {
                        if (re->kind == TC_TY_SET) ctx->spec_cost += tc_literal_cost(ctx, true, 0);
                        int32_t c = 0;
                        (void)tc_unify(ctx, tv, re, &c);
                        return re;
                    }
                    if (tc_literal_element(ctx, re, false, NULL) || header_option_set(ctx, re)) {
                        ctx->tvars[tv->as.var.id].bound = re;
                        ctx->spec_cost += tc_literal_cost(ctx, true, 0);
                        return re;
                    }
                    if (re->kind == TC_TY_ANY) {
                        TcType *arr = default_empty_collection(ctx, tv);
                        ctx->spec_cost += tc_conversion_cost(ctx, TC_CONV_EXISTENTIAL, 4);
                        return arr;
                    }
                    TcType *seq_elem = existential_array_element(ctx, re);
                    if (seq_elem) {
                        TcType *arr = tc_mk_array(ctx, seq_elem);
                        if (re->kind == TC_TY_VAR) {
                            int32_t c = 0;
                            (void)tc_unify(ctx, re, arr, &c);
                        }
                        ctx->tvars[tv->as.var.id].bound = arr;
                        ctx->spec_cost += tc_literal_cost(ctx, true, 0);
                        return arr;
                    }
                }
                return tv;
            }
            TcType *exp_elem = NULL, *literal = NULL;
            bool is_set = false;
            /* Elements of a collection of unknown type have an unknown context. */
            TcType *blank = unknown_context(ctx, expected) ? tc_mk_error(ctx) : NULL;
            TcType *any = mixed_elements(ctx, expected);
            if (!any) any = blank;
            if (expected) {
                TcType *re = tc_unwrap_alias(ctx, tc_resolve(ctx, expected));
                if (re->kind == TC_TY_OPTIONAL) re = tc_unwrap_alias(ctx, tc_resolve(ctx, re->as.inner));
                if (re->kind == TC_TY_ARRAY) exp_elem = re->as.inner;
                else if (re->kind == TC_TY_SET) { exp_elem = re->as.inner; is_set = true; }
                else if ((exp_elem = tc_literal_element(ctx, re, false, NULL)) != NULL) literal = re;
                else if ((exp_elem = tc_inline_array_element(ctx, re, n, expr->loc)) != NULL) literal = re;
                else if (header_option_set(ctx, re)) { exp_elem = re; literal = re; }
                else if ((exp_elem = existential_array_element(ctx, re)) != NULL) {}
                else if (re->kind == TC_TY_ERROR)
                    for (uint32_t i = 0; i < n && !exp_elem; ++i)
                        if (needs_sibling_context(expr->as.array.elems[i], 0)) exp_elem = re;
            }
            TcType *elem_ty = exp_elem ? exp_elem : tc_mk_tvar(ctx, TC_LIT_NONE, false);
            if (!exp_elem && n > 1) {
                bool nil = false, value = false;
                for (uint32_t i = 0; i < n; ++i) {
                    if (expr->as.array.elems[i]->kind == EXPR_NIL) nil = true;
                    else value = true;
                }
                if (nil && value) elem_ty = tc_mk_opt(ctx, elem_ty);
            }
            if (!exp_elem && n > 1) {
                /* Bidirectional sibling pass: check non-implicit-member elements first */
                TcType **elem_tys = ARENA_ALLOC_N(&ctx->arena, TcType *, n);
                bool any_imp = false;
                for (uint32_t i = 0; i < n; i++) {
                    if (needs_sibling_context(expr->as.array.elems[i], 0) || fails_alone(ctx, expr->as.array.elems[i])) {
                        elem_tys[i] = NULL;
                        any_imp = true;
                        continue;
                    }
                    const AstExpr *item = expr->as.array.elems[i];
                    TcType *et = tc_check_expr(ctx, item, tc_awaits_context(item, 0) ? blank : nested_context(item, any), false);
                    elem_tys[i] = et;
                    if (!fits_elements(ctx, expr, item, et, &elem_ty, exp_elem != NULL, any)) {
                        tc_diag_emit(ctx, TC_DIAG_ERROR, expr->as.array.elems[i]->loc,
                                     "cannot convert value of type '%s' to expected element type '%s'",
                                     tc_ty_str(ctx, et), tc_ty_str(ctx, elem_ty));
                        return tc_mk_error(ctx);
                    }
                }
                if (any_imp) {
                    TcType *hint = tc_unwrap_alias(ctx, tc_resolve(ctx, elem_ty));
                    if (hint->kind == TC_TY_VAR && tc_literal_default(ctx, hint)->kind == TC_TY_VAR) hint = unknown_context(ctx, hint) ? tc_mk_error(ctx) : blank;
                    for (uint32_t i = 0; i < n; i++) {
                        if (elem_tys[i] != NULL) continue;
                        const AstExpr *item = expr->as.array.elems[i];
                        TcType *et = tc_check_expr(ctx, item, sibling_hint_for(ctx, item, hint, any), false);
                        elem_tys[i] = et;
                        if (!fits_elements(ctx, expr, expr->as.array.elems[i], et, &elem_ty, exp_elem != NULL, any)) {
                            tc_diag_emit(ctx, TC_DIAG_ERROR, expr->as.array.elems[i]->loc,
                                         "cannot convert value of type '%s' to expected element type '%s'",
                                         tc_ty_str(ctx, et), tc_ty_str(ctx, elem_ty));
                            return tc_mk_error(ctx);
                        }
                    }
                }
                charge_widened_any(ctx, elem_ty, elem_tys, n);
            } else {
                for (uint32_t i = 0; i < n; i++) {
                    const AstExpr *elem = expr->as.array.elems[i];
                    TcType *want = exp_elem ? exp_elem : tc_awaits_context(elem, 0) ? blank : nested_context(elem, any);
                    TcType *et = tc_check_expr(ctx, elem, want, false);
                    if (!fits_elements(ctx, expr, elem, et, &elem_ty, exp_elem != NULL, any)) {
                        tc_diag_emit(ctx, TC_DIAG_ERROR, expr->as.array.elems[i]->loc,
                                     "cannot convert value of type '%s' to expected element type '%s'",
                                     tc_ty_str(ctx, et), tc_ty_str(ctx, elem_ty));
                        return tc_mk_error(ctx);
                    }
                }
            }
            if (n == 1 && !exp_elem) {
                TcType *made = tc_unwrap_alias(ctx, tc_resolve(ctx, elem_ty));
                if (made->kind == TC_TY_METATYPE && names_type(ctx, expr->as.array.elems[0]))
                    return tc_mk_meta(ctx, tc_mk_array(ctx, made->as.inner));
                /* [Item] with an Item from an unread module can be the name of a type too. */
                if (made->kind == TC_TY_ERROR && names_type(ctx, expr->as.array.elems[0])) return made;
            }
            if (is_set || literal) ctx->spec_cost += tc_literal_cost(ctx, true, 0);
            if (is_set) {
                tc_record_deferred_hashable(ctx, elem_ty, expr->loc, "set element");
                return tc_mk_set(ctx, elem_ty);
            }
            return literal ? literal : tc_mk_array(ctx, elem_ty);
        }

        case EXPR_DICT: {
            uint32_t n = expr->as.dict.elem_count;
            if (n == 0) {
                if (expected && tc_resolve(ctx, expected)->kind == TC_TY_ERROR) return tc_mk_error(ctx);
                TcType *tv = tc_mk_tvar(ctx, TC_LIT_EMPTY_DICT, true);
                tc_record_deferred_lit(ctx, tv->as.var.id, expr->loc);
                if (expected) {
                    TcType *re = tc_resolve(ctx, expected);
                    if (re->kind == TC_TY_DICT) {
                        int32_t c = 0;
                        (void)tc_unify(ctx, tv, re, &c);
                        return re;
                    }
                    re = tc_unwrap_alias(ctx, re);
                    if (re->kind == TC_TY_OPTIONAL) re = tc_unwrap_alias(ctx, tc_resolve(ctx, re->as.inner));
                    if (re->kind == TC_TY_ANY) {
                        TcType *dict = default_empty_collection(ctx, tv);
                        ctx->spec_cost += tc_conversion_cost(ctx, TC_CONV_EXISTENTIAL, 4);
                        return dict;
                    }
                    TcType *ev = NULL;
                    if (tc_literal_element(ctx, re, true, &ev)) {
                        ctx->tvars[tv->as.var.id].bound = re;
                        ctx->spec_cost += tc_literal_cost(ctx, true, 0);
                        return re;
                    }
                }
                return tv;
            }
            TcType *ek = NULL, *ev = NULL, *literal = NULL;
            TcType *blank = unknown_context(ctx, expected) ? tc_mk_error(ctx) : NULL;
            TcType *any = mixed_elements(ctx, expected);
            if (!any) any = blank;
            if (expected) {
                TcType *re = tc_unwrap_alias(ctx, tc_resolve(ctx, expected));
                if (re->kind == TC_TY_OPTIONAL) re = tc_unwrap_alias(ctx, tc_resolve(ctx, re->as.inner));
                if (re->kind == TC_TY_DICT) { ek = re->as.dict.key; ev = re->as.dict.val; }
                else if ((ek = tc_literal_element(ctx, re, true, &ev)) != NULL) literal = re;
            }
            TcType *kty = ek ? ek : tc_mk_tvar(ctx, TC_LIT_NONE, false);
            TcType *vty = ev ? ev : tc_mk_tvar(ctx, TC_LIT_NONE, false);
            if (!ev && n > 1) {
                bool nil = false, value = false;
                for (uint32_t i = 0; i < n; ++i) {
                    if (expr->as.dict.elems[i].value->kind == EXPR_NIL) nil = true;
                    else value = true;
                }
                if (nil && value) vty = tc_mk_opt(ctx, vty);
            }
            /* Bidirectional sibling pass when key/value expected type is absent */
            if ((!ek || !ev) && n > 1) {
                bool *k_done = ARENA_ALLOC_N(&ctx->arena, bool, n);
                bool *v_done = ARENA_ALLOC_N(&ctx->arena, bool, n);
                TcType **v_tys = ARENA_ALLOC_N(&ctx->arena, TcType *, n);
                memset(k_done, 0, sizeof(bool) * n);
                memset(v_done, 0, sizeof(bool) * n);
                memset(v_tys, 0, sizeof(TcType *) * n);
                for (uint32_t i = 0; i < n; i++) {
                    const AstExpr *key = expr->as.dict.elems[i].key;
                    if (ek || (!needs_sibling_context(key, 0) && !fails_alone(ctx, key))) {
                        TcType *kt = tc_check_expr(ctx, key, ek, false);
                        k_done[i] = true;
                        int32_t c = 0;
                        if (ek ? !tc_assignable(ctx, kt, kty, &c) : !tc_join_element(ctx, &kty, kt)) {
                            tc_diag_emit(ctx, TC_DIAG_ERROR, expr->as.dict.elems[i].key->loc,
                                         "cannot convert dictionary key of type '%s' to expected type '%s'",
                                         tc_ty_str(ctx, kt), tc_ty_str(ctx, kty));
                            return tc_mk_error(ctx);
                        }
                        if (ek && ctx->opts.image && ctx->spec_cost < 1 << 28) ctx->spec_cost += c;
                    }
                    const AstExpr *item = expr->as.dict.elems[i].value;
                    if (ev || (!needs_sibling_context(item, 0) && !fails_alone(ctx, item))) {
                        TcType *vt = tc_check_expr(ctx, item, ev ? ev : nested_context(item, any), false);
                        v_done[i] = true;
                        v_tys[i] = vt;
                        if (!fits_elements(ctx, expr, item, vt, &vty, ev != NULL, any)) {
                            tc_diag_emit(ctx, TC_DIAG_ERROR, expr->as.dict.elems[i].value->loc,
                                         "cannot convert dictionary value of type '%s' to expected type '%s'",
                                         tc_ty_str(ctx, vt), tc_ty_str(ctx, vty));
                            return tc_mk_error(ctx);
                        }
                    }
                }
                TcType *k_hint = ek ? ek : tc_unwrap_alias(ctx, tc_resolve(ctx, kty));
                if (k_hint && k_hint->kind == TC_TY_VAR) k_hint = blank;
                TcType *v_hint = ev ? ev : tc_unwrap_alias(ctx, tc_resolve(ctx, vty));
                if (v_hint && v_hint->kind == TC_TY_VAR) v_hint = blank;
                for (uint32_t i = 0; i < n; i++) {
                    if (!k_done[i]) {
                        TcType *kt = tc_check_expr(ctx, expr->as.dict.elems[i].key, k_hint, false);
                        int32_t c = 0;
                        if (ek ? !tc_assignable(ctx, kt, kty, &c) : !tc_join_element(ctx, &kty, kt)) {
                            tc_diag_emit(ctx, TC_DIAG_ERROR, expr->as.dict.elems[i].key->loc,
                                         "cannot convert dictionary key of type '%s' to expected type '%s'",
                                         tc_ty_str(ctx, kt), tc_ty_str(ctx, kty));
                            return tc_mk_error(ctx);
                        }
                        if (ek && ctx->opts.image && ctx->spec_cost < 1 << 28) ctx->spec_cost += c;
                    }
                    if (!v_done[i]) {
                        const AstExpr *item = expr->as.dict.elems[i].value;
                        TcType *vt = tc_check_expr(ctx, item, sibling_hint_for(ctx, item, v_hint, any), false);
                        v_tys[i] = vt;
                        if (!fits_elements(ctx, expr, expr->as.dict.elems[i].value, vt, &vty, ev != NULL, any)) {
                            tc_diag_emit(ctx, TC_DIAG_ERROR, expr->as.dict.elems[i].value->loc,
                                         "cannot convert dictionary value of type '%s' to expected type '%s'",
                                         tc_ty_str(ctx, vt), tc_ty_str(ctx, vty));
                            return tc_mk_error(ctx);
                        }
                    }
                }
                if (!ev) charge_widened_any(ctx, vty, v_tys, n);
            } else {
                for (uint32_t i = 0; i < n; i++) {
                    const AstExpr *key = expr->as.dict.elems[i].key, *value = expr->as.dict.elems[i].value;
                    TcType *kt = tc_check_expr(ctx, key, ek ? ek : tc_awaits_context(key, 0) ? blank : NULL, false);
                    TcType *vt = tc_check_expr(ctx, value, ev ? ev : tc_awaits_context(value, 0) ? blank : NULL,
                                               false);
                    int32_t c = 0;
                    if (ek ? !tc_assignable(ctx, kt, kty, &c) : !tc_join_element(ctx, &kty, kt)) {
                        tc_diag_emit(ctx, TC_DIAG_ERROR, expr->as.dict.elems[i].key->loc,
                                     "cannot convert dictionary key of type '%s' to expected type '%s'",
                                     tc_ty_str(ctx, kt), tc_ty_str(ctx, kty));
                        return tc_mk_error(ctx);
                    }
                    if (ek && ctx->opts.image && ctx->spec_cost < 1 << 28) ctx->spec_cost += c;
                    if (!fits_elements(ctx, expr, value, vt, &vty, ev != NULL, any)) {
                        tc_diag_emit(ctx, TC_DIAG_ERROR, expr->as.dict.elems[i].value->loc,
                                     "cannot convert dictionary value of type '%s' to expected type '%s'",
                                     tc_ty_str(ctx, vt), tc_ty_str(ctx, vty));
                        return tc_mk_error(ctx);
                    }
                }
            }
            if (n == 1 && !ev) {
                TcType *made = tc_unwrap_alias(ctx, tc_resolve(ctx, vty));
                if (made->kind == TC_TY_ERROR && names_type(ctx, expr->as.dict.elems[0].key)) return made;
            }
            tc_record_deferred_hashable(ctx, kty, expr->loc, "dictionary key");
            if (literal) ctx->spec_cost += tc_literal_cost(ctx, true, 0);
            return literal ? literal : tc_mk_dict(ctx, kty, vty);
        }

        case EXPR_TUPLE: {
            uint32_t n = expr->as.tuple.elem_count;
            if (n == 0) return tc_mk_void(ctx);
            if (n == 1 && expr->as.tuple.elems[0].label.len == 0 && expr->as.tuple.elems[0].value->kind != EXPR_REPEAT) {
                return tc_check_expr(ctx, expr->as.tuple.elems[0].value, expected, false);
            }
            TcType *re = expected ? tc_unwrap_alias(ctx, tc_resolve(ctx, expected)) : NULL;
            if (re && re->kind == TC_TY_OPTIONAL)
                re = tc_unwrap_alias(ctx, tc_resolve(ctx, re->as.inner));
            TcTupleElem *es = ARENA_ALLOC_N(&ctx->arena, TcTupleElem, n);
            for (uint32_t i = 0; i < n; i++) es[i].label = arena_copy_sv(&ctx->arena, expr->as.tuple.elems[i].label);
            const TcTupleElem *want = re && re->kind == TC_TY_TUPLE ? re->as.tuple.elems : NULL;
            const uint32_t *order = want && re->as.tuple.count == n ? tc_order_by_label(ctx, es, want, n) : NULL;
            uint32_t *to = order ? ARENA_ALLOC_N(&ctx->arena, uint32_t, n) : NULL;
            for (uint32_t i = 0; order && i < n; i++) to[order[i]] = i;
            for (uint32_t i = 0; i < n; i++) {
                TcType *ee = want && i < re->as.tuple.count ? want[to ? to[i] : i].type
                    : tc_leftover_context(ctx, expr->as.tuple.elems[i].value, re);
                es[i].type = tc_check_expr(ctx, expr->as.tuple.elems[i].value, ee, false);
            }
            return tc_mk_tuple(ctx, es, n);
        }

        case EXPR_SUBSCRIPT:
            return check_subscript_expr(ctx, expr, expected, false);

        case EXPR_SPECIALIZE: {
            /* Generic explicit specialization foo<Bar> */
            TcType *alias = specialized_alias(ctx, expr);
            if (alias) return alias;
            const AstExpr *name = expr->as.specialize.base;
            TcType *want = ctx->opts.language_mode == 5 && expected ? tc_unwrap_alias(ctx, tc_resolve(ctx, expected)) : NULL;
            while (want && want->kind == TC_TY_OPTIONAL) want = tc_unwrap_alias(ctx, tc_resolve(ctx, want->as.inner));
            bool function = want && want->kind == TC_TY_FUNC && legacy_function_name(ctx, expr);
            TcType *bt = tc_check_expr(ctx, name, function ? expected : NULL, false);
            bt = tc_resolve(ctx, bt);
            const TcDeclRef *base = tc_expr_decl(ctx, expr->as.specialize.base);
            if (bt->kind == TC_TY_METATYPE && base && (base->kind == TC_REF_VAR || base->kind == TC_REF_PROPERTY)) {
                tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc, "cannot specialize non-generic type '%s'", tc_ty_str(ctx, bt->as.inner));
                return tc_mk_error(ctx);
            }
            bool init = base && base->kind == TC_REF_INIT && name->kind == EXPR_MEMBER &&
                        sv_eq_cstr(name->as.member.member.name, "init");
            if (bt->kind == TC_TY_FUNC && (ctx->silent || init || (base && (base->kind == TC_REF_FUNC || base->kind == TC_REF_METHOD)))) {
                if (ctx->opts.language_mode && ctx->opts.language_mode < 6u) {
                    if (function) {
                        for (uint32_t i = 0; i < expr->as.specialize.type_arg_count; ++i)
                            (void)tc_resolve_ast_type(ctx, expr->as.specialize.type_args[i]);
                        if (base && !ctx->silent) tc_record_decl(ctx, expr, *base);
                    }
                    tc_diag_emit(ctx, TC_DIAG_WARNING, expr->loc, "cannot explicitly specialize a generic function");
                    return bt;
                }
                tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc, "cannot explicitly specialize a generic function");
                return tc_mk_error(ctx);
            }
            if (bt->kind == TC_TY_METATYPE &&
                bt->as.inner->kind == TC_TY_NOMINAL &&
                expr->as.specialize.type_arg_count > 0) {
                uint32_t na = expr->as.specialize.type_arg_count;
                uint32_t tid = bt->as.inner->as.nominal.type_def_idx;
                TcType *in = bt->as.inner;
                /* A nested type takes the arguments of its owner first. */
                uint32_t outer = tid < ctx->typedef_count && ctx->typedefs[tid].ast_decl ? ctx->typedefs[tid].outer_gens : 0;
                if (outer > in->as.nominal.type_arg_count) outer = 0;
                /* A pack takes any number of arguments. */
                for (uint32_t i = outer; tid < ctx->typedef_count && i < ctx->typedefs[tid].gen_param_count; ++i) {
                    if (!ctx->typedefs[tid].gen_params[i].is_pack) continue;
                    uint32_t total = in->as.nominal.type_arg_count;
                    TcType **all = ARENA_ALLOC_N(&ctx->arena, TcType *, total);
                    for (uint32_t k = 0; k < total; ++k) all[k] = k < outer ? in->as.nominal.type_args[k] : tc_mk_unknown(ctx);
                    TcType **given = ARENA_ALLOC_N(&ctx->arena, TcType *, na);
                    for (uint32_t k = 0; k < na; ++k) {
                        given[k] = tc_resolve_open_type(ctx, expr->as.specialize.type_args[k]);
                        if (outer + k < i) all[outer + k] = given[k];
                    }
                    /* A type has one pack at most, which takes what the others leave. */
                    const uint32_t others = total - outer - 1u;
                    if (ctx->opts.image && na >= others) {
                        all[i] = tc_mk_pack(ctx, given + (i - outer), na - others);
                        for (uint32_t k = i + 1u; k < total; ++k) all[k] = given[na - (total - k)];
                    }
                    return tc_mk_meta(ctx, tc_apply_type_args(ctx, tid, all, total));
                }
                if (tid < ctx->typedef_count && ctx->typedefs[tid].ast_decl &&
                    ctx->typedefs[tid].kind != TC_NOM_PROTOCOL && ctx->typedefs[tid].gen_param_count != na + outer) {
                    tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                                 "generic type specialized with %u argument(s), expected %u",
                                 na, ctx->typedefs[tid].gen_param_count - outer);
                    return tc_mk_error(ctx);
                }
                TcType **gargs = ARENA_ALLOC_N(&ctx->arena, TcType *, na + outer);
                for (uint32_t i = 0; i < outer; i++) gargs[i] = in->as.nominal.type_args[i];
                for (uint32_t i = 0; i < na; i++) {
                    gargs[outer + i] = tc_resolve_open_type(ctx, expr->as.specialize.type_args[i]);
                }
                if (sv_eq_cstr(in->as.nominal.name, "Array") && na == 1) return tc_mk_meta(ctx, tc_mk_array(ctx, gargs[0]));
                if (sv_eq_cstr(in->as.nominal.name, "Set") && na == 1) return tc_mk_meta(ctx, tc_mk_set(ctx, gargs[0]));
                if (sv_eq_cstr(in->as.nominal.name, "Optional") && na == 1) return tc_mk_meta(ctx, tc_mk_opt(ctx, gargs[0]));
                if (sv_eq_cstr(in->as.nominal.name, "Dictionary") && na == 2) return tc_mk_meta(ctx, tc_mk_dict(ctx, gargs[0], gargs[1]));
                return tc_mk_meta(ctx, tc_mk_nominal(ctx, in->as.nominal.module, in->as.nominal.name,
                                                     gargs, na + outer, in->as.nominal.type_def_idx));
            }
            if (bt->kind == TC_TY_METATYPE && expr->as.specialize.type_arg_count) {
                AstType *const *given = expr->as.specialize.type_args;
                uint32_t na = expr->as.specialize.type_arg_count;
                TcTypeKind kind = tc_resolve(ctx, bt->as.inner)->kind;
                if (kind == TC_TY_OPTIONAL && na == 1u)
                    return tc_mk_meta(ctx, tc_mk_opt(ctx, tc_resolve_open_type(ctx, given[0])));
                if (kind == TC_TY_ARRAY && na == 1u)
                    return tc_mk_meta(ctx, tc_mk_array(ctx, tc_resolve_open_type(ctx, given[0])));
                if (kind == TC_TY_SET && na == 1u)
                    return tc_mk_meta(ctx, tc_mk_set(ctx, tc_resolve_open_type(ctx, given[0])));
                if (kind == TC_TY_DICT && na == 2u)
                    return tc_mk_meta(ctx, tc_mk_dict(ctx, tc_resolve_open_type(ctx, given[0]),
                                                      tc_resolve_open_type(ctx, given[1])));
            }
            return bt;
        }

        case EXPR_CALL: {
            if (is_compound_name(expr)) return check_compound_name(ctx, expr, expected);
            const AstExpr *raw_callee = expr->as.call.callee;
            const AstExpr *callee = tc_unwrap_parens(raw_callee);
            if (legacy_function_name(ctx, callee)) {
                for (uint32_t i = 0; i < callee->as.specialize.type_arg_count; ++i)
                    (void)tc_resolve_ast_type(ctx, callee->as.specialize.type_args[i]);
                raw_callee = callee = callee->as.specialize.base;
            }
            const AstCallArg *args = expr->as.call.args;
            uint32_t ac = expr->as.call.arg_count;
            const AstTrailingClosure *trailers = expr->as.call.trailers;
            uint32_t tc = expr->as.call.trailer_count;

            /* `f(a:b:)` names a function by its labels and passes no values. */
            if (ac && !args[0].value) {
                (void)tc_check_expr(ctx, raw_callee, NULL, false);
                return tc_mk_unknown(ctx);
            }

            if (callee != raw_callee && is_init_delegation(ctx, callee)) {
                tc_diag_emit(ctx, TC_DIAG_ERROR, callee->loc,
                             "cannot reference initializer delegation as function value");
                return tc_mk_error(ctx);
            }

            /* Compound-name call: S.init(x:)(1), String.init(_:)(42), (S.init(x:))(1) */
            if (is_compound_name(callee)) {
                TcType *rt = call_compound_name(ctx, expr, callee, expected);
                if (rt) return rt;
                callee = raw_callee;
            }

            /* 1. Contextual implicit member call: .some(x), .system(size: 16), .init(...) */
            if (callee->kind == EXPR_IMPLICIT_MEMBER) {
                TcType *rt = check_implicit_member(ctx, callee, expected, true, args, ac, trailers, tc);
                set_callee_type(ctx, callee, rt);
                propagate_paren_type(ctx, raw_callee, callee);
                return rt;
            }

            /* 2. Member call: obj.method(...) or Type.init(...) or Type.staticMethod(...) */
            if (callee->kind == EXPR_MEMBER) {
                TcType *rt = check_member_access(ctx, callee, expected, true, args, ac, trailers, tc);
                set_callee_type(ctx, callee, rt);
                propagate_paren_type(ctx, raw_callee, callee);
                const TcDeclRef *called = tc_expr_decl(ctx, callee);
                if (!ctx->opts.image && called && called->kind == TC_REF_METHOD && called->declaration &&
                    (called->declaration->mods & MOD_OPTIONAL)) {
                    tc_diag_emit(ctx, TC_DIAG_ERROR, callee->loc, "value of the optional requirement '%.*s' must be unwrapped",
                                 (int)callee->as.member.member.name.len, callee->as.member.member.name.ptr);
                    return tc_mk_error(ctx);
                }
                return rt;
            }

            callee = raw_callee;

            /* `value.name?(...)` calls the method if the type of the value has it. */
            if (!ctx->opts.image && callee->kind == EXPR_OPTIONAL_CHAIN && optional_requirement(ctx, callee->as.unary.inner)) {
                const AstExpr *member = callee->as.unary.inner;
                TcType *rt = check_member_access(ctx, member, NULL, true, args, ac, trailers, tc);
                set_callee_type(ctx, member, rt);
                tc_set_expr_type(ctx, callee, tc_expr_type(ctx, member));
                return tc_resolve(ctx, rt)->kind == TC_TY_ERROR ? rt : tc_flatten_opt(ctx, rt);
            }

            /* 3. Ident call: local closure var, free func overloads, struct/class init, or implicit self method */
            if (callee->kind == EXPR_IDENT) {
                StrView name = callee->as.ident.name;
                char nbuf[128];
                copy_call_name(nbuf, sizeof(nbuf), name);

                TcType *dynamic = tc_dynamic_type_call(ctx, expr);
                if (dynamic) return dynamic;

                TcSpecCand *cands = TC_SCRATCH_N(ctx, TcSpecCand, TC_MAX_OVERLOAD_CANDS);
                uint32_t nc = 0;

                /* Local variable of function type */
                bool global = false;
                TcSymbol *vs = tc_lookup_var_with_scope(ctx, name, &global);
                NameScope at = {0};
                if (ctx->opts.image || tc_without_self(ctx)) at = find_name(ctx, name);
                if (at.function_count || at.level == NAME_MEMBER || at.level == NAME_AROUND) vs = NULL;
                TcSymbol *outside = NULL;
                if (at.level == NAME_OTHER_MEMBER && (vs || tc_lookup_funcs(ctx, name, &outside, 1)))
                    return other_member(ctx, callee, name);
                if (at.level == NAME_AROUND) {
                    TcType *owner = tc_build_owner_self_type(ctx, &ctx->typedefs[at.tid], at.tid);
                    uint32_t nm = keep_callable(ctx, at.members, at.member_count, owner, at.tid, args, ac, trailers, tc, expected);
                    if (nm && (at.members[0].kind == TC_MEM_VAR || at.members[0].kind == TC_MEM_LET))
                        return tc_call_value(ctx, nbuf, expr, tc_check_expr(ctx, callee, NULL, false),
                                             tc_member_ref(ctx, &at.members[0]), expected);
                }
                bool nearer = at.level != NAME_OUTSIDE && at.level != NAME_OTHER_MEMBER;
                if (vs && global && !ctx->opts.image && owner_can_call(ctx, name)) vs = NULL;
                if (vs && global && !tc_lookup_type(ctx, name, &(TcNameRef){0})) {
                    TcType *vt = tc_unwrap_alias(ctx, tc_resolve(ctx, vs->type));
                    TcSymbol *overloads[1];
                    if (vt->kind != TC_TY_FUNC && vt->kind != TC_TY_METATYPE &&
                        vt->kind != TC_TY_VAR && vt->kind != TC_TY_ERROR &&
                        !tc_type_has_unknown(ctx, vt, 0) &&
                        tc_lookup_funcs(ctx, name, overloads, 1) > 0) {
                        uint32_t vtid = tc_get_type_def_for_type(ctx, vt);
                        uint32_t nca = 0;
                        if (vtid != TC_NO_INDEX)
                            (void)tc_all_members(ctx, vtid, sv_from_cstr("callAsFunction"), false, true, &nca);
                        if (!nca) vs = NULL;
                    }
                }
                if (vs && global && ctx->cur_owner_idx != TC_NO_INDEX) {
                    TcNameRef nested_ref;
                    if (tc_lookup_type(ctx, name, &nested_ref) && nested_ref.tid < ctx->typedef_count &&
                        (ctx->typedefs[nested_ref.tid].parent || ctx->typedefs[nested_ref.tid].outer_name_len)) {
                        vs = NULL;
                    }
                }
                if (vs) {
                    tc_init_reference(ctx, vs, callee);
                    TcDeclRef ref = tc_symbol_ref(vs);
                    tc_set_expr_type(ctx, callee, vs->type);
                    tc_record_decl(ctx, callee, ref);
                    return tc_call_value(ctx, nbuf, expr, vs->type, ref, expected);
                }

                /* Free function overloads */
                TcSymbol *fs[TC_MAX_OVERLOAD_CANDS];
                uint32_t nf = nearer ? at.function_count : tc_lookup_funcs(ctx, name, fs, TC_MAX_OVERLOAD_CANDS);
                if (nearer && nf) memcpy(fs, at.functions, nf * sizeof(*fs));
                uint32_t file_level = nf;
                for (uint32_t i = 0; i < nf && nc < TC_MAX_OVERLOAD_CANDS; i++) {
                    if (!fs[i]->image_id && !is_outside(ctx, fs[i])) file_level = 0;
                    cands[nc++] = tc_sym_to_cand(fs[i], nbuf);
                }

                /* Implicit self method inside type body, which hides a function of the file */
                if (ctx->cur_owner_idx != TC_NO_INDEX && !at.function_count) {
                    TcType *self = ctx->cur_self_type;
                    bool on_type = self && self->kind == TC_TY_METATYPE;
                    if (on_type) self = self->as.inner;
                    const uint32_t owner = implicit_owner(ctx);
                    uint32_t nm = at.member_count;
                    TcMemberDef *ms = at.members;
                    /* The scope search already collected this overload set. A
                     * variable receiver may have resolved to a metatype there. */
                    if (!ctx->opts.image || at.level != NAME_MEMBER || at.tid != owner || !ctx->cur_self_type || ctx->cur_self_type->kind == TC_TY_VAR)
                        ms = tc_all_members(ctx, owner, name, on_type, !on_type, &nm);
                    if (!on_type) local_actor_entries(ctx, owner, ms, nm);
                    if (nm && ((nf && tc_hidden_member(ctx, &ms[0])) ||
                               (tc_member_marker(ms) && (nf || names_outer_type(ctx, name))))) nm = 0;
                    cands = with_room(ctx, cands, nc, nm);
                    nm = keep_callable(ctx, ms, nm, self, owner, args, ac, trailers, tc, expected);
                    /* Also where only the function outside takes these arguments. */
                    if (ctx->opts.image && nc <= file_level && nm && ms[0].kind == TC_MEM_FUNC) nc = file_level = 0;
                    for (uint32_t i = 0; i < nm; i++) {
                        if (ms[i].kind != TC_MEM_FUNC && !(on_type && ms[i].kind == TC_MEM_CASE && ms[i].param_count))
                            continue;
                        cands[nc++] = tc_member_to_cand(ctx, &ms[i], self, owner, nbuf);
                    }
                    /* The language keeps an exception for these two names of the library. */
                    if (ctx->opts.image && file_level && nc > nf && !sv_eq_cstr(name, "min") && !sv_eq_cstr(name, "max")) {
                        nc -= nf;
                        memmove(cands, cands + nf, sizeof(*cands) * nc);
                        file_level = 0;
                    }
                    /* `method(instance)` in a static context gives the method bound to it. */
                    TcMemberDef of_instance;
                    if ((ctx->opts.image || tc_without_self(ctx)) && on_type && !nc && !nm &&
                        tc_collect_members_rec(ctx, implicit_owner(ctx), name, false, true, &of_instance, 1, 0) &&
                        of_instance.kind == TC_MEM_FUNC && !tc_lookup_type(ctx, name, &(TcNameRef){0})) {
                        TcType *type = tc_check_expr(ctx, callee, NULL, false);
                        const TcDeclRef *method = tc_expr_decl(ctx, callee);
                        return tc_call_value(ctx, nbuf, expr, type, method ? *method : (TcDeclRef){0}, expected);
                    }
                    for (uint32_t i = 0; i < nm; i++) {
                        if ((ms[i].kind == TC_MEM_VAR || ms[i].kind == TC_MEM_LET) && nc <= file_level) {
                            /* A property of the current type, called as a function. */
                            TcType *type = tc_check_expr(ctx, callee, NULL, false);
                            return tc_call_value(ctx, nbuf, expr, type, tc_member_ref(ctx, &ms[i]), expected);
                        }
                    }
                }
                if (!nc) {
                    TcMemberDef ms[16];
                    uint32_t outer = TC_NO_INDEX, nm = tc_outer_static_members(ctx, name, ms, 16, &outer);
                    for (uint32_t i = 0; i < nm; ++i)
                        if (ms[i].kind == TC_MEM_FUNC || (ms[i].kind == TC_MEM_CASE && ms[i].param_count))
                            cands[nc++] = tc_member_to_cand(ctx, &ms[i], tc_build_owner_self_type(
                                              ctx, &ctx->typedefs[outer], outer), outer, nbuf);
                }

                /* Type initializer call: Foo(...) */
                bool self_init = sv_eq_cstr(name, "Self") && ctx->cur_self_type && ctx->cur_owner_idx != TC_NO_INDEX;
                if (self_init && !nc) tc_check_dynamic_self(ctx, callee->loc);
                TcNameRef named = {.tid = self_init ? ctx->cur_owner_idx : TC_NO_INDEX};
                TcType *alias_owner = NULL;
                uint32_t param = 0;
                TcType *aliased = NULL, *made = NULL;
                if (!self_init && tc_lookup_active_gen(ctx, name, &param)) {
                    /* T(...) calls an initializer that a bound of T requires. */
                    if (!nc) {
                        TcType *gen = tc_mk_gen(ctx, name, param);
                        TcType *target = ctx->opts.image && ctx->body_eq_count ? tc_unwrap_alias(ctx, tc_body_type(ctx, gen)) : gen;
                        tc_record_decl(ctx, callee, tc_named_ref(TC_REF_TYPE, name));
                        tc_set_expr_type(ctx, callee, tc_mk_meta(ctx, target));
                        return check_construction(ctx, expr, target, nbuf, args, ac, trailers, tc, expected);
                    }
                } else if (!self_init && !nearer) {
                    (void)tc_lookup_type_owner(ctx, name, &named, &alias_owner);
                }
                uint32_t tid = named.tid;
                if (named.alias || alias_owner || (tid != TC_NO_INDEX && !self_init &&
                                                    (tc_alias_target(ctx, tid) || tc_inherited_owner(ctx, tid)))) {
                    TcType *meta = type_name_value(ctx, callee, &named, alias_owner);
                    aliased = tc_unwrap_alias(ctx, meta->as.inner);
                    if (aliased->kind == TC_TY_ERROR && !nc) return aliased;
                    if (aliased->kind == TC_TY_TUPLE && !nc) {
                        tc_set_expr_type(ctx, callee, meta);
                        return check_construction(ctx, expr, aliased, nbuf, args, ac, trailers, tc, expected);
                    }
                    tid = tc_get_type_def_for_type(ctx, aliased);
                }
                if (tid != TC_NO_INDEX) {
                    TcTypeDef *td = &ctx->typedefs[tid];
                    {
                        uint32_t nm;
                        TcMemberDef *ms = collect_inits(ctx, tid, expr->as.call.args, ac, &nm);
                        cands = with_room(ctx, cands, nc, nm);
                        /* Re-fetch td after collect_members_rec (which may grow ctx->typedefs) */
                        td = &ctx->typedefs[tid];
                        /* Construct fresh type args for generic nominal init (e.g. Box(value: 42)) */
                        TcType *inst_self = NULL;
                        if (self_init) {
                            inst_self = ctx->cur_self_type;
                            if (inst_self->kind == TC_TY_METATYPE) inst_self = inst_self->as.inner;
                        } else if (aliased) {
                            inst_self = aliased;
                        } else if (td->gen_param_count > 0) {
                            TcType **fargs = ARENA_ALLOC_N(&ctx->arena, TcType *, td->gen_param_count);
                            for (uint32_t g = 0; g < td->gen_param_count; g++) {
                                /* Inside of a generic type its bare name, and that of a type nested in it, keeps
                                 * the parameters that are in scope: Box(1) in Box<T> makes a Box<T>. */
                                fargs[g] = tc_gen_is_active(ctx, td->gen_params[g].id) ? tc_mk_own_arg(ctx, &td->gen_params[g])
                                                                                      : tc_mk_tvar(ctx, TC_LIT_NONE, false);
                            }
                            if (sv_eq_cstr(td->name, "Array") && td->gen_param_count == 1) inst_self = tc_mk_array(ctx, fargs[0]);
                            else if (sv_eq_cstr(td->name, "Set") && td->gen_param_count == 1) inst_self = tc_mk_set(ctx, fargs[0]);
                            else if (sv_eq_cstr(td->name, "Optional") && td->gen_param_count == 1) inst_self = tc_mk_opt(ctx, fargs[0]);
                            else if (sv_eq_cstr(td->name, "Dictionary") && td->gen_param_count == 2) inst_self = tc_mk_dict(ctx, fargs[0], fargs[1]);
                            else inst_self = tc_mk_nominal(ctx, td->module, td->name, fargs, td->gen_param_count, tid);
                        } else {
                            inst_self = tc_build_owner_self_type(ctx, td, tid);
                        }
                        made = inst_self;
                        /* A literal passed alone becomes the value itself when the type accepts it. */
                        TcType *literal = nc || self_init || !(td->ast_decl || ctx->opts.image) ? NULL
                            : literal_construction(ctx, tc_resolve(ctx, made), expr->as.call.args, ac, tc);
                        if (literal) {
                            tc_record_decl(ctx, callee, tc_type_ref(ctx, tid));
                            tc_set_expr_type(ctx, callee, tc_mk_meta(ctx, literal));
                            return literal;
                        }
                        for (uint32_t i = 0; i < nm; i++) {
                            if (ms[i].kind == TC_MEM_INIT) {
                                cands[nc] = tc_member_to_cand(ctx, &ms[i], inst_self, tid, nbuf);
                                cands[nc].ret_type = tc_init_result(ctx, inst_self, ms[i].is_failable_init, ms[i].is_forced_init);
                                ++nc;
                            }
                        }
                    }
                    if (!self_init && !aliased) cands = with_rivals(ctx, name, nbuf, tid, args, ac, cands, &nc);
                }

                if (nc == 0) nc = tc_library_functions(ctx, nbuf, cands, TC_MAX_OVERLOAD_CANDS);

                /* RSWK1 SDK free functions */
                if (nc == 0 && ctx->opts.sdk && !ctx->opts.image) {
                    for (uint32_t im = 0; im < ctx->import_count; im++) {
                        char mbuf[64];
                        StrView mod = ctx->imports[im];
                        if (mod.len == 0 || mod.len >= sizeof(mbuf)) continue;
                        memcpy(mbuf, mod.ptr, mod.len);
                        mbuf[mod.len] = '\0';
                        size_t sfc = 0;
                        const SdkFunc *sfs = sdk_find_funcs(ctx->opts.sdk, mbuf, nbuf, &sfc);
                        for (size_t k = 0; k < sfc && nc < TC_MAX_OVERLOAD_CANDS; k++) {
                            TcSpecCand cc;
                            memset(&cc, 0, sizeof(cc));
                            cc.debug_name = nbuf;
                            cc.is_from_sdk = true;
                            cc.is_disfavored = (sfs[k].flags & SDK_MEM_FLAG_DISFAVORED) != 0;
                            cc.is_throws = (sfs[k].flags & SDK_MEM_FLAG_THROWING) != 0;
                            const char *rt = sdk_str(ctx->opts.sdk, sfs[k].return_type_off);
                            cc.ret_type = (rt && rt[0]) ? tc_parse_sdk_type_sv(ctx, sv_from_cstr(rt), NULL, 0) : tc_mk_void(ctx);
                            const char *lbls = sdk_str(ctx->opts.sdk, sfs[k].param_labels_off);
                            const char *pts = sdk_str(ctx->opts.sdk, sfs[k].param_types_off);
                            TcFuncParamInfo tmp[TC_MAX_ARGS];
                            uint32_t np = 0;
                            if (pts && pts[0]) {
                                const char *lp = lbls ? lbls : "";
                                const char *pp = pts;
                                while (*pp && np < TC_MAX_ARGS) {
                                    const char *ps = pp;
                                    while (*pp && *pp != ';') pp++;
                                    StrView psv = tc_sv_trim(sv_make(ps, (uint32_t)(pp - ps)));
                                    if (*pp == ';') pp++;
                                    const char *ls = lp;
                                    while (*lp && *lp != ':') lp++;
                                    StrView lsv = sv_make(ls, (uint32_t)(lp - ls));
                                    if (*lp == ':') lp++;
                                    if (lsv.len == 0) lsv = sv_from_cstr("_");
                                    if (sv_eq_cstr(psv, "()")) continue;
                                    memset(&tmp[np], 0, sizeof(tmp[np]));
                                    tmp[np].label = arena_copy_sv(&ctx->arena, lsv);
                                    tmp[np].type = tc_parse_sdk_type_sv(ctx, psv, NULL, 0);
                                    tmp[np].is_variadic = (psv.len > 3 && memcmp(psv.ptr + psv.len - 3, "...", 3) == 0);
                                    tmp[np].facts = tc_param_facts_text(ctx, psv, tmp[np].type, tmp[np].is_variadic);
                                    np++;
                                }
                            }
                            if (np > 0) {
                                cc.params = tc_alloc_params(ctx, np);
                                memcpy(cc.params, tmp, sizeof(TcFuncParamInfo) * np);
                                cc.param_count = np;
                            }
                            cands[nc++] = cc;
                        }
                        if (nc > 0) break;
                    }
                }

                /* A stored function of the enclosing type is called as a value below. */
                TcMemberDef stored = {0};
                bool as_value = !nc && ctx->cur_owner_idx != TC_NO_INDEX &&
                    tc_collect_members_rec(ctx, implicit_owner(ctx), name, false, true, &stored, 1, 0) &&
                    (stored.kind == TC_MEM_VAR || stored.kind == TC_MEM_LET) && stored.type &&
                    tc_unwrap_alias(ctx, tc_resolve(ctx, stored.type))->kind == TC_TY_FUNC;
                TcType *result = as_value || !tc || !made ? NULL : tc_call_made_value(ctx, expr, made, cands, nc, expected);
                if (result) return result;
                if (!as_value)
                    return tc_resolve_overload_call(ctx, nbuf, cands, nc, args, ac, trailers, tc, expected, expr->loc);
            }

            /* x.f?(a: 1) of a method that x may lack chooses it by its labels, as x.f(a: 1) does. */
            bool forced = callee->kind == EXPR_FORCE_UNWRAP;
            if ((forced || callee->kind == EXPR_OPTIONAL_CHAIN) && asks_requirement(ctx, callee->as.unary.inner)) {
                const AstExpr *method = callee->as.unary.inner, *asked = ctx->asked_member;
                ctx->asked_member = method;
                TcType *rt = check_member_access(ctx, method, forced ? expected : NULL, true, args, ac, trailers, tc);
                ctx->asked_member = asked;
                const TcDeclRef *chosen = tc_expr_decl(ctx, expr);
                if (chosen) tc_record_decl(ctx, method, *chosen);
                return forced || ctx->inner_call == expr ? rt : tc_flatten_opt(ctx, rt);
            }

            /* 4. Calling an arbitrary expression (closure literal IIFE, specialized type init Box<Int>(...), etc.) */
            if (callee->kind == EXPR_CLOSURE && expected && tc_resolve(ctx, expected)->kind != TC_TY_VAR)
                ctx->called_result = expected;
            const AstExpr *made = callee;
            while (made->kind == EXPR_TUPLE && made->as.tuple.elem_count == 1 && !made->as.tuple.elems[0].label.len)
                made = made->as.tuple.elems[0].value;
            bool chained = made->kind == EXPR_CALL || made->kind == EXPR_BINARY;
            bool chained_opt = callee->kind != EXPR_OPTIONAL_CHAIN && tc_expr_has_optional_chain(ctx, callee);
            TcType *around = ctx->applied, *open = chained ? tc_mk_tvar(ctx, TC_LIT_NONE, false) : NULL;
            if (callee->kind == EXPR_CLOSURE && !open && ac + tc > 0 &&
                (callee->as.closure.param_count == 0 || callee->as.closure.param_count == ac + tc)) {
                uint32_t total = ac + tc;
                TcFuncParam *ps = TC_SCRATCH_N(ctx, TcFuncParam, total);
                memset(ps, 0, sizeof(*ps) * total);
                for (uint32_t i = 0; i < total; ++i) {
                    const AstExpr *arg = i < ac ? args[i].value : trailers[i - ac].closure;
                    bool is_io = arg && (arg->kind == EXPR_INOUT ||
                                         (arg->kind == EXPR_PREFIX && arg->as.op_expr.rhs && sv_eq_cstr(arg->as.op_expr.op, "&")));
                    ps[i].is_inout = is_io;
                    bool has_annot = i < callee->as.closure.param_count && callee->as.closure.params[i].type != NULL;
                    TcType *pt = NULL;
                    if (arg && !has_annot && arg->kind != EXPR_CLOSURE && !tc_awaits_context(arg, 0)) {
                        bool silent = ctx->silent, failed = ctx->spec_had_error;
                        uint32_t mark = tc_trail_mark(ctx);
                        ctx->silent = true;
                        ctx->spec_had_error = false;
                        const AstExpr *probe = is_io ? (arg->kind == EXPR_INOUT ? arg->as.unary.inner : arg->as.op_expr.rhs) : arg;
                        pt = tc_check_expr(ctx, probe, NULL, is_io);
                        if (pt && ctx->opts.image) pt = tc_image_written_out(ctx, pt);
                        if (ctx->spec_had_error || (pt && tc_resolve(ctx, pt)->kind == TC_TY_ERROR)) pt = NULL;
                        tc_trail_rollback(ctx, mark);
                        ctx->silent = silent;
                        ctx->spec_had_error = failed;
                    }
                    ps[i].type = pt ? pt : tc_mk_tvar(ctx, TC_LIT_NONE, false);
                }
                TcType *ret_hint = expected && tc_resolve(ctx, expected)->kind != TC_TY_VAR
                                 ? expected : tc_mk_tvar(ctx, TC_LIT_NONE, false);
                open = tc_mk_func(ctx, ps, total, ret_hint, false, false);
            }
            ctx->applied = open;
            TcType *ct = chained_opt ? check_chain_base(ctx, callee, open) : tc_check_expr(ctx, callee, open, false);
            ctx->applied = around;
            ctx->called_result = NULL;
            ct = tc_unwrap_alias(ctx, tc_resolve(ctx, ct));
            bool optional_call = callee->kind == EXPR_OPTIONAL_CHAIN && ct->kind == TC_TY_OPTIONAL;
            if (optional_call) ct = tc_unwrap_alias(ctx, tc_resolve(ctx, ct->as.inner));
            else ct = tc_force_implicit(ctx, ct);
            if (optional_call) tc_set_expr_type(ctx, callee, ct);
            if (ct->kind == TC_TY_ERROR) return tc_mk_error(ctx);

            /* Specializing a nominal callee does not turn a literal construction
             * into a search for an unlabeled initializer. */
            if (callee->kind == EXPR_SPECIALIZE && ct->kind == TC_TY_METATYPE) {
                TcType *literal = literal_construction(ctx, tc_resolve(ctx, ct->as.inner), args, ac, tc);
                if (literal) return literal;
            }
            const TcDeclRef *named = tc_expr_decl(ctx, callee);
            TcDeclRef ref = named ? *named : (TcDeclRef){0};
            bool opt_result = optional_call || chained_opt;
            TcType *result = tc_call_value(ctx, "closure", expr, ct, ref, opt_result ? NULL : expected);
            if (chained && !expected && ct->kind == TC_TY_FUNC && tc_resolve(ctx, result)->kind != TC_TY_ERROR &&
                tc_type_is_open(ctx, ct) && !tc_type_has_unknown(ctx, ct, 0))
                tc_diag_emit(ctx, TC_DIAG_ERROR, callee->loc, "generic parameter could not be inferred");
            return opt_result && ctx->inner_call != expr ? tc_flatten_opt(ctx, result) : result;
        }

        case EXPR_PREFIX: {
            StrView op = expr->as.op_expr.op;
            if (!expr->as.op_expr.rhs) {
                /* Bare operator passed as function value, e.g. sorted(by: >) */
                return tc_check_bare_operator_ref(ctx, expr, op, expected);
            }
            if (sv_eq_cstr(op, "&")) {
                /* inout argument */
                TcType *rt = tc_check_expr(ctx, expr->as.op_expr.rhs, expected, true);
                (void)tc_check_place(ctx, expr->as.op_expr.rhs, TC_PLACE_INOUT, expr->loc);
                return rt;
            }
            /* Apply the sign before the contextual width is checked. This
             * admits the signed minimum and rejects negative unsigned values. */
            bool negated_literal = sv_eq_cstr(op, "-") && expr->as.op_expr.rhs->kind == EXPR_INT;
            if (!negated_literal) return tc_check_unary_op(ctx, expr, expected);
            TcType *rt = tc_check_expr(ctx, expr->as.op_expr.rhs, NULL, false);
            if (rt->kind == TC_TY_VAR) {
                ctx->tvars[rt->as.var.id].int_lit_neg = true;
                if (expected) {
                    int32_t cost = 0;
                    uint32_t mark = tc_trail_mark(ctx);
                    if (tc_assignable(ctx, rt, expected, &cost)) ctx->spec_cost += cost;
                    else tc_trail_rollback(ctx, mark);
                }
            }
            return rt;
        }

        case EXPR_POSTFIX:
            return tc_check_unary_op(ctx, expr, expected);

        case EXPR_BINARY:
            return tc_check_binary_op(ctx, expr, expected);

        case EXPR_ASSIGN: {
            StrView op = expr->as.op_expr.op;
            const AstExpr *lhs = expr->as.op_expr.lhs;
            const AstExpr *rhs = expr->as.op_expr.rhs;
            if (tc_assign_made(ctx, expr)) return tc_mk_void(ctx);
            const AstExpr *saved_target = ctx->init_flow.target;
            ctx->init_flow.target = sv_eq_cstr(op, "=") ? lhs : NULL;
            const AstExpr *outer_assigned = ctx->assigned;
            ctx->assigned = expr;
            const TcDynamicChoice *chosen = NULL, **outer_chosen = ctx->dynamic_chosen;
            ctx->dynamic_chosen = ctx->opts.image && lhs->kind == EXPR_MEMBER && sv_eq_cstr(op, "=") ? &chosen : NULL;
            TcType *lt = tc_check_expr(ctx, lhs, NULL, true);
            ctx->dynamic_chosen = outer_chosen;
            ctx->assigned = outer_assigned;
            TcType *fit = chosen ? place_for_value(ctx, lhs, rhs, lt, chosen) : NULL;
            if (sv_eq_cstr(op, "=")) (void)tc_check_place(ctx, lhs, TC_PLACE_SET, expr->loc);
            ctx->init_flow.target = saved_target;
            if (sv_eq_cstr(op, "=")) {
                /* In `a?.width = late ? 1 : .zero` the place is no Optional, though the value of the chain is one. */
                if (fit) lt = fit;
                else if (ctx->opts.image && tc_expr_has_optional_chain(ctx, lhs)) lt = chain_payload(ctx, lhs, lt);
                if (rhs->kind == EXPR_CLOSURE) ctx->closure_use = (TcClosureUse){.is_argument = true};
                TcType *self = ctx->cur_self_type;
                const TcInitialValue saved = ctx->initial;
                if (expr->as.op_expr.is_initial) {
                    ctx->initial = (TcInitialValue){.kind = TC_INITIAL_PROPERTY, .owner = ctx->cur_owner_idx};
                    if (self && tc_resolve(ctx, self)->kind != TC_TY_METATYPE) ctx->cur_self_type = tc_mk_meta(ctx, self);
                }
                /* Both contextual result selection and the final conversion see the setter. */
                const TcDeclRef *place = ctx->opts.image ? tc_expr_decl(ctx, lhs) : NULL;
                const AstDecl *storage = place ? place->declaration : NULL;
                const TcType *previous = ctx->setter_type;
                ctx->setter_type = NULL;
                for (uint32_t i = 0; storage && i < storage->attrs.count; i++)
                    if (sv_eq_cstr(storage->attrs.items[i].name, "@preconcurrency")) ctx->setter_type = lt;
                /* `_` asks for no type, not even for one that is still open. */
                TcType *rt = tc_check_expr(ctx, rhs, lhs->kind == EXPR_WILDCARD ? NULL : lt, false);
                ctx->cur_self_type = self;
                ctx->initial = saved;
                tc_init_write(ctx, lhs);
                tc_check_self_assignment(ctx, expr);
                int32_t c = 0;
                TcType *lt_r = tc_unwrap_alias(ctx, tc_resolve(ctx, lt));
                TcType *rt_r = tc_unwrap_alias(ctx, tc_resolve(ctx, rt));
                bool opaque_blocked = !expr->as.op_expr.is_initial && lt_r->opaque &&
                                      rt_r->kind != TC_TY_ERROR && lt_r->kind != TC_TY_ERROR &&
                                      !(rt_r->kind == TC_TY_PRIM && rt_r->as.prim == TC_PRIM_NEVER) &&
                                      !(rt_r->opaque && (tc_same_hidden(ctx, rt_r->opaque, lt_r->opaque) ||
                                                         rt_r->opaque->place == lt_r->opaque->place));
                const bool accepts = !opaque_blocked && tc_assignable(ctx, rt, lt, &c);
                ctx->setter_type = previous;
                if (!accepts) {
                    tc_diag_emit(ctx, TC_DIAG_ERROR, rhs->loc,
                                 "cannot assign value of type '%s' to type '%s'",
                                 tc_ty_str(ctx, rt), tc_ty_str(ctx, lt));
                }
                /* `a?.b = c` is nil when the chain stops early. */
                if (tc_expr_has_optional_chain(ctx, lhs)) return tc_mk_opt(ctx, tc_mk_void(ctx));
            } else {
                /* Compound assignment (+=, -=, *=, /=, %=, &=, |=, ^=, <<=, >>=, &+=, &-=, &*=, etc.) */
                bool shift = sv_eq_cstr(op, "<<=") || sv_eq_cstr(op, ">>=") ||
                             sv_eq_cstr(op, "&<<=") || sv_eq_cstr(op, "&>>=");
                /* The operator runs on the payload when the chain reaches one. */
                if (tc_expr_has_optional_chain(ctx, lhs)) lt = chain_payload(ctx, lhs, lt);
                lt = tc_force_implicit(ctx, lt);
                const AstDecl *selected = NULL;
                TcType *called = tc_assign_with_operator(ctx, expr, lt, &selected);
                if (!tc_value_left_operand(selected))
                    (void)tc_check_place(ctx, lhs, TC_PLACE_COMPOUND, expr->loc);
                if (called) return called;
                TcType *rt = tc_check_expr(ctx, rhs, shift ? NULL : lt, false);
                lt = tc_unwrap_alias(ctx, tc_resolve(ctx, lt));
                rt = tc_force_implicit(ctx, rt);
                if (lt->kind != TC_TY_ERROR && rt->kind != TC_TY_ERROR) {
                    bool is_int_assign = sv_eq_cstr(op, "%=") || sv_eq_cstr(op, "&=") ||
                                         sv_eq_cstr(op, "|=") || sv_eq_cstr(op, "^=") ||
                                         shift ||
                                         sv_eq_cstr(op, "&+=") || sv_eq_cstr(op, "&-=") ||
                                         sv_eq_cstr(op, "&*=") || sv_eq_cstr(op, "&/=") ||
                                         sv_eq_cstr(op, "&%=");
                    bool is_num_only_assign = sv_eq_cstr(op, "-=") || sv_eq_cstr(op, "*=") || sv_eq_cstr(op, "/=");
                    if (is_int_assign) {
                        bool l_int = (lt->kind == TC_TY_PRIM && tc_prim_is_int(lt->as.prim)) ||
                                     (lt->kind == TC_TY_VAR && ctx->tvars[lt->as.var.id].lit_kind == TC_LIT_INT);
                        bool r_int = (rt->kind == TC_TY_PRIM && tc_prim_is_int(rt->as.prim)) ||
                                     (rt->kind == TC_TY_VAR && ctx->tvars[rt->as.var.id].lit_kind == TC_LIT_INT);
                        int32_t c = 0;
                        if (!l_int || !r_int || (!shift && !tc_unify(ctx, rt, lt, &c))) {
                            tc_diag_emit(ctx, TC_DIAG_ERROR, rhs->loc,
                                         "binary operator '%.*s' cannot be applied to operands of type '%s' and '%s'",
                                         (int)op.len, op.ptr, tc_ty_str(ctx, lt), tc_ty_str(ctx, rt));
                        }
                    } else if (is_num_only_assign) {
                        int32_t c = 0;
                        bool l_num = (lt->kind == TC_TY_PRIM && tc_prim_is_numeric(lt->as.prim)) ||
                                     (lt->kind == TC_TY_VAR &&
                                      (ctx->tvars[lt->as.var.id].lit_kind == TC_LIT_INT ||
                                       ctx->tvars[lt->as.var.id].lit_kind == TC_LIT_FLOAT));
                        if (!l_num || !tc_assignable(ctx, rt, lt, &c)) {
                            tc_diag_emit(ctx, TC_DIAG_ERROR, rhs->loc,
                                         "binary operator '%.*s' cannot be applied to operands of type '%s' and '%s'",
                                         (int)op.len, op.ptr, tc_ty_str(ctx, lt), tc_ty_str(ctx, rt));
                        }
                    } else {
                        int32_t c = 0;
                        if (!tc_assignable(ctx, rt, lt, &c) &&
                            !(sv_eq_cstr(op, "+=") && tc_joined_sequences(ctx, lt, rt) == lt)) {
                            tc_diag_emit(ctx, TC_DIAG_ERROR, rhs->loc,
                                         "binary operator '%.*s' cannot be applied to operands of type '%s' and '%s'",
                                         (int)op.len, op.ptr, tc_ty_str(ctx, lt), tc_ty_str(ctx, rt));
                        }
                    }
                }
            }
            return tc_mk_void(ctx);
        }

        case EXPR_TERNARY: {
            const AstExpr *outer = ctx->tested_branches;
            ctx->tested_branches = infers_argument(ctx, expr->as.ternary.cond) ? expr : NULL;
            TcType *ct = tc_check_expr(ctx, expr->as.ternary.cond, tc_mk_bool(ctx), false);
            ctx->tested_branches = outer;
            int32_t c = 0;
            if (!tc_assignable(ctx, ct, tc_mk_bool(ctx), &c)) {
                tc_diag_emit(ctx, TC_DIAG_ERROR, expr->as.ternary.cond->loc,
                             "cannot convert value of type '%s' to expected condition type 'Bool'",
                             tc_ty_str(ctx, ct));
            }
            const AstExpr *yes = expr->as.ternary.then_expr;
            const AstExpr *no = expr->as.ternary.else_expr;
            if (expected && !(yes->kind == EXPR_NIL && no->kind == EXPR_NIL)) {
                /* Where nothing asks for a type yet, no side alone decides it: `make(c ? 1 : x)` of an Int? x. */
                TcType *whole = tc_unwrap_alias(ctx, tc_resolve(ctx, expected));
                if (whole->kind == TC_TY_VAR && ctx->tvars[whole->as.var.id].lit_kind == TC_LIT_NONE &&
                    !ctx->tvars[whole->as.var.id].open &&
                    (yes->kind == EXPR_NIL || !tc_awaits_context(yes, 0)) &&
                    (no->kind == EXPR_NIL || !tc_awaits_context(no, 0))) expected = NULL;
            }
            if (yes->kind != EXPR_NIL && no->kind != EXPR_NIL) {
                TcType *value = tc_context_of_value(ctx, tc_expr_starts_with_implicit_member(yes) ? yes : no, expected);
                const AstExpr *named = tc_expr_starts_with_implicit_member(yes) ? no : yes;
                TcType *known = value == expected || tc_expr_starts_with_implicit_member(named) ? NULL : type_alone(ctx, named);
                if (!known || tc_unwrap_alias(ctx, tc_resolve(ctx, known))->kind != TC_TY_OPTIONAL) expected = value;
            }
            TcType *exp_u = expected ? tc_unwrap_alias(ctx, tc_resolve(ctx, expected)) : NULL;
            bool exp_open = !exp_u || is_existential(ctx, exp_u) ||
                            (exp_u->kind == TC_TY_VAR && !ctx->tvars[exp_u->as.var.id].constraint &&
                             !ctx->tvars[exp_u->as.var.id].open &&
                             ctx->tvars[exp_u->as.var.id].lit_kind == TC_LIT_NONE);
            bool reverse = (!expected && yes->kind == EXPR_NIL) || (exp_open &&
                needs_sibling_context(yes, 0) && !needs_sibling_context(no, 0));
            const bool deep = is_doubly_optional(ctx, expected) && is_bare(yes) != is_bare(no);
            if (deep) reverse = is_bare(yes);
            const AstExpr *first = reverse ? no : yes;
            const AstExpr *second = reverse ? yes : no;
            /* When no expected type is present and the first branch fails alone
             * (e.g. a generic call whose closure needs contextual member inference),
             * check whether the other branch has a concrete type to propagate first. */
            if (!expected && first->kind != EXPR_NIL && second->kind != EXPR_NIL &&
                first->kind != EXPR_INT && first->kind != EXPR_FLOAT &&
                first->kind != EXPR_BOOL && first->kind != EXPR_STRING &&
                first->kind != EXPR_IDENT) {
                TcType *first_try = tc_try_context(ctx, first, NULL);
                if (!first_try || tc_resolve(ctx, first_try)->kind == TC_TY_ERROR) {
                    TcType *other_try = tc_try_context(ctx, second, NULL);
                    TcType *other_u = other_try ? tc_resolve(ctx, other_try) : NULL;
                    if (other_u && other_u->kind != TC_TY_ERROR && other_u->kind != TC_TY_VAR) {
                        const AstExpr *tmp = first;
                        first = second;
                        second = tmp;
                        reverse = !reverse;
                    }
                }
            }
            if (exp_open && ctx->opts.image && first->kind == EXPR_CALL && second->kind == EXPR_CALL &&
                !tc_try_context(ctx, first, expected)) {
                TcType *pair = try_context(ctx, first, NULL, second, false);
                if (pair) expected = pair;
            }
            TcType *tt = check_nested_in_box(ctx, first, expected);
            if (!tt) tt = tc_check_expr(ctx, first, expected, false);
            /* In .mapError { late ? Fault.empty : .bad(2) } the result is still open, and the
             * branch that names its type gives it to the other one. */
            TcType *open = expected ? tc_unwrap_alias(ctx, tc_resolve(ctx, expected)) : NULL;
            if (open && open->kind == TC_TY_VAR && ctx->tvars[open->as.var.id].lit_kind == TC_LIT_NONE &&
                tc_resolve(ctx, tt)->kind != TC_TY_VAR && second->kind != EXPR_NIL && needs_sibling_context(second, 0))
                expected = NULL;
            TcType *hint = expected ? expected : tc_unwrap_alias(ctx, tc_resolve(ctx, tt));
            if (deep && expected) hint = nil_beside_value(ctx, first, second, tt, expected);
            else if (!expected && second->kind == EXPR_NIL && first->kind != EXPR_NIL)
                hint = tc_flatten_opt(ctx, hint);
            else if (!expected && hint->kind == TC_TY_VAR && ctx->tvars[hint->as.var.id].lit_kind == TC_LIT_FLOAT)
                hint = tc_mk_double(ctx);
            else if (!expected && hint->kind == TC_TY_VAR) hint = tc_leftover_context(ctx, second, hint);
            /* An existential does not have the members of the types in it. */
            else if (expected && needs_sibling_context(second, 0) && !needs_sibling_context(first, 0) &&
                     is_existential(ctx, expected) && !tc_try_context(ctx, second, expected)) hint = tt;
            else if (!expected && (second->kind == EXPR_CALL || second->kind == EXPR_MEMBER) &&
                     !needs_sibling_context(second, 0) &&
                     !tc_try_context(ctx, second, hint)) hint = NULL;
            TcType *et = check_nested_in_box(ctx, second, expected);
            if (!et) et = tc_check_expr(ctx, second, hint, false);
            if (tc_resolve(ctx, tt)->kind == TC_TY_ERROR || tc_resolve(ctx, et)->kind == TC_TY_ERROR) {
                tc_accept_unknown(ctx, tt);
                tc_accept_unknown(ctx, et);
                return tc_mk_error(ctx);
            }
            if (!expected && second->kind == EXPR_NIL && first->kind != EXPR_NIL)
                return hint;
            uint32_t mk = tc_trail_mark(ctx);
            TcType *box = expected ? tc_unwrap_alias(ctx, tc_resolve(ctx, expected)) : NULL;
            while (box && box->kind == TC_TY_OPTIONAL) box = tc_unwrap_alias(ctx, tc_resolve(ctx, box->as.inner));
            if (box && box->kind != TC_TY_METATYPE && tc_is_existential(ctx, box) && tc_assignable(ctx, tt, expected, &c) &&
                tc_assignable(ctx, et, expected, &c)) {
                bool sure = false;
                TcType *settled = choice_in_box(ctx, yes, reverse ? et : tt, no, reverse ? tt : et, expected, &sure);
                if (!sure) return tc_mk_unknown(ctx);
                if (settled != expected) {
                    if (!tc_type_same(ctx, tt, settled)) (void)tc_check_expr(ctx, first, settled, false);
                    if (!tc_type_same(ctx, et, settled)) (void)tc_check_expr(ctx, second, settled, false);
                }
                return settled;
            }
            tc_trail_rollback(ctx, mk);
            mk = tc_trail_mark(ctx);
            if (box && tc_is_any_hashable(ctx, box) && !tc_type_same(ctx, tt, et) && tc_assignable(ctx, tt, expected, &c) &&
                tc_assignable(ctx, et, expected, &c)) {
                const AstExpr *a_expr = in_parens(first), *b_expr = in_parens(second);
                TcType *own_t = tc_resolve(ctx, tc_literal_default(ctx, tt)), *own_e = tc_resolve(ctx, tc_literal_default(ctx, et));
                if (!stand_alone(ctx, a_expr, own_t, b_expr, own_e)) {
                    if (a_expr->kind != EXPR_TERNARY && b_expr->kind != EXPR_TERNARY &&
                        own_t->kind != TC_TY_OPTIONAL && own_e->kind != TC_TY_OPTIONAL) {
                        const bool lit_a = is_literal_value(a_expr), lit_b = is_literal_value(b_expr);
                        if (lit_a && !lit_b && can_be(ctx, a_expr, own_e)) {
                            (void)tc_check_expr(ctx, first, own_e, false);
                            return own_e;
                        }
                        if (lit_b && can_be(ctx, b_expr, own_t)) {
                            (void)tc_check_expr(ctx, second, own_t, false);
                            return own_t;
                        }
                        if (lit_a && lit_b) return expected;
                    }
                    return tc_mk_unknown(ctx);
                }
                return expected;
            }
            tc_trail_rollback(ctx, mk);
            /* An implicitly unwrapped branch converts to a concrete non-optional expected type. */
            if (expected) {
                TcType *exp_r = tc_unwrap_alias(ctx, tc_resolve(ctx, expected));
                TcType *tt_r = tc_unwrap_alias(ctx, tc_resolve(ctx, tt));
                TcType *et_r = tc_unwrap_alias(ctx, tc_resolve(ctx, et));
                if (exp_r->kind != TC_TY_VAR && exp_r->kind != TC_TY_OPTIONAL &&
                    ((tt_r->kind == TC_TY_OPTIONAL && tt_r->implicit_unwrap) ||
                     (et_r->kind == TC_TY_OPTIONAL && et_r->implicit_unwrap))) {
                    uint32_t imk = tc_trail_mark(ctx);
                    if (tc_assignable(ctx, tc_force_implicit(ctx, tt), expected, &c) &&
                        tc_assignable(ctx, tc_force_implicit(ctx, et), expected, &c)) return expected;
                    tc_trail_rollback(ctx, imk);
                }
            }
            mk = tc_trail_mark(ctx);
            /* A literal that takes the type of the other branch counts as one that the context
             * converts, so no overload is better only because it asks for nothing. */
            c = 0;
            if (tc_assignable(ctx, et, tt, &c)) {
                ctx->spec_cost += c;
                return tc_join_marks(ctx, tt, tt, et);
            }
            tc_trail_rollback(ctx, mk);
            mk = tc_trail_mark(ctx);
            c = 0;
            if (tc_assignable(ctx, tt, et, &c)) {
                ctx->spec_cost += c;
                return tc_join_marks(ctx, et, tt, et);
            }
            tc_trail_rollback(ctx, mk);
            /* The context may not know its own type yet, as in a closure's result. */
            if (second->kind == EXPR_NIL || first->kind == EXPR_NIL) {
                TcType *wrapped = tc_flatten_opt(ctx, second->kind == EXPR_NIL ? tt : et);
                if (tc_assignable(ctx, second->kind == EXPR_NIL ? et : tt, wrapped, &c)) return wrapped;
                tc_trail_rollback(ctx, mk);
            }
            /* Each branch converts on its own to what the context wants. */
            if (expected && tc_resolve(ctx, expected)->kind != TC_TY_VAR && tc_assignable(ctx, tt, expected, &c) &&
                tc_assignable(ctx, et, expected, &c)) return expected;
            tc_trail_rollback(ctx, mk);
            TcType *joined = expected ? NULL : tc_join_branches(ctx, tt, et);
            if (joined) return joined;
            /* When the first branch is an overloaded call (e.g. dropLast) and the second has a concrete type,
             * retry the first branch with the second branch's type as context. */
            if (!expected && tc_unwrap_parens(first)->kind == EXPR_CALL &&
                tc_resolve(ctx, et)->kind != TC_TY_VAR && tc_resolve(ctx, et)->kind != TC_TY_ERROR &&
                tc_try_context(ctx, first, et)) {
                uint32_t rmk = tc_trail_mark(ctx);
                TcType *retry = tc_check_expr(ctx, first, et, false);
                c = 0;
                if (tc_assignable(ctx, retry, et, &c)) {
                    ctx->spec_cost += c;
                    return tc_join_marks(ctx, et, retry, et);
                }
                tc_trail_rollback(ctx, rmk);
            }
            tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                         "result values in '? :' expression have mismatching types '%s' and '%s'",
                         tc_ty_str(ctx, tt), tc_ty_str(ctx, et));
            return tc_mk_error(ctx);
        }

        case EXPR_CAST: {
            TcType *target = is_bare_placeholder(expr->as.cast.type)
                ? tc_resolve_ast_type(ctx, expr->as.cast.type)
                : tc_resolve_open_type(ctx, expr->as.cast.type);
            if (expected && tc_type_has_variable(ctx, target, 0)) {
                TcType *want = tc_unwrap_alias(ctx, tc_resolve(ctx, expected));
                if (sv_eq_cstr(expr->as.cast.op, "as?") && want->kind == TC_TY_OPTIONAL)
                    want = tc_unwrap_alias(ctx, tc_resolve(ctx, want->as.inner));
                if (want->kind != TC_TY_VAR && want->kind != TC_TY_ERROR) {
                    uint32_t mark = tc_trail_mark(ctx);
                    int32_t ucost = 0;
                    if (!tc_unify(ctx, target, want, &ucost)) tc_trail_rollback(ctx, mark);
                }
            }
            TcType *wanted = sv_eq_cstr(expr->as.cast.op, "as") ? target : NULL;
            /* `error as NSError` bridges a value that is no NSError before. */
            if (wanted && (ctx->opts.image || !own_value_type(ctx, wanted)) &&
                !tc_try_context(ctx, expr->as.cast.expr, wanted)) wanted = NULL;
            TcType *value = tc_check_expr(ctx, expr->as.cast.expr, wanted, false);
            if (sv_eq_cstr(expr->as.cast.op, "as") && tc_type_has_variable(ctx, target, 0)) {
                uint32_t mark = tc_trail_mark(ctx);
                int32_t ucost = 0;
                TcType *val = tc_unwrap_alias(ctx, tc_resolve(ctx, value));
                /* An explicit coercion can inject the operand into an unspecialized Optional. */
                if (val->kind == TC_TY_ERROR || !tc_assignable(ctx, val, target, &ucost))
                    tc_trail_rollback(ctx, mark);
            }
            int32_t cost = 0;
            /* Library types can also be bridged, which is not decided here. The
             * type of $0 can come from a literal that still had a choice. */
            const AstExpr *operand = expr->as.cast.expr;
            bool chosen = operand->kind != EXPR_IDENT || !operand->as.ident.name.len ||
                          operand->as.ident.name.ptr[0] != '$';
            chosen = chosen && sv_eq_cstr(expr->as.cast.op, "as");
            bool wrong = ctx->opts.image ? chosen && !ctx->silent && tc_cannot_coerce(ctx, value, target)
                       : chosen && !tc_assignable(ctx, value, target, &cost) &&
                         own_value_type(ctx, value) && !below_library_class(ctx, value) &&
                         (own_value_type(ctx, target) || never_bridges(ctx, value, target));
            if (wrong) {
                tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc, "cannot convert value of type '%s' to type '%s' in coercion",
                             tc_ty_str(ctx, value), tc_ty_str(ctx, target));
                return tc_mk_error(ctx);
            }
            if (sv_eq_cstr(expr->as.cast.op, "is")) return tc_mk_bool(ctx);
            target = tc_mark_written_existentials(ctx, expr->as.cast.type, target);
            if (!sv_eq_cstr(expr->as.cast.op, "as?")) return target;
            if (!ctx->silent && tc_always_core_class(ctx, value, target))
                tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc, "conditional downcast to CoreFoundation type '%s' will always succeed",
                             tc_ty_str(ctx, target));
            return tc_mk_opt(ctx, target);
        }

        case EXPR_TRY: {
            if (!ctx->silent && !expr->as.try_expr.qualifier.len)
                tc_init_join(ctx, ctx->init_flow.throws);
            TcThrown *thrown = ctx->init_flow.thrown;
            uint32_t noted = thrown ? thrown->count : 0;
            /* try? and try! let nothing out. */
            if (expr->as.try_expr.qualifier.len) ctx->init_flow.thrown = NULL;
            /* The value of try? is one optional more than its operand, so
             * an open type outside is not the type of the operand. */
            bool optional = sv_eq_cstr(expr->as.try_expr.qualifier, "?");
            TcType *re = optional && expected ? tc_unwrap_alias(ctx, tc_resolve(ctx, expected)) : NULL;
            TcType *et = NULL;
            if (re && re->kind == TC_TY_OPTIONAL) {
                /* `try?` adds one optional layer, so expect `re->as.inner` first;
                 * if that fails (e.g. `try? next()` returning `T?` flattened to `T?`), retry with `expected`. */
                uint32_t mark = tc_trail_mark(ctx), vars = ctx->tvar_count;
                uint32_t dots = ctx->dot_resolutions, overloads = ctx->overload_resolutions;
                bool saved_sil = ctx->silent, saved_err = ctx->spec_had_error;
                int32_t saved_cost = ctx->spec_cost;
                ctx->silent = true;
                ctx->spec_had_error = false;
                TcType *probe = tc_check_expr(ctx, expr->as.try_expr.expr, re->as.inner, false);
                bool ok = probe && probe->kind != TC_TY_ERROR && !ctx->spec_had_error;
                tc_trail_rollback(ctx, mark);
                tc_drop_tvars(ctx, vars);
                ctx->silent = saved_sil;
                ctx->spec_had_error = saved_err;
                ctx->spec_cost = saved_cost;
                ctx->dot_resolutions = dots;
                ctx->overload_resolutions = overloads;
                et = tc_check_expr(ctx, expr->as.try_expr.expr, ok ? re->as.inner : expected, false);
            } else {
                bool open = re && re->kind == TC_TY_VAR;
                et = tc_check_expr(ctx, expr->as.try_expr.expr, open ? NULL : expected, false);
            }
            ctx->init_flow.thrown = thrown;
            if (thrown && !ctx->silent && !expr->as.try_expr.qualifier.len && thrown->count == noted &&
                !tc_throws_nothing(ctx, expr->as.try_expr.expr))
                tc_note_thrown(ctx, NULL);
            if (optional && expr == ctx->optional_try && ctx->optional_twice && tc_resolve(ctx, et)->kind == TC_TY_OPTIONAL)
                return tc_mk_opt(ctx, et);
            return optional ? tc_flatten_opt(ctx, et) : et;
        }

        case EXPR_AWAIT: {
            bool outer = ctx->in_await;
            ctx->in_await = true;
            TcType *et = tc_check_expr(ctx, expr->as.unary.inner, expected, false);
            ctx->in_await = outer;
            return et;
        }
        case EXPR_UNSAFE:
        case EXPR_CONSUME:
        case EXPR_COPY:
            return tc_check_expr(ctx, expr->as.unary.inner, expected, false);
        case EXPR_EACH:
        case EXPR_REPEAT:
            return tc_check_pack_expr(ctx, expr, expected);
        case EXPR_INOUT: {
            TcType *inner = tc_check_expr(ctx, expr->as.unary.inner, expected, true);
            (void)tc_check_place(ctx, expr->as.unary.inner, TC_PLACE_INOUT, expr->loc);
            return inner;
        }

        case EXPR_CLOSURE:
            return tc_check_closure(ctx, expr, expected);

        case EXPR_TYPE:
            if (!expr->as.type_expr.type) return tc_expr_type(ctx, expr); /* made by tc_check_interpolation */
            return tc_mk_meta_of(ctx, is_bare_placeholder(expr->as.type_expr.type)
                ? tc_resolve_ast_type(ctx, expr->as.type_expr.type)
                : tc_resolve_open_type(ctx, expr->as.type_expr.type));

        case EXPR_SWITCH:
            return check_switch_value(ctx, expr->as.stmt_expr.stmt, expected);

        case EXPR_IF:
            if (expr->as.stmt_expr.stmt && expr->as.stmt_expr.stmt->kind == STMT_IF)
                return check_if_value(ctx, expr->as.stmt_expr.stmt, expected);
            return tc_mk_error(ctx);

        case EXPR_DO:
            return check_do_value(ctx, expr->as.stmt_expr.stmt, expected);

        case EXPR_REGEX:
            return tc_regex_literal(ctx, expr);

        case EXPR_POUND_EXPR: {
            if (expr->as.pound.macro) return tc_check_macro(ctx, expr, expected);
            if (ast_is_object_literal(expr)) return tc_check_object_literal(ctx, expr, expected);
            if (expr->as.pound.expansion) {                 /* a default argument */
                TcType *type = tc_check_expr(ctx, expr->as.pound.expansion, expected, false);
                if (!ctx->silent) tc_ensure_expr_slot(ctx, expr)->replaced = expr->as.pound.expansion;
                return type;
            }
            TcLitKind lit = magic_literal(expr->as.pound.name);
            if (lit != TC_LIT_NONE) return settle_literal(ctx, expr, tc_mk_tvar(ctx, lit, true), expected);
            if (sv_eq_cstr(expr->as.pound.name, "#keyPath")) return tc_mk_string(ctx);
            if (sv_eq_cstr(expr->as.pound.name, "#selector")) {
                if (expr->as.pound.arg_count) check_selector(ctx, expr->as.pound.args);
                uint32_t tid = language_type(ctx, "ObjectiveC", "Selector");
                if (tid != TC_NO_INDEX) return tc_build_owner_self_type(ctx, &ctx->typedefs[tid], tid);
            }
            if (sv_eq_cstr(expr->as.pound.name, "#isolation")) {
                if (expected && tc_resolve(ctx, expected)->kind != TC_TY_VAR) return expected;
                uint32_t tid = language_type(ctx, "_Concurrency", "Actor");
                if (tid != TC_NO_INDEX)
                    return tc_mk_opt(ctx, tc_mk_nominal(ctx, sv_from_cstr("_Concurrency"), sv_from_cstr("Actor"), NULL, 0, tid));
                if (expected) return expected;
            }
            if (expected && expr->as.pound.is_default) return expected;    /* it has the type of its place */
            if (sv_eq_cstr(expr->as.pound.name, "#dsohandle")) {
                uint32_t tid = language_type(ctx, "Swift", "UnsafeRawPointer");
                if (tid != TC_NO_INDEX) return tc_build_owner_self_type(ctx, &ctx->typedefs[tid], tid);
            }
            return tc_mk_unknown(ctx);
        }

        /* A form without a rule here has no known type. */
        default:
            return tc_mk_unknown(ctx);
    }
}

/* Mark protocol nominals spelled by name (never `Self`) in a cast/is target type as explicit existentials. */
TcType *tc_mark_written_existentials(TcContext *ctx, const AstType *written, TcType *ty) {
    if (!written || !ty) return ty;
    ty = tc_resolve(ctx, ty);
    switch (written->kind) {
        case TYPE_EXISTENTIAL:
            return tc_mark_written_existentials(ctx, written->as.unary.inner, ty);
        case TYPE_OPTIONAL:
        case TYPE_IUO: {
            if (ty->kind != TC_TY_OPTIONAL) return ty;
            TcType *inner = tc_mark_written_existentials(ctx, written->as.unary.inner, ty->as.inner);
            return inner == ty->as.inner ? ty : (ty->implicit_unwrap ? tc_mk_iuo : tc_mk_opt)(ctx, inner);
        }
        case TYPE_ARRAY: {
            if (ty->kind != TC_TY_ARRAY) return ty;
            TcType *inner = tc_mark_written_existentials(ctx, written->as.unary.inner, ty->as.inner);
            return inner == ty->as.inner ? ty : tc_mk_array(ctx, inner);
        }
        case TYPE_DICT: {
            if (ty->kind != TC_TY_DICT) return ty;
            TcType *k = tc_mark_written_existentials(ctx, written->as.dict.key, ty->as.dict.key);
            TcType *v = tc_mark_written_existentials(ctx, written->as.dict.value, ty->as.dict.val);
            return (k == ty->as.dict.key && v == ty->as.dict.val) ? ty : tc_mk_dict(ctx, k, v);
        }
        case TYPE_TUPLE: {
            if (ty->kind != TC_TY_TUPLE || ty->as.tuple.count != written->as.tuple.elem_count) return ty;
            bool changed = false;
            TcTupleElem *elems = ARENA_ALLOC_N(&ctx->arena, TcTupleElem, ty->as.tuple.count + 1u);
            for (uint32_t i = 0; i < ty->as.tuple.count; ++i) {
                elems[i] = ty->as.tuple.elems[i];
                elems[i].type = tc_mark_written_existentials(ctx, written->as.tuple.elems[i].type, elems[i].type);
                changed |= elems[i].type != ty->as.tuple.elems[i].type;
            }
            return changed ? tc_mk_tuple(ctx, elems, ty->as.tuple.count) : ty;
        }
        case TYPE_NAMED:
            if (ty->kind == TC_TY_SET && written->as.named.generic_arg_count == 1) {
                TcType *inner = tc_mark_written_existentials(ctx, written->as.named.generic_args[0], ty->as.inner);
                return inner == ty->as.inner ? ty : tc_mk_set(ctx, inner);
            }
            if (!sv_eq_cstr(written->as.named.name.name, "Self") &&
                ty->kind == TC_TY_NOMINAL && !ty->as.nominal.type_arg_count &&
                ty->as.nominal.type_def_idx < ctx->typedef_count &&
                ctx->typedefs[ty->as.nominal.type_def_idx].kind == TC_NOM_PROTOCOL) {
                return tc_with_exist(ctx, ty, TC_EXIST_EXPLICIT);
            }
            return ty;
        default:
            return ty;
    }
}

static TcType *check_expr(TcContext *ctx, const AstExpr *expr, TcType *expected, bool is_mut_ctx) {
    /* A call on a `try?` receiver chooses T? vs T?? inside check_tried_call; skip the
     * outer memo slot so the choice is never cached under the caller's optional_twice. */
    const AstExpr *receiver = expr && expr->kind == EXPR_CALL ? tried_receiver(expr) : NULL;
    if (receiver && receiver != ctx->optional_try) return check_tried_call(ctx, expr, receiver, expected);
    TcCheckMark mark;
    if (tc_begin_check(ctx, expr, expected, &mark)) return tc_apply_body_eqs(ctx, mark.type);
    const AstExpr *parent = ctx->current_expr;
    uint32_t errors = ctx->error_count;
    ctx->current_expr = expr;
    TcType *ty = check_expr_inner(ctx, expr, expected, is_mut_ctx);
    ctx->current_expr = parent;
    tc_end_check(ctx, expr, ty, &mark);
    tc_check_skipped_args(ctx, expr, errors);
    if (ctx->body_eq_count > 0 && ty) ty = tc_apply_body_eqs(ctx, ty);
    if (!expr || !ty) return ty;
    tc_set_expr_type(ctx, expr, ty);
    if (ctx->silent) return ty;
    bool known = tc_resolve(ctx, ty)->kind != TC_TY_ERROR;
    if (!known) tc_check_unvisited(ctx, expr);
    /* Operators and subscripts of the standard types are typed by rule, not by overload resolution. */
    if (known && (expr->kind == EXPR_BINARY || expr->kind == EXPR_PREFIX || expr->kind == EXPR_POSTFIX ||
        (expr->kind == EXPR_ASSIGN && !sv_eq_cstr(expr->as.op_expr.op, "="))))
        tc_record_operator(ctx, expr, ty);
    if (known && expr->kind == EXPR_SUBSCRIPT &&
        !tc_expr_decl(ctx, expr))
        tc_record_decl(ctx, expr, tc_named_ref(TC_REF_SUBSCRIPT, sv_from_cstr("subscript")));
    return ty;
}

TcType *tc_check_expr(TcContext *ctx, const AstExpr *expr, TcType *expected, bool is_mut_ctx) {
    if (!expr) return tc_mk_void(ctx);
    TcScratchMark mark = tc_scratch_mark(ctx);
    TcType *type = check_expr(ctx, expr, expected, is_mut_ctx);
    if (!is_mut_ctx) tc_check_getter(ctx, expr);
    tc_check_receiver(ctx, expr);
    tc_scratch_release(ctx, mark);
    if (type && type->kind == TC_TY_VAR) {
        /* A use cannot decide the type of a property: only its initial value does. */
        const TcType *left = tc_resolve(ctx, type);
        if (left->kind == TC_TY_VAR && ctx->tvars[left->as.var.id].undecided &&
            ctx->tvars[left->as.var.id].lit_kind == TC_LIT_NONE) {
            ++ctx->open_reads;      /* the next round finds more, so what is around it must not be remembered */
            ++ctx->undecided_reads;
            return tc_mk_unknown(ctx);
        }
    }
    return type;
}
