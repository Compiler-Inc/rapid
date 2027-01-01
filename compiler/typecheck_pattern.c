#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"

/* Patterns, conditions and exhaustiveness. */

static TcCover expression_cover(TcContext *ctx, const AstExpr *e, TcType *ty, bool binding);
static TcCover pattern_cover(TcContext *ctx, const AstPattern *p, TcType *ty, bool binding);

TcType *tc_iteration_element(TcContext *ctx, TcType *seq) {
    seq = tc_force_implicit(ctx, tc_apply_body_eqs(ctx, seq));
    if (seq->kind == TC_TY_ERROR) return seq;
    if (tc_is_repeat(seq)) return tc_resolve(ctx, seq->as.tuple.elems[0].type); /* for x in repeat each xs */
    if (seq->kind == TC_TY_VAR && ctx->tvars[seq->as.var.id].lit_kind == TC_LIT_STRING) {
        int32_t cost = 0;
        if (!tc_unify(ctx, seq, tc_mk_string(ctx), &cost)) return NULL;
        seq = tc_resolve(ctx, seq);
    }
    TcType *boxed = ctx->opts.image ? tc_boxed_element(ctx, seq, "Sequence") : NULL;
    if (boxed) return boxed;
    if (seq->kind == TC_TY_GEN_PARAM) {
        if (!tc_gen_param_satisfies_proto(ctx, seq, "Sequence")) return NULL;
        for (uint32_t i = ctx->active_gen_count; i > 0; --i) {
            const TcGenParamInfo *gp = &ctx->active_gens[i - 1];
            if (gp->id != seq->as.gen_param.id) continue;
            const AstType *bound = gp->constraint;
            if (bound && bound->kind == TYPE_NAMED && bound->as.named.generic_arg_count == 1)
                return tc_resolve_ast_type(ctx, bound->as.named.generic_args[0]);
            break;
        }
    } else if (!tc_check_type_conforms(ctx, seq, sv_from_cstr("Sequence"), 0)) {
        return NULL;
    }
    /* The primary associated type of every sequence protocol of the library. */
    if (seq->kind == TC_TY_NOMINAL && seq->as.nominal.type_arg_count == 1u &&
        seq->as.nominal.type_def_idx < ctx->typedef_count) {
        const TcTypeDef *td = &ctx->typedefs[seq->as.nominal.type_def_idx];
        if (td->kind == TC_NOM_PROTOCOL && !td->ast_decl) return tc_resolve(ctx, seq->as.nominal.type_args[0]);
    }
    TcType *element = tc_project_type(ctx, seq, sv_from_cstr("Element"));
    if (element) return tc_resolve(ctx, tc_apply_body_eqs(ctx, element));
    if (seq->kind == TC_TY_NOMINAL && seq->as.nominal.type_def_idx < ctx->typedef_count &&
        ctx->typedefs[seq->as.nominal.type_def_idx].kind == TC_NOM_PROTOCOL)
        return tc_mk_any(ctx);
    return NULL;
}

/* The result of a method that can be called without arguments. */
static TcType *nullary_result(TcContext *ctx, TcType *base, const char *name) {
    uint32_t tid = tc_get_type_def_for_type(ctx, base);
    if (tid == TC_NO_INDEX) return NULL;
    TcMemberDef ms[8];
    uint32_t n = tc_collect_members_rec(ctx, tid, sv_from_cstr(name), false, true, ms, 8, 0);
    for (uint32_t i = 0; i < n; ++i) {
        if (ms[i].kind != TC_MEM_FUNC || ms[i].param_count || !ms[i].ret_type) continue;
        TcSubst sub = {.self_type = base};
        tc_bind_type_args(ctx, &sub, base, tid);
        return tc_unwrap_alias(ctx, tc_resolve(ctx, tc_subst(ctx, ms[i].ret_type, &sub, 0)));
    }
    return NULL;
}

/* What `for await` binds: the payload of the iterator's next(). A sequence
 * that is not known well enough gives an unknown element; NULL is returned
 * only for the collections, which are never asynchronous. */
TcType *tc_async_iteration_element(TcContext *ctx, TcType *seq) {
    seq = tc_force_implicit(ctx, tc_apply_body_eqs(ctx, seq));
    if (seq->kind == TC_TY_ERROR) return seq;
    if (seq->kind == TC_TY_ARRAY || seq->kind == TC_TY_SET || seq->kind == TC_TY_DICT ||
        seq->kind == TC_TY_PRIM) return NULL;
    TcType *boxed = ctx->opts.image ? tc_boxed_element(ctx, seq, "AsyncSequence") : NULL;
    if (boxed) return boxed;
    if (seq->kind == TC_TY_GEN_PARAM) {
        for (uint32_t i = ctx->active_gen_count; i > 0; --i) {
            const TcGenParamInfo *gp = &ctx->active_gens[i - 1];
            if (gp->id != seq->as.gen_param.id) continue;
            if (gp->constraint && gp->constraint->kind == TYPE_NAMED && gp->constraint->as.named.generic_arg_count)
                return tc_resolve_ast_type(ctx, gp->constraint->as.named.generic_args[0]);
            break;
        }
    } else if (seq->kind == TC_TY_NOMINAL && seq->as.nominal.type_def_idx < ctx->typedef_count) {
        const TcTypeDef *td = &ctx->typedefs[seq->as.nominal.type_def_idx];
        if (td->kind == TC_NOM_PROTOCOL && seq->as.nominal.type_arg_count)
            return tc_resolve(ctx, seq->as.nominal.type_args[0]);
        if (td->kind == TC_NOM_PROTOCOL && !ctx->opts.image) return tc_mk_unknown(ctx);
        if (td->ast_decl && td->kind != TC_NOM_PROTOCOL) {
            TcType *iterator = nullary_result(ctx, seq, "makeAsyncIterator");
            TcType *next = iterator ? nullary_result(ctx, iterator, "next") : NULL;
            if (next && next->kind == TC_TY_OPTIONAL) return tc_resolve(ctx, next->as.inner);
        }
    }
    TcType *element = tc_project_type(ctx, seq, sv_from_cstr("Element"));
    if (element) element = tc_resolve(ctx, tc_apply_body_eqs(ctx, element));
    if (element && element->kind != TC_TY_ERROR) return element;
    TcType *iterator = nullary_result(ctx, seq, "makeAsyncIterator");
    TcType *next = iterator ? nullary_result(ctx, iterator, "next") : NULL;
    return next && next->kind == TC_TY_OPTIONAL ? tc_resolve(ctx, next->as.inner) : tc_mk_unknown(ctx);
}

void tc_check_iteration_pattern(TcContext *ctx, const AstPattern *pat, TcType *type) {
    if (!pat || !type) return;
    type = tc_unwrap_alias(ctx, tc_resolve(ctx, type));
    if (type->kind == TC_TY_ERROR || type->kind == TC_TY_ANY) return;
    if (pat->kind == PAT_VALUE_BINDING) {
        tc_check_iteration_pattern(ctx, pat->as.binding.inner, type);
    } else if (pat->kind == PAT_TUPLE) {
        if (!pat->as.tuple.elem_count && type->kind == TC_TY_PRIM && type->as.prim == TC_PRIM_VOID) return;
        if (pat->as.tuple.elem_count == 1 && type->kind != TC_TY_TUPLE) {
            tc_check_iteration_pattern(ctx, pat->as.tuple.elems[0].pat, type);
        } else if (type->kind == TC_TY_TUPLE && pat->as.tuple.elem_count == type->as.tuple.count) {
            for (uint32_t i = 0; i < pat->as.tuple.elem_count; ++i)
                tc_check_iteration_pattern(ctx, pat->as.tuple.elems[i].pat, type->as.tuple.elems[i].type);
        } else {
            tc_diag_emit(ctx, TC_DIAG_ERROR, pat->loc,
                         "tuple pattern does not match sequence element type '%s'", tc_ty_str(ctx, type));
        }
    }
}

/* The payload of a case for one specialization of its enum. */
static TcTupleElem *case_payload(TcContext *ctx, TcType *target, uint32_t tid, const TcMemberDef *m) {
    if (!m->param_count) return NULL;
    TcSubst sub = {0};
    sub.self_type = target;
    tc_bind_type_args(ctx, &sub, target, tid);
    TcTupleElem *payload = ARENA_ALLOC_N(&ctx->arena, TcTupleElem, m->param_count);
    for (uint32_t i = 0; i < m->param_count; ++i) {
        StrView label = m->params[i].label;
        payload[i].label = sv_eq_cstr(label, "_") ? sv_empty() : label;
        payload[i].type = tc_subst(ctx, m->params[i].type, &sub, 0);
    }
    return payload;
}

/* A source type or a builtin value, about which everything is known. */
static bool fully_known(TcContext *ctx, TcType *ty) {
    ty = tc_unwrap_alias(ctx, tc_resolve(ctx, ty));
    if (ty->kind == TC_TY_OPTIONAL) return fully_known(ctx, ty->as.inner);
    if (ty->kind == TC_TY_VAR) return ctx->tvars[ty->as.var.id].lit_kind != TC_LIT_NONE;
    if (ty->kind == TC_TY_PRIM) return true;
    if (ty->kind != TC_TY_NOMINAL || ty->as.nominal.type_def_idx >= ctx->typedef_count) return false;
    const TcTypeDef *td = &ctx->typedefs[ty->as.nominal.type_def_idx];
    return td->ast_decl && td->kind != TC_NOM_PROTOCOL && !tc_type_has_unknown(ctx, ty, 0);
}

/* Whether `e` checks without an error, as a value of `want` if that is given. Nothing of it is kept. */
static bool tries(TcContext *ctx, const AstExpr *e, TcType *expected, TcType *want) {
    uint32_t mark = tc_trail_mark(ctx);
    bool silent = ctx->silent, failed = ctx->spec_had_error;
    int32_t cost = 0;
    ctx->silent = true;
    ctx->spec_had_error = false;
    TcType *own = tc_check_expr(ctx, e, expected, false);
    bool fits = !ctx->spec_had_error && (!want || tc_assignable(ctx, own, want, &cost));
    tc_trail_rollback(ctx, mark);
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    return fits;
}

/* `e ~= $match`, where $match is the value that is matched. Declares $match in the open scope. */
static AstExpr *comparison(TcContext *ctx, const AstExpr *e, TcType *ty) {
    AstExpr *subject = ARENA_ALLOC(&ctx->arena, AstExpr), *call = ARENA_ALLOC(&ctx->arena, AstExpr);
    subject->kind = EXPR_IDENT;
    subject->loc = e->loc;
    subject->as.ident.name = sv_from_cstr("$match");
    tc_scope_add_var(ctx, subject->as.ident.name, ty, false);
    call->kind = EXPR_BINARY;
    call->loc = e->loc;
    call->as.op_expr.op = sv_from_cstr("~=");
    call->as.op_expr.lhs = (AstExpr *)e;
    call->as.op_expr.rhs = subject;
    return call;
}

/* nil, true, false and the cases of enums are looked at without a comparison. */
static bool is_shape(const TcContext *ctx, const AstExpr *e) {
    if (e->kind == EXPR_NIL || e->kind == EXPR_BOOL) return true;
    const TcDeclRef *d = tc_expr_decl(ctx, e);
    if (!d && e->kind == EXPR_CALL) d = tc_expr_decl(ctx, e->as.call.callee);
    return d && d->kind == TC_REF_CASE;
}

/* An expression used as a pattern stands for a call of ~= with the
 * subject on the right. Optional and tuple syntax is matched by shape. */
static void match_expression(TcContext *ctx, const AstExpr *e, TcType *ty) {
    ty = tc_unwrap_alias(ctx, tc_resolve(ctx, ty));
    if (e->kind == EXPR_OPTIONAL_CHAIN && (ty->kind == TC_TY_ERROR || ty->kind == TC_TY_VAR)) {
        /* `x?` is a pattern here and does not ask x itself to be optional. */
        match_expression(ctx, e->as.unary.inner, tc_mk_error(ctx));
        return;
    }
    if (e->kind == EXPR_OPTIONAL_CHAIN) {
        tc_set_expr_type(ctx, e, ty);
        if (ty->kind != TC_TY_OPTIONAL) {
            tc_diag_emit(ctx, TC_DIAG_ERROR, e->loc,
                         "'?' pattern cannot match values of type '%s'", tc_ty_str(ctx, ty));
            ty = tc_mk_opt(ctx, tc_mk_error(ctx));
        }
        match_expression(ctx, e->as.unary.inner, ty->as.inner);
        return;
    }
    if (e->kind == EXPR_TUPLE && e->as.tuple.elem_count &&
        (e->as.tuple.elem_count == 1 || (ty->kind == TC_TY_TUPLE &&
                                         ty->as.tuple.count == e->as.tuple.elem_count))) {
        tc_set_expr_type(ctx, e, ty);
        for (uint32_t i = 0; i < e->as.tuple.elem_count; ++i)
            match_expression(ctx, e->as.tuple.elems[i].value,
                             e->as.tuple.elem_count == 1 ? ty : ty->as.tuple.elems[i].type);
        return;
    }
    if (ctx->silent || ty->kind == TC_TY_ERROR || ty->kind == TC_TY_VAR || e->kind == EXPR_WILDCARD) {
        (void)tc_check_expr(ctx, e, ty, false);
        return;
    }
    uint32_t errors = ctx->error_count;
    tc_push_scope(ctx);
    AstExpr *call = comparison(ctx, e, ty);
    /* A value of the subject's own type is compared by ==, unless the declaration of ~= can be read. */
    bool same = tries(ctx, e, ty, ty);
    if (!same && tries(ctx, call, NULL, NULL)) {
        (void)tc_check_expr(ctx, call, NULL, false);
        tc_ensure_expr_slot(ctx, e)->match = call;
    } else {
        TcType *own = tc_check_expr(ctx, e, ty, false);
        if (same && ctx->opts.image && ctx->error_count == errors && !is_shape(ctx, e) && tries(ctx, call, NULL, NULL)) {
            (void)tc_check_expr(ctx, call, NULL, false);
            tc_ensure_expr_slot(ctx, e)->match = call;
        }
        own = tc_literal_default(ctx, own);
        if (!same && ctx->error_count == errors && fully_known(ctx, own) && fully_known(ctx, ty) &&
            /* With an image every ~= is known, and none of them took the two. */
            (ctx->opts.image || !tc_has_operator_cands(ctx, sv_from_cstr("~="), own, ty)))
            tc_diag_emit(ctx, TC_DIAG_ERROR, e->loc,
                         "expression pattern of type '%s' cannot match values of type '%s'",
                         tc_ty_str(ctx, own), tc_ty_str(ctx, ty));
    }
    tc_pop_scope(ctx);
}

/* Under a leading let or var the parser can leave a pattern in expression
 * form: names, tuples of names, x? and any of these followed by a cast.
 * False when the expression is a value to compare with. */
static bool bind_expression(TcContext *ctx, const AstExpr *e, TcType *ty, bool is_mut) {
    ty = tc_resolve(ctx, ty);
    if (e->kind == EXPR_WILDCARD) return true;
    if (e->kind == EXPR_IDENT) {
        if (!sv_eq_cstr(e->as.ident.name, "_")) tc_scope_add_var(ctx, e->as.ident.name, ty, is_mut);
        tc_set_expr_type(ctx, e, ty);
        return true;
    }
    if (e->kind == EXPR_CAST && sv_eq_cstr(e->as.cast.op, "as")) {
        ty = tc_resolve_open_type(ctx, e->as.cast.type);
        tc_set_expr_type(ctx, e, ty);
        return bind_expression(ctx, e->as.cast.expr, ty, is_mut);
    }
    TcType *whole = tc_unwrap_alias(ctx, ty);
    if (e->kind == EXPR_OPTIONAL_CHAIN && (whole->kind == TC_TY_OPTIONAL || whole->kind == TC_TY_ERROR)) {
        tc_set_expr_type(ctx, e, ty);
        return bind_expression(ctx, e->as.unary.inner, whole->kind == TC_TY_OPTIONAL ? whole->as.inner : ty, is_mut);
    }
    if (e->kind == EXPR_TUPLE && e->as.tuple.elem_count) {
        uint32_t n = e->as.tuple.elem_count;
        bool parts = whole->kind == TC_TY_TUPLE && whole->as.tuple.count == n;
        if (n > 1u && !parts && whole->kind != TC_TY_ERROR) return false;
        tc_set_expr_type(ctx, e, ty);
        for (uint32_t i = 0; i < n; ++i) {
            const AstExpr *part = e->as.tuple.elems[i].value;
            TcType *own = parts ? whole->as.tuple.elems[i].type : ty;
            if (!bind_expression(ctx, part, own, is_mut)) match_expression(ctx, part, own);
        }
        return true;
    }
    return false;
}

/* `.name`, `.name(values)` or `T.name(values)`, which the parser takes for a case, as the expression that it is when the
 * type has a member of another kind there. NULL when something in it introduces a name. */
static const AstExpr *pattern_value(TcContext *ctx, const AstPattern *pat) {
    const AstPattern *values = pat->as.enum_case.sub_pat;
    if (values && values->kind != PAT_TUPLE) return NULL;
    AstExpr *member = ARENA_ALLOC(&ctx->arena, AstExpr);
    memset(member, 0, sizeof(*member));
    member->loc = pat->loc;
    if (pat->as.enum_case.type) {
        AstExpr *base = ARENA_ALLOC(&ctx->arena, AstExpr);
        memset(base, 0, sizeof(*base));
        base->kind = EXPR_TYPE;
        base->loc = pat->loc;
        base->as.type_expr.type = pat->as.enum_case.type;
        member->kind = EXPR_MEMBER;
        member->as.member.base = base;
        member->as.member.member = pat->as.enum_case.case_name;
    } else {
        member->kind = EXPR_IMPLICIT_MEMBER;
        member->as.ident = pat->as.enum_case.case_name;
    }
    if (!values) return member;
    const uint32_t count = values->as.tuple.elem_count;
    AstCallArg *args = ARENA_ALLOC_N(&ctx->arena, AstCallArg, count + 1u);
    memset(args, 0, sizeof(*args) * (count + 1u));
    for (uint32_t i = 0; i < count; ++i) {
        const AstTuplePatElem *from = &values->as.tuple.elems[i];
        const AstExpr *arg = from->pat->kind == PAT_EXPR ? from->pat->as.expr_pat.expr
                           : from->pat->kind == PAT_ENUM_CASE ? pattern_value(ctx, from->pat)
                           : NULL;
        if (!arg) return NULL;
        args[i].label = from->label;
        args[i].loc = from->pat->loc;
        args[i].value = (AstExpr *)arg;
    }
    AstExpr *call = ARENA_ALLOC(&ctx->arena, AstExpr);
    memset(call, 0, sizeof(*call));
    call->kind = EXPR_CALL;
    call->loc = pat->loc;
    call->as.call.callee = member;
    call->as.call.args = args;
    call->as.call.arg_count = count;
    return call;
}

/* Whether the type is an enum of the source with a case of this name. */
static bool names_case(TcContext *ctx, TcType *ty, StrView name) {
    uint32_t tid = tc_get_type_def_for_type(ctx, ty);
    if (tid >= ctx->typedef_count || !ctx->typedefs[tid].ast_decl || ctx->typedefs[tid].kind != TC_NOM_ENUM) return false;
    TcMemberDef ms[8];
    uint32_t n = tc_collect_members_rec(ctx, tid, name, true, false, ms, 8, 0);
    for (uint32_t i = 0; i < n; ++i)
        if (ms[i].kind == TC_MEM_CASE) return true;
    return false;
}

/* `let Failure.code(x)` is read as a call. Its arguments are the names that
 * the payload of the case gets, or its patterns when no let stands before. */
static bool bind_called_case(TcContext *ctx, const AstPattern *pat, TcType *ty, bool is_mut, bool is_case_pat) {
    const AstExpr *call = pat->as.expr_pat.expr, *callee = call->as.call.callee;
    if (!callee || call->as.call.trailer_count || !call->as.call.arg_count) return false;
    AstPattern *found = ARENA_ALLOC(&ctx->arena, AstPattern);
    memset(found, 0, sizeof(*found));
    found->kind = PAT_ENUM_CASE;
    found->loc = pat->loc;
    if (callee->kind == EXPR_MEMBER) {
        if (tc_expr_starts_with_implicit_member(callee->as.member.base)) return false;
        TcType *named = tc_resolve(ctx, tc_check_expr(ctx, callee->as.member.base, NULL, false));
        if (named->kind != TC_TY_METATYPE && named->kind != TC_TY_ERROR) return false;
        if (named->kind == TC_TY_METATYPE) named = tc_unwrap_alias(ctx, tc_resolve(ctx, named->as.inner));
        if (is_case_pat && !names_case(ctx, named, callee->as.member.member.name)) return false;
        /* The subject knows the generic arguments of the same enum. */
        TcType *subject = tc_unwrap_alias(ctx, ty);
        if (subject->kind == TC_TY_OPTIONAL) subject = tc_unwrap_alias(ctx, tc_resolve(ctx, subject->as.inner));
        if (named->kind == TC_TY_ERROR ||
            tc_get_type_def_for_type(ctx, named) != tc_get_type_def_for_type(ctx, subject)) ty = named;
        found->as.enum_case.case_name = callee->as.member.member;
        tc_set_expr_type(ctx, call, named);
    } else if (callee->kind == EXPR_IMPLICIT_MEMBER && !is_case_pat) {
        found->as.enum_case.case_name = callee->as.ident;
    } else {
        return false;
    }
    uint32_t n = call->as.call.arg_count;
    AstTuplePatElem *elems = ARENA_ALLOC_N(&ctx->arena, AstTuplePatElem, n);
    AstPattern *parts = ARENA_ALLOC_N(&ctx->arena, AstPattern, n + 1u);
    memset(parts, 0, sizeof(*parts) * (n + 1u));
    for (uint32_t i = 0; i < n; ++i) {
        const AstCallArg *arg = &call->as.call.args[i];
        if (!arg->value) return false;
        parts[i].kind = arg->value->kind == EXPR_WILDCARD ? PAT_WILDCARD : PAT_EXPR;
        parts[i].loc = arg->loc;
        if (parts[i].kind == PAT_EXPR) parts[i].as.expr_pat.expr = arg->value;
        elems[i].label = arg->label;
        elems[i].pat = &parts[i];
    }
    parts[n].kind = PAT_TUPLE;
    parts[n].loc = pat->loc;
    parts[n].as.tuple.elems = elems;
    parts[n].as.tuple.elem_count = n;
    found->as.enum_case.sub_pat = &parts[n];
    tc_bind_pattern(ctx, found, ty, is_mut, is_case_pat);
    return true;
}

/* The names that the patterns of a case bind belong to its body, which has copies that nobody wrote. */
void tc_fix_names(TcContext *ctx) {
    for (TcSymbol *v = ctx->cur_scope->syms; v; v = v->next) v->fixed = TC_FIXED_IMPLICIT;
}

/* Compares the subject with a static member as with any other expression. False: the pattern introduces a name. */
static bool match_member(TcContext *ctx, const AstPattern *pat, TcType *ty) {
    TcPatternSlot *slot = tc_pattern_slot(ctx, pat);
    const AstExpr *value = slot && slot->value ? slot->value : pattern_value(ctx, pat);
    if (!value) return false;
    if (slot && !ctx->silent) slot->value = value;
    match_expression(ctx, value, ty);
    return true;
}

/* Try matching a pattern parsed as a case as an expression (nested type init or custom `~=`). */
static bool tries_match_member(TcContext *ctx, const AstPattern *pat, TcType *ty) {
    const AstExpr *value = pattern_value(ctx, pat);
    if (!value) return false;
    bool ok = tries(ctx, value, ty, ty);
    if (!ok) {
        uint32_t mark = tc_trail_mark(ctx);
        bool silent = ctx->silent, failed = ctx->spec_had_error;
        ctx->silent = true;
        ctx->spec_had_error = false;
        tc_push_scope(ctx);
        AstExpr *call = comparison(ctx, value, ty);
        ok = tries(ctx, call, NULL, NULL);
        tc_pop_scope(ctx);
        tc_trail_rollback(ctx, mark);
        ctx->silent = silent;
        ctx->spec_had_error = failed;
    }
    return ok && match_member(ctx, pat, ty);
}

void tc_bind_pattern(TcContext *ctx, const AstPattern *pat, TcType *ty, bool is_mut,
                     bool is_case_pat) {
    if (!pat) return;
    ty = tc_resolve(ctx, ty);
    tc_record_pattern_type(ctx, pat, ty);
    switch (pat->kind) {
        case PAT_WILDCARD:
            break;
        case PAT_IDENT:
            if (!sv_eq_cstr(pat->as.ident.name, "_")) {
                tc_scope_add_var(ctx, pat->as.ident.name, ty, is_mut)->loc = pat->loc;
            }
            break;
        case PAT_VALUE_BINDING:
            tc_bind_pattern(ctx, pat->as.binding.inner, ty, pat->as.binding.is_var, false);
            break;
        case PAT_TUPLE:
            ty = tc_unwrap_alias(ctx, ty);
            if (pat->as.tuple.elem_count == 1 && ty->kind != TC_TY_TUPLE) {
                tc_bind_pattern(ctx, pat->as.tuple.elems[0].pat, ty, is_mut, is_case_pat);
            } else if (ty->kind == TC_TY_TUPLE && ty->as.tuple.count == pat->as.tuple.elem_count) {
                for (uint32_t i = 0; i < pat->as.tuple.elem_count; i++) {
                    tc_bind_pattern(ctx, pat->as.tuple.elems[i].pat, ty->as.tuple.elems[i].type,
                                    is_mut, is_case_pat);
                }
            } else {
                for (uint32_t i = 0; i < pat->as.tuple.elem_count; i++) {
                    tc_bind_pattern(ctx, pat->as.tuple.elems[i].pat, ty->kind == TC_TY_ERROR ? ty
                                    : tc_mk_tvar(ctx, TC_LIT_NONE, false), is_mut, is_case_pat);
                }
            }
            break;
        case PAT_OPTIONAL:
            ty = tc_unwrap_alias(ctx, ty);
            if (ty->kind == TC_TY_OPTIONAL) {
                tc_bind_pattern(ctx, pat->as.optional.inner, ty->as.inner, is_mut, is_case_pat);
            } else {
                if (ty->kind != TC_TY_ERROR && ty->kind != TC_TY_VAR && ty->kind != TC_TY_ANY)
                    tc_diag_emit(ctx, TC_DIAG_ERROR, pat->loc,
                                 "'?' pattern cannot match values of type '%s'", tc_ty_str(ctx, ty));
                tc_bind_pattern(ctx, pat->as.optional.inner, ty, is_mut, is_case_pat);
            }
            break;
        case PAT_IS: {
            TcType *to = tc_mark_written_existentials(ctx, pat->as.is_pat.type,
                                                      tc_resolve_open_type(ctx, pat->as.is_pat.type));
            tc_bind_pattern(ctx, pat->as.is_pat.sub, to, is_mut, is_case_pat);
            break;
        }
        case PAT_ENUM_CASE: {
            TcType *target = tc_unwrap_alias(ctx, ty);
            if (pat->as.enum_case.type) {
                /* Err.failed(let x) also matches a subject of a wider type. */
                TcType *subject = target->kind == TC_TY_OPTIONAL
                    ? tc_unwrap_alias(ctx, tc_resolve(ctx, target->as.inner)) : target;
                TcType *named = tc_unwrap_alias(ctx, tc_resolve(ctx,
                    tc_resolve_open_type(ctx, pat->as.enum_case.type)));
                if (named->kind == TC_TY_ERROR ||
                    tc_get_type_def_for_type(ctx, named) != tc_get_type_def_for_type(ctx, subject))
                    target = named;
            }
            if (target->kind == TC_TY_ERROR) {
                /* The payload still introduces names. */
                if (pat->as.enum_case.sub_pat)
                    tc_bind_pattern(ctx, pat->as.enum_case.sub_pat, target, is_mut, is_case_pat);
                break;
            }
            if (target->kind == TC_TY_VAR) {
                TcLitKind lk = ctx->tvars[target->as.var.id].lit_kind;
                if (lk == TC_LIT_INT) target = tc_mk_int(ctx);
                else if (lk == TC_LIT_FLOAT) target = tc_mk_double(ctx);
                else if (lk == TC_LIT_STRING) target = tc_mk_string(ctx);
            }
            bool opt_case = false;
            while (target->kind == TC_TY_OPTIONAL) {
                if (sv_eq_cstr(pat->as.enum_case.case_name.name, "some") ||
                    sv_eq_cstr(pat->as.enum_case.case_name.name, "none")) {
                    if (sv_eq_cstr(pat->as.enum_case.case_name.name, "some") && pat->as.enum_case.sub_pat) {
                        const AstPattern *sp = pat->as.enum_case.sub_pat;
                        if (sp->kind == PAT_TUPLE && sp->as.tuple.elem_count == 1 &&
                            !sp->as.tuple.elems[0].label.len)
                            sp = sp->as.tuple.elems[0].pat;
                        tc_bind_pattern(ctx, sp, target->as.inner, is_mut, is_case_pat);
                    }
                    opt_case = true;
                    break;
                }
                /* Unwrap Optional<Enum> for shorthand `case .foo:` matching `.some(.foo)` */
                target = tc_unwrap_alias(ctx, tc_resolve(ctx, target->as.inner));
                if (target->kind == TC_TY_ERROR) {
                    if (pat->as.enum_case.sub_pat)
                        tc_bind_pattern(ctx, pat->as.enum_case.sub_pat, target, is_mut, is_case_pat);
                    opt_case = true;
                    break;
                }
            }
            if (opt_case) break;
            uint32_t tid = tc_get_type_def_for_type(ctx, target);
            if (tid != TC_NO_INDEX) {
                TcMemberDef ms[8];
                uint32_t nm = tc_collect_members_rec(ctx, tid, pat->as.enum_case.case_name.name,
                                                     true, false, ms, 8, 0);
                if (nm == 0) {
                    if (tries_match_member(ctx, pat, ty)) break;
                    TcType *none = tc_missing_member(ctx, pat->loc, "type", target, tid,
                                                     pat->as.enum_case.case_name.name);
                    if (pat->as.enum_case.sub_pat)
                        tc_bind_pattern(ctx, pat->as.enum_case.sub_pat, none, is_mut, is_case_pat);
                    break;
                }
                const TcMemberDef *found = &ms[0];
                for (uint32_t i = 1; i < nm && found->kind != TC_MEM_CASE; ++i)
                    if (ms[i].kind == TC_MEM_CASE) found = &ms[i];
                if (found->kind != TC_MEM_CASE && match_member(ctx, pat, ty)) {
                    break;
                }
                TcPatternSlot *named = ctx->silent || found->kind != TC_MEM_CASE ? NULL : tc_pattern_slot(ctx, pat);
                if (named) {
                    TcDeclRef *ref = ARENA_ALLOC(&ctx->arena, TcDeclRef);
                    *ref = tc_member_ref(ctx, found);
                    named->decl = ref;
                }
                const AstPattern *sp = pat->as.enum_case.sub_pat;
                if (!sp) break;
                if (sp->kind == PAT_TUPLE && sp->as.tuple.elem_count == 1 &&
                    (found->param_count != 1 || !sp->as.tuple.elems[0].label.len))
                    sp = sp->as.tuple.elems[0].pat;
                TcTupleElem *payload = case_payload(ctx, target, tid, found);
                if (sp->kind == PAT_TUPLE && found->param_count > 1 && !found->is_from_sdk &&
                    sp->as.tuple.elem_count != found->param_count) {
                    tc_diag_emit(ctx, TC_DIAG_ERROR, pat->loc,
                                 "tuple pattern has the wrong length for the payload of '%.*s'",
                                 (int)found->name.len, found->name.ptr);
                    tc_bind_pattern(ctx, sp, tc_mk_error(ctx), is_mut, is_case_pat);
                } else if (sp->kind == PAT_TUPLE && found->param_count == sp->as.tuple.elem_count) {
                    for (uint32_t i = 0; i < found->param_count; ++i) {
                        StrView label = sp->as.tuple.elems[i].label;
                        /* Match Swift and pattern_norm: '_' matches any element, and a single unlabeled payload accepts any label. */
                        if (label.len && !sv_eq_cstr(label, "_") && found->kind == TC_MEM_CASE &&
                            !found->is_from_sdk && !sv_eq(label, payload[i].label) &&
                            !(found->param_count == 1 && !payload[i].label.len)) {
                            StrView expected = payload[i].label.len ? payload[i].label : sv_from_cstr("_");
                            tc_diag_emit(ctx, TC_DIAG_ERROR, pat->loc,
                                         "tuple pattern element label '%.*s' must be '%.*s'",
                                         (int)label.len, label.ptr,
                                         (int)expected.len, expected.ptr);
                        }
                        tc_bind_pattern(ctx, sp->as.tuple.elems[i].pat, payload[i].type, is_mut, is_case_pat);
                    }
                } else if (found->param_count == 1) {
                    tc_bind_pattern(ctx, sp, payload[0].type, is_mut, is_case_pat);
                } else if (found->param_count) {
                    /* One name takes the whole payload as a tuple. */
                    tc_bind_pattern(ctx, sp, tc_mk_tuple(ctx, payload, found->param_count), is_mut, is_case_pat);
                } else {
                    if (found->kind == TC_MEM_CASE && !found->is_from_sdk)
                        tc_diag_emit(ctx, TC_DIAG_ERROR, pat->loc,
                                     "enum case '%.*s' has no associated values",
                                     (int)found->name.len, found->name.ptr);
                    tc_bind_pattern(ctx, sp, tc_mk_error(ctx), is_mut, is_case_pat);
                }
            } else {
                if (target->kind != TC_TY_VAR && target->kind != TC_TY_ANY) {
                    tc_diag_emit(ctx, TC_DIAG_ERROR, pat->loc,
                                 "type '%s' has no member '%.*s'",
                                 tc_ty_str(ctx, target),
                                 (int)pat->as.enum_case.case_name.name.len,
                                 pat->as.enum_case.case_name.name.ptr);
                } else if (pat->as.enum_case.sub_pat) {
                    tc_bind_pattern(ctx, pat->as.enum_case.sub_pat, tc_mk_any(ctx), is_mut, true);
                }
            }
            break;
        }
        case PAT_EXPR: {
            /* Under a leading let/var the parser can represent a payload
             * binding such as x? by a postfix expression. It introduces
             * a new local whose type is the unwrapped payload. */
            const AstExpr *id = pat->as.expr_pat.expr;
            if (id && id->kind == EXPR_CALL && bind_called_case(ctx, pat, ty, is_mut, is_case_pat)) break;
            if (id && (is_case_pat || !bind_expression(ctx, id, ty, is_mut))) match_expression(ctx, id, ty);
            break;
        }
        default:
            break;
    }
}

void tc_check_conditions(TcContext *ctx, const AstCondition *conds, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        const AstCondition *c = &conds[i];
        switch (c->kind) {
            case COND_AVAILABILITY: tc_note_condition(ctx, c); break;
            case COND_EXPR: {
                TcType *et = tc_check_expr(ctx, c->expr, tc_mk_bool(ctx), false);
                int32_t cost = 0;
                if (!tc_assignable(ctx, et, tc_mk_bool(ctx), &cost)) {
                    tc_diag_emit(ctx, TC_DIAG_ERROR, c->loc,
                                 "cannot convert value of type '%s' to expected condition type 'Bool'",
                                 tc_ty_str(ctx, et));
                }
                break;
            }
            case COND_BINDING: {
                TcType *annot = c->type ? tc_resolve_open_type(ctx, c->type) : NULL;
                TcType *rhs_ty = NULL;
                if (c->expr) {
                    TcType *want = annot ? tc_mk_opt(ctx, annot) : tc_mk_opt(ctx, tc_mk_tvar(ctx, TC_LIT_NONE, false));
                    rhs_ty = tc_check_expr(ctx, c->expr, want, false);
                } else if (c->pattern && c->pattern->kind == PAT_IDENT) {
                    /* Swift 5.7+ shorthand: `if let x` */
                    StrView name = c->pattern->as.ident.name;
                    bool global = false;
                    TcSymbol *vs = tc_lookup_var_with_scope(ctx, name, &global);
                    if ((!vs || global) && ctx->cur_self_type && ctx->cur_owner_idx != TC_NO_INDEX) {
                        TcType *self_ty = tc_resolve(ctx, ctx->cur_self_type);
                        bool is_static = self_ty->kind == TC_TY_METATYPE;
                        TcType *owner = is_static ? tc_resolve(ctx, self_ty->as.inner) : self_ty;
                        uint32_t owner_tid = ctx->opts.image ? tc_image_self_def(ctx, owner) : TC_NO_INDEX;
                        if (owner_tid == TC_NO_INDEX) owner_tid = ctx->cur_owner_idx;
                        uint32_t n = 0;
                        TcMemberDef *fields = tc_all_members(ctx, owner_tid, name, is_static, !is_static, &n);
                        n = tc_filter_conditional_refs(ctx, owner, owner_tid, fields, n, false);
                        bool may_lack = tc_optional_requirement(ctx, fields, n, owner_tid);
                        for (uint32_t j = 0; j < n && !rhs_ty; ++j) {
                            if ((fields[j].kind == TC_MEM_VAR || fields[j].kind == TC_MEM_LET) &&
                                !(vs && tc_hidden_member(ctx, &fields[j]))) {
                                TcSubst sub;
                                tc_receiver_subst(ctx, &sub, owner, owner_tid, &fields[j]);
                                rhs_ty = tc_subst(ctx, fields[j].type ? fields[j].type : owner, &sub, 0);
                                if (may_lack) rhs_ty = tc_mk_opt(ctx, rhs_ty);
                            }
                        }
                        if (!rhs_ty) {
                            for (uint32_t j = 0; j < n && !rhs_ty; ++j) {
                                bool opt_fn = may_lack || (!ctx->opts.image && fields[j].ast_decl &&
                                                           (fields[j].ast_decl->mods & MOD_OPTIONAL));
                                if (opt_fn && fields[j].kind == TC_MEM_FUNC && !(vs && tc_hidden_member(ctx, &fields[j]))) {
                                    TcSubst sub;
                                    tc_receiver_subst(ctx, &sub, owner, owner_tid, &fields[j]);
                                    uint32_t np = fields[j].param_count;
                                    TcFuncParam *ps = np ? ARENA_ALLOC_N(&ctx->arena, TcFuncParam, np) : NULL;
                                    for (uint32_t k = 0; k < np; ++k) {
                                        ps[k] = (TcFuncParam){
                                            .label = fields[j].params[k].label,
                                            .type = tc_subst(ctx, fields[j].params[k].type, &sub, 0),
                                            .is_inout = fields[j].params[k].is_inout,
                                            .is_variadic = fields[j].params[k].is_variadic,
                                            .facts = fields[j].params[k].facts,
                                        };
                                    }
                                    TcType *ret = tc_subst(ctx, fields[j].ret_type ? fields[j].ret_type : tc_mk_void(ctx), &sub, 0);
                                    rhs_ty = tc_mk_opt(ctx, tc_mk_func(ctx, ps, np, ret, fields[j].is_throws, fields[j].is_async));
                                }
                            }
                        }
                    }
                    /* `guard let self` in an extension of Optional */
                    if (!rhs_ty && !vs && sv_eq_cstr(name, "self")) rhs_ty = ctx->cur_self_type;
                    if (!rhs_ty && !vs) {
                        tc_diag_emit(ctx, TC_DIAG_ERROR, c->loc,
                                     "cannot find '%.*s' in scope",
                                     (int)c->pattern->as.ident.name.len,
                                     c->pattern->as.ident.name.ptr);
                        break;
                    }
                    if (!rhs_ty) {
                        tc_init_read(ctx, vs, c->loc);
                        rhs_ty = vs->type;
                    }
                }
                if (rhs_ty) {
                    rhs_ty = tc_unwrap_alias(ctx, tc_apply_body_eqs(ctx, tc_unwrap_alias(ctx, tc_resolve(ctx, rhs_ty))));
                    if (rhs_ty->kind == TC_TY_VAR && ctx->tvars[rhs_ty->as.var.id].lit_kind == TC_LIT_NONE) {
                        /* A value whose type is still open is optional here. */
                        TcType *wrapped = tc_mk_opt(ctx, tc_mk_tvar(ctx, TC_LIT_NONE, false));
                        if (tc_unify(ctx, rhs_ty, wrapped, NULL)) rhs_ty = wrapped;
                    }
                    if (rhs_ty->kind != TC_TY_OPTIONAL && rhs_ty->kind != TC_TY_ERROR) {
                        tc_diag_emit(ctx, TC_DIAG_ERROR, c->loc,
                                     "initializer for conditional binding must have Optional type, not '%s'",
                                     tc_ty_str(ctx, rhs_ty));
                        tc_bind_pattern(ctx, c->pattern, tc_mk_error(ctx), c->is_var, false);
                    } else if (rhs_ty->kind == TC_TY_OPTIONAL) {
                        TcType *inner = rhs_ty->as.inner;
                        if (annot) {
                            int32_t cost = 0;
                            if (!tc_assignable(ctx, inner, annot, &cost)) {
                                tc_diag_emit(ctx, TC_DIAG_ERROR, c->loc,
                                             "cannot convert optional value of type '%s' to '%s'",
                                             tc_ty_str(ctx, inner), tc_ty_str(ctx, annot));
                            }
                            inner = annot;
                        }
                        tc_bind_pattern(ctx, c->pattern, inner, c->is_var, false);
                    } else {
                        /* The names exist even when the value is unknown. */
                        tc_bind_pattern(ctx, c->pattern, annot ? annot : rhs_ty, c->is_var, false);
                    }
                }
                break;
            }
            case COND_CASE: {
                uint32_t literals = ctx->deferred_count;
                TcType *annot = c->type ? tc_resolve_open_type(ctx, c->type) : NULL;
                TcType *et = tc_check_expr(ctx, c->expr, annot, false);
                if (annot) {
                    int32_t cost = 0;
                    if (!tc_assignable(ctx, et, annot, &cost))
                        tc_diag_emit(ctx, TC_DIAG_ERROR, c->loc, "cannot convert value of type '%s' to specified type '%s'",
                                     tc_ty_str(ctx, et), tc_ty_str(ctx, annot));
                } else tc_finish_literals(ctx, literals);
                tc_bind_pattern(ctx, c->pattern, annot ? annot : et, c->is_var, true);
                break;
            }
            default:
                break;
        }
    }
}

static TcCover cover_some(TcContext *ctx, TcCover inner) {
    TcCover some = {TC_COV_CASE, sv_from_cstr("some"), ARENA_ALLOC(&ctx->arena, TcCover), 1};
    some.args[0] = inner;
    return some;
}

/* A payload is written as a tuple pattern, or as arguments when the parser
 * saw no binding in it. */
static TcCover case_cover(TcContext *ctx, StrView name, const AstPattern *sub, const AstCallArg *args,
                          uint32_t arg_count, TcType *ty, bool binding) {
    TcCover none = {0};
    ty = tc_unwrap_alias(ctx, tc_resolve(ctx, ty));
    if (sub && sub->kind == PAT_TUPLE && sub->as.tuple.elem_count == 1) sub = sub->as.tuple.elems[0].pat;
    if (ty->kind == TC_TY_OPTIONAL) {
        if (sv_eq_cstr(name, "none")) return (TcCover){TC_COV_CASE, name, NULL, 0};
        if (sv_eq_cstr(name, "some")) {
            if (sub) return cover_some(ctx, pattern_cover(ctx, sub, ty->as.inner, binding));
            if (arg_count == 1)
                return cover_some(ctx, expression_cover(ctx, args[0].value, ty->as.inner, binding));
            return cover_some(ctx, (TcCover){.kind = TC_COV_ALL});
        }
        /* case .a also matches an optional holding .a. */
        return cover_some(ctx, case_cover(ctx, name, sub, args, arg_count, ty->as.inner, binding));
    }
    if (ty->kind != TC_TY_NOMINAL || ty->as.nominal.type_def_idx >= ctx->typedef_count) return none;
    uint32_t tid = ty->as.nominal.type_def_idx;
    const TcTypeDef *td = &ctx->typedefs[tid];
    const TcMemberDef *found = NULL;
    for (uint32_t i = 0; i < td->member_count && !found; ++i)
        if (td->members[i].kind == TC_MEM_CASE && sv_eq(td->members[i].name, name)) found = &td->members[i];
    if (!found) {
        /* Another member is compared by ~= and covers nothing certain. A
         * name the enum is not known to have is reported or excused where
         * the pattern is bound; it is no evidence of a missing case. */
        for (uint32_t i = 0; i < td->member_count; ++i) if (sv_eq(td->members[i].name, name)) return none;
        return td->kind == TC_NOM_ENUM ? (TcCover){.kind = TC_COV_ALL} : none;
    }
    TcCover cover = {TC_COV_CASE, name, NULL, found->param_count};
    if (!cover.count) return cover;
    cover.args = ARENA_ALLOC_N(&ctx->arena, TcCover, cover.count);
    for (uint32_t i = 0; i < cover.count; ++i) cover.args[i].kind = TC_COV_ALL;
    TcTupleElem *payload = case_payload(ctx, ty, tid, found);
    if (sub && cover.count == 1) {
        cover.args[0] = pattern_cover(ctx, sub, payload[0].type, binding);
    } else if (sub) {
        TcCover whole = pattern_cover(ctx, sub, tc_mk_tuple(ctx, payload, cover.count), binding);
        if (whole.kind == TC_COV_CASE && whole.count == cover.count) cover.args = whole.args;
        else if (whole.kind != TC_COV_ALL) return none;
    } else if (arg_count) {
        if (arg_count != cover.count) return none;
        for (uint32_t i = 0; i < arg_count; ++i)
            cover.args[i] = expression_cover(ctx, args[i].value, payload[i].type, binding);
    }
    return cover;
}

static TcCover expression_cover(TcContext *ctx, const AstExpr *e, TcType *ty, bool binding) {
    TcCover none = {0}, all = {.kind = TC_COV_ALL};
    ty = tc_unwrap_alias(ctx, tc_resolve(ctx, ty));
    if (!e) return none;
    switch (e->kind) {
        case EXPR_WILDCARD: return all;
        case EXPR_IDENT: return binding ? all : none;
        case EXPR_BOOL: {
            TcCover value = {TC_COV_CASE, sv_from_cstr(e->as.bool_val ? "true" : "false"), NULL, 0};
            return ty->kind == TC_TY_OPTIONAL ? cover_some(ctx, value) : value;
        }
        case EXPR_NIL: return (TcCover){TC_COV_CASE, sv_from_cstr("none"), NULL, 0};
        case EXPR_OPTIONAL_CHAIN:
            return ty->kind != TC_TY_OPTIONAL ? none
                 : cover_some(ctx, expression_cover(ctx, e->as.unary.inner, ty->as.inner, binding));
        case EXPR_CAST: {
            /* A cast that cannot fail adds no condition. */
            TcType *to = tc_unwrap_alias(ctx, tc_resolve(ctx, tc_resolve_open_type(ctx, e->as.cast.type)));
            return tc_type_same(ctx, to, ty) ? expression_cover(ctx, e->as.cast.expr, ty, binding) : none;
        }
        case EXPR_IMPLICIT_MEMBER:
            return case_cover(ctx, e->as.ident.name, NULL, NULL, 0, ty, binding);
        case EXPR_MEMBER:
            return case_cover(ctx, e->as.member.member.name, NULL, NULL, 0, ty, binding);
        case EXPR_CALL: {
            const AstExpr *callee = e->as.call.callee;
            if (e->as.call.trailer_count) return none;
            if (callee->kind == EXPR_IMPLICIT_MEMBER)
                return case_cover(ctx, callee->as.ident.name, NULL, e->as.call.args,
                                  e->as.call.arg_count, ty, binding);
            if (callee->kind == EXPR_MEMBER)
                return case_cover(ctx, callee->as.member.member.name, NULL, e->as.call.args,
                                  e->as.call.arg_count, ty, binding);
            return none;
        }
        case EXPR_TUPLE: {
            uint32_t n = e->as.tuple.elem_count;
            if (n == 1) return expression_cover(ctx, e->as.tuple.elems[0].value, ty, binding);
            if (ty->kind != TC_TY_TUPLE || ty->as.tuple.count != n) return n ? none : all;
            TcCover cover = {TC_COV_CASE, sv_empty(), ARENA_ALLOC_N(&ctx->arena, TcCover, n), n};
            for (uint32_t i = 0; i < n; ++i)
                cover.args[i] = expression_cover(ctx, e->as.tuple.elems[i].value,
                                                 ty->as.tuple.elems[i].type, binding);
            return cover;
        }
        default: return none;
    }
}

static TcCover pattern_cover(TcContext *ctx, const AstPattern *p, TcType *ty, bool binding) {
    TcCover none = {0}, all = {.kind = TC_COV_ALL};
    ty = tc_unwrap_alias(ctx, tc_resolve(ctx, ty));
    if (!p) return none;
    switch (p->kind) {
        case PAT_WILDCARD: case PAT_IDENT: return all;
        case PAT_VALUE_BINDING: return pattern_cover(ctx, p->as.binding.inner, ty, true);
        case PAT_OPTIONAL:
            return ty->kind != TC_TY_OPTIONAL ? none
                 : cover_some(ctx, pattern_cover(ctx, p->as.optional.inner, ty->as.inner, binding));
        case PAT_ENUM_CASE:
            return case_cover(ctx, p->as.enum_case.case_name.name, p->as.enum_case.sub_pat, NULL, 0,
                              ty, binding);
        case PAT_IS:
            if (!tc_type_same(ctx, tc_resolve_open_type(ctx, p->as.is_pat.type), ty)) return none;
            return p->as.is_pat.sub ? pattern_cover(ctx, p->as.is_pat.sub, ty, binding) : all;
        case PAT_EXPR: return expression_cover(ctx, p->as.expr_pat.expr, ty, binding);
        case PAT_TUPLE: {
            uint32_t n = p->as.tuple.elem_count;
            if (n == 1) return pattern_cover(ctx, p->as.tuple.elems[0].pat, ty, binding);
            if (ty->kind != TC_TY_TUPLE || ty->as.tuple.count != n) return n ? none : all;
            TcCover cover = {TC_COV_CASE, sv_empty(), ARENA_ALLOC_N(&ctx->arena, TcCover, n), n};
            for (uint32_t i = 0; i < n; ++i)
                cover.args[i] = pattern_cover(ctx, p->as.tuple.elems[i].pat, ty->as.tuple.elems[i].type,
                                              binding);
            return cover;
        }
        default: return none;
    }
}

/* A case that is unavailable on some platform cannot always be named. */
static bool case_is_unavailable(const TcMemberDef *m) {
    if (!m->ast_decl) return false;
    for (uint32_t i = 0; i < m->ast_decl->attrs.count; ++i) {
        const AstAttr *a = &m->ast_decl->attrs.items[i];
        StrView want = sv_from_cstr("unavailable");
        if (!sv_eq_cstr(a->name, "@available")) continue;
        for (uint32_t k = 0; k + want.len <= a->raw_args.len; ++k)
            if (!memcmp(a->raw_args.ptr + k, want.ptr, want.len)) return true;
    }
    return false;
}

/* Whether the rows together match every value of the column types. The first
 * column is split by constructor when some row names one; each constructor
 * then needs rows covering its arguments and the remaining columns. */
static bool rows_cover(TcContext *ctx, TcCover *const *rows, uint32_t n, TcType *const *types,
                       uint32_t cols, unsigned *steps) {
    if (!cols) return n > 0;
    if (!*steps) return true; /* too large to decide; leave it alone */
    --*steps;
    TcType *ty = tc_unwrap_alias(ctx, tc_resolve(ctx, types[0]));
    if (ty->kind == TC_TY_PRIM && ty->as.prim == TC_PRIM_NEVER) return true;
    bool split = false;
    for (uint32_t i = 0; i < n; ++i) if (rows[i][0].kind == TC_COV_CASE) split = true;
    if (ty->kind == TC_TY_ERROR || ty->kind == TC_TY_VAR) return true;

    TcTypeDef *td = ty->kind == TC_TY_NOMINAL && ty->as.nominal.type_def_idx < ctx->typedef_count
                  ? &ctx->typedefs[ty->as.nominal.type_def_idx] : NULL;
    bool is_enum = td && td->kind == TC_NOM_ENUM;
    /* The library table does not list the cases of its enums. */
    if (split && is_enum && (td->is_from_sdk || td->is_builtin)) return true;
    /* Nor does it say which of its types are imported enums. */
    if (td && tc_sdk_extension_only(ctx, td)) return true;
    uint32_t members = is_enum ? td->member_count : ty->kind == TC_TY_TUPLE ? 1u : 2u;
    bool known = false;
    for (uint32_t k = 0; k < members; ++k) {
        StrView tag = sv_empty();
        const TcTupleElem *args = NULL;
        TcTupleElem inner = {0};
        uint32_t count = 0;
        if (!split) {
            if (k) return true;
        } else if (is_enum) {
            const TcMemberDef *m = &ctx->typedefs[ty->as.nominal.type_def_idx].members[k];
            if (m->kind != TC_MEM_CASE || case_is_unavailable(m)) continue;
            tag = m->name;
            count = m->param_count;
            args = case_payload(ctx, ty, ty->as.nominal.type_def_idx, m);
        } else if (ty->kind == TC_TY_OPTIONAL) {
            tag = sv_from_cstr(k ? "none" : "some");
            count = k ? 0 : 1;
            inner.type = ty->as.inner;
            args = &inner;
        } else if (ty->kind == TC_TY_PRIM && ty->as.prim == TC_PRIM_BOOL) {
            tag = sv_from_cstr(k ? "false" : "true");
        } else if (ty->kind == TC_TY_TUPLE) {
            count = ty->as.tuple.count;
            args = ty->as.tuple.elems;
        } else {
            return true; /* a constructor of a type that is not understood */
        }
        known = true;
        uint32_t width = count + cols - 1u, kept = 0;
        TcCover **next = ARENA_ALLOC_N(&ctx->arena, TcCover *, n + 1u);
        TcType **kinds = ARENA_ALLOC_N(&ctx->arena, TcType *, width + 1u);
        for (uint32_t j = 0; j < count; ++j) kinds[j] = args[j].type;
        for (uint32_t j = 1; j < cols; ++j) kinds[count + j - 1u] = types[j];
        for (uint32_t i = 0; i < n; ++i) {
            const TcCover *head = &rows[i][0];
            if (head->kind == TC_COV_NONE ||
                (head->kind == TC_COV_CASE && (!sv_eq(head->tag, tag) || head->count != count))) continue;
            TcCover *row = ARENA_ALLOC_N(&ctx->arena, TcCover, width + 1u);
            for (uint32_t j = 0; j < count; ++j)
                row[j] = head->kind == TC_COV_CASE ? head->args[j] : (TcCover){.kind = TC_COV_ALL};
            for (uint32_t j = 1; j < cols; ++j) row[count + j - 1u] = rows[i][j];
            next[kept++] = row;
        }
        if (!rows_cover(ctx, next, kept, kinds, width, steps)) return false;
    }
    return known || !split;
}

static bool switch_is_exhaustive(TcContext *ctx, const AstStmt *s, TcType *subject) {
    uint32_t n = 0, limit = 0;
    for (uint32_t i = 0; i < s->as.switch_stmt.case_count; ++i) {
        const AstSwitchCase *sc = &s->as.switch_stmt.cases[i];
        if (sc->is_default || sc->if_config || sc->directive) return true;
        limit += sc->pattern_count;
    }
    if (!subject) return true;
    TcCover **rows = ARENA_ALLOC_N(&ctx->arena, TcCover *, limit + 1u);
    for (uint32_t i = 0; i < s->as.switch_stmt.case_count; ++i) {
        const AstSwitchCase *sc = &s->as.switch_stmt.cases[i];
        for (uint32_t j = 0; j < sc->pattern_count; ++j) {
            /* A guarded case never establishes coverage. */
            if (sc->where_clauses && sc->where_clauses[j]) continue;
            rows[n] = ARENA_ALLOC(&ctx->arena, TcCover);
            *rows[n++] = pattern_cover(ctx, sc->patterns[j], subject, false);
        }
    }
    unsigned steps = 4096;
    return rows_cover(ctx, rows, n, &subject, 1, &steps);
}

bool tc_init_switch_unmatched(TcContext *ctx, const AstStmt *s, TcType *subject) {
    return subject && !switch_is_exhaustive(ctx, s, subject);
}
