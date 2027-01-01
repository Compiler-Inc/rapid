#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"

/* Statements, bindings and function bodies. */

static bool expr_is_never(TcContext *ctx, const AstExpr *e) {
    TcType *t = tc_expr_type(ctx, e);
    return t && t->kind == TC_TY_PRIM && t->as.prim == TC_PRIM_NEVER;
}

/* Whether a statement list contains a break that leaves the statement
 * owning it. nested is set inside an inner loop or switch, where only a
 * labelled break can do so. */
static bool stmts_break_out(const AstStmt *const *stmts, uint32_t count, StrView label, bool nested) {
    for (uint32_t i = 0; i < count; ++i) {
        const AstStmt *s = stmts[i];
        if (!s) continue;
        switch (s->kind) {
            case STMT_BREAK:
                if (s->as.label.name.len ? sv_eq(s->as.label.name, label) : !nested) return true;
                break;
            case STMT_IF: case STMT_GUARD:
                if (stmts_break_out((const AstStmt *const *)s->as.if_stmt.then_body, s->as.if_stmt.then_count, label, nested) ||
                    stmts_break_out((const AstStmt *const *)s->as.if_stmt.else_body, s->as.if_stmt.else_count, label, nested) ||
                    (s->as.if_stmt.else_if &&
                     stmts_break_out((const AstStmt *const *)&s->as.if_stmt.else_if, 1, label, nested))) return true;
                break;
            case STMT_SWITCH:
                for (uint32_t c = 0; c < s->as.switch_stmt.case_count; ++c)
                    if (stmts_break_out((const AstStmt *const *)s->as.switch_stmt.cases[c].stmts,
                                        s->as.switch_stmt.cases[c].stmt_count, label, true)) return true;
                break;
            case STMT_WHILE:
                if (stmts_break_out((const AstStmt *const *)s->as.while_stmt.body, s->as.while_stmt.body_count, label, true)) return true;
                break;
            case STMT_REPEAT_WHILE:
                if (stmts_break_out((const AstStmt *const *)s->as.repeat_while.body, s->as.repeat_while.body_count, label, true)) return true;
                break;
            case STMT_FOR_IN:
                if (stmts_break_out((const AstStmt *const *)s->as.for_in.body, s->as.for_in.body_count, label, true)) return true;
                break;
            case STMT_DO:
                if (stmts_break_out((const AstStmt *const *)s->as.do_stmt.body, s->as.do_stmt.body_count, label, nested)) return true;
                for (uint32_t c = 0; c < s->as.do_stmt.catch_count; ++c)
                    if (stmts_break_out((const AstStmt *const *)s->as.do_stmt.catches[c].body,
                                        s->as.do_stmt.catches[c].body_count, label, nested)) return true;
                break;
            case STMT_LABELED:
                if (stmts_break_out((const AstStmt *const *)&s->as.labeled.stmt, 1, label, nested)) return true;
                break;
            case STMT_IF_CONFIG:
                for (uint32_t c = 0; c < s->as.if_config.clause_count; ++c)
                    if (stmts_break_out((const AstStmt *const *)s->as.if_config.clauses[c].stmts,
                                        s->as.if_config.clauses[c].stmt_count, label, nested)) return true;
                break;
            default: break;
        }
    }
    return false;
}

/* A call of a function that only a header of the imported modules can declare. It may be one like
 * exit(), which does not return. */
static bool may_be_never(TcContext *ctx, const AstExpr *e) {
    while (e && (e->kind == EXPR_TRY || e->kind == EXPR_AWAIT)) e = e->kind == EXPR_TRY ? e->as.try_expr.expr : e->as.unary.inner;
    if (!e || e->kind != EXPR_CALL || e->as.call.callee->kind != EXPR_IDENT) return false;
    TcType *t = tc_expr_type(ctx, e);
    return t && t->kind == TC_TY_ERROR && tc_name_may_be_imported(ctx, e->as.call.callee->as.ident.name);
}

bool tc_stmts_definitely_return(TcContext *ctx, AstStmt *const *stmts, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        const AstStmt *s = stmts[i];
        if (!s) continue;
        if (i + 1u == count && s->kind == STMT_EXPR && may_be_never(ctx, s->as.expr)) return true;
        if (s->kind == STMT_RETURN || s->kind == STMT_THROW) return true;
        if (s->kind == STMT_FALLTHROUGH) return true;
        if (s->kind == STMT_EXPR && expr_is_never(ctx, s->as.expr)) return true;
        StrView label = sv_empty();
        while (s->kind == STMT_LABELED && s->as.labeled.stmt) {
            label = s->as.labeled.label.name;
            s = s->as.labeled.stmt;
        }
        /* A loop with a constant true condition ends only through a break. */
        const AstCondition *loop = s->kind == STMT_WHILE && s->as.while_stmt.cond_count == 1
                                   ? &s->as.while_stmt.conds[0] : NULL;
        if (loop && loop->kind == COND_EXPR && loop->expr && loop->expr->kind == EXPR_BOOL &&
            loop->expr->as.bool_val &&
            !stmts_break_out((const AstStmt *const *)s->as.while_stmt.body, s->as.while_stmt.body_count, label, false)) return true;
        const AstExpr *again = s->kind == STMT_REPEAT_WHILE ? s->as.repeat_while.cond : NULL;
        if (again && !stmts_break_out((const AstStmt *const *)s->as.repeat_while.body, s->as.repeat_while.body_count, label, false) &&
            ((again->kind == EXPR_BOOL && again->as.bool_val) ||
             tc_stmts_definitely_return(ctx, s->as.repeat_while.body, s->as.repeat_while.body_count))) return true;
        if (label.len && stmts_break_out(&s, 1, label, true)) continue;
        if (s->kind == STMT_DO) {
            bool all = tc_stmts_definitely_return(ctx, s->as.do_stmt.body, s->as.do_stmt.body_count);
            for (uint32_t c = 0; all && c < s->as.do_stmt.catch_count; ++c)
                all = tc_stmts_definitely_return(ctx, s->as.do_stmt.catches[c].body,
                                                 s->as.do_stmt.catches[c].body_count);
            if (all) return true;
        }
        if (s->kind == STMT_IF_CONFIG)
            for (uint32_t c = 0; c < s->as.if_config.clause_count; ++c)
                if (tc_stmts_definitely_return(ctx, s->as.if_config.clauses[c].stmts,
                                               s->as.if_config.clauses[c].stmt_count)) return true;
        if (s->kind == STMT_IF) {
            bool then_r = tc_stmts_definitely_return(ctx, s->as.if_stmt.then_body, s->as.if_stmt.then_count);
            bool else_r = false;
            if (s->as.if_stmt.else_if) {
                AstStmt *ei = s->as.if_stmt.else_if;
                else_r = tc_stmts_definitely_return(ctx, &ei, 1);
            } else if (s->as.if_stmt.else_count > 0) {
                else_r = tc_stmts_definitely_return(ctx, s->as.if_stmt.else_body, s->as.if_stmt.else_count);
            }
            if (then_r && else_r) return true;
        }
        if (s->kind == STMT_SWITCH && s->as.switch_stmt.case_count > 0) {
            bool all_ret = true;
            for (uint32_t c = 0; c < s->as.switch_stmt.case_count; c++) {
                const AstSwitchCase *sc = &s->as.switch_stmt.cases[c];
                if (!tc_stmts_definitely_return(ctx, sc->stmts, sc->stmt_count) ||
                    stmts_break_out((const AstStmt *const *)sc->stmts, sc->stmt_count, label, false)) {
                    all_ret = false;
                    break;
                }
            }
            /* A switch that is not exhaustive is an error of its own, so
             * control never passes one whose cases all leave. */
            if (all_ret) return true;
        }
    }
    return false;
}

/* A body whose parameter has no values never runs, so it need not return. */
bool tc_uninhabited(TcContext *ctx, TcType *ty) {
    ty = tc_unwrap_alias(ctx, tc_resolve(ctx, ty));
    if (ty->kind == TC_TY_PRIM) return ty->as.prim == TC_PRIM_NEVER;
    if (ty->kind == TC_TY_TUPLE) {
        for (uint32_t i = 0; i < ty->as.tuple.count; ++i)
            if (tc_uninhabited(ctx, ty->as.tuple.elems[i].type)) return true;
        return false;
    }
    if (ty->kind != TC_TY_NOMINAL || ty->as.nominal.type_def_idx >= ctx->typedef_count) return false;
    const TcTypeDef *td = &ctx->typedefs[ty->as.nominal.type_def_idx];
    if (td->kind != TC_NOM_ENUM || !td->ast_decl) return false;
    for (uint32_t i = 0; i < td->member_count; ++i) if (td->members[i].kind == TC_MEM_CASE) return false;
    return true;
}

/* Share the conversion rules for explicit returns, single expressions,
 * and value-producing branches. The original expression nodes still own
 * the inferred types and overload resolutions. */
static void check_returning_body(TcContext *ctx, AstStmt *const *body, uint32_t count, const void *owner,
                                 TcType *builder, bool returns, const char *kind, SrcLoc loc) {
    const void *key = tc_body_key(body, count, owner);
    const bool plain = !builder || tc_body_returns(body, count);
    if (plain) tc_note_plain_body(ctx, key, builder != NULL);
    if (!plain && ctx->opts.build) {
        tc_check_built_body(ctx, key, builder, body, count, loc);
        /* Still check plain statements when the builder is unknown so resolved
         * names and types remain attached; tc_built_body stays TC_BODY_REFUSED. */
        if (builder->kind == TC_TY_ERROR) tc_check_stmts(ctx, body, count);
        return;
    }
    if (!plain) {
        if (builder->kind == TC_TY_ERROR && !ctx->opts.image)
            tc_diag_emit(ctx, TC_DIAG_ERROR, loc, "cannot determine the result builder for this declaration");
        TcType *built = tc_check_builder_body(ctx, builder, body, count, ctx->cur_ret_type, loc);
        if (!tc_assignable(ctx, built, ctx->cur_ret_type, NULL))
            tc_diag_emit(ctx, TC_DIAG_ERROR, loc,
                         "cannot convert return expression of type '%s' to return type '%s'",
                         tc_ty_str(ctx, built), tc_ty_str(ctx, ctx->cur_ret_type));
        return;
    }
    TcType *ret = tc_unwrap_alias(ctx, tc_resolve(ctx, ctx->cur_ret_type));
    /* Never supplies a contextual type to a single expression even though a
     * nonreturning body needs no explicit return on any path. */
    bool gives_context = returns && !(ret->kind == TC_TY_PRIM && ret->as.prim == TC_PRIM_VOID);
    bool needs_result = gives_context && ret->kind != TC_TY_ERROR &&
        !(ret->kind == TC_TY_PRIM && ret->as.prim == TC_PRIM_NEVER);
    bool fails = ctx->in_init && count == 1 && body[0]->kind == STMT_EXPR && body[0]->as.expr->kind == EXPR_NIL;
    /* The value of a single expression also belongs to a result type that
     * is not known here, which then says nothing about its shorthand members. */
    AstStmt *implicit = (gives_context && count == 1) || fails ? tc_implicit_result_stmt(ctx, body[0]) : NULL;
    if (implicit) body = &implicit;
    tc_check_stmts(ctx, body, count);
    if (needs_result && !ctx->opts.flow_elsewhere && !tc_stmts_definitely_return(ctx, body, count))
        tc_diag_emit(ctx, TC_DIAG_ERROR, loc, "missing return in %s expected to return '%s'",
                     kind, tc_ty_str(ctx, ctx->cur_ret_type));
}

void tc_check_computed_getter_body(TcContext *ctx, const AstDecl *decl, const AstAccessor *acc,
                                   StrView name, TcType *prop_ty) {
    ctx->cur_ret_type = prop_ty;
    TcType *outer = ctx->init_flow.throws_as;
    ctx->init_flow.throws_as = acc->throws_type ? tc_resolve_ast_type(ctx, acc->throws_type) : NULL;
    check_returning_body(ctx, acc->body, acc->body_count, acc, tc_member_builder(ctx, decl, acc, name),
                         true, "computed property", decl->loc);
    ctx->init_flow.throws_as = outer;
}

/* An empty trailing closure on a binding is represented as an empty
 * accessor block. Recover the call in the context arena so backtracking
 * and queries keep the original syntax tree intact. */
static TcType *check_binding_expr(TcContext *ctx, const AstPatternBinding *b, TcType *hint) {
    if (!b->has_accessor_block || b->accessor_count)
        return tc_check_expr(ctx, b->init, hint, false);
    AstExpr *call = ARENA_ALLOC(&ctx->arena, AstExpr);
    if (b->init->kind == EXPR_CALL && !b->init->as.call.trailer_count) {
        *call = *b->init;
    } else {
        call->kind = EXPR_CALL;
        call->loc = b->init->loc;
        call->as.call.callee = b->init;
    }
    AstExpr *empty = ARENA_ALLOC(&ctx->arena, AstExpr);
    empty->kind = EXPR_CLOSURE;
    empty->loc = call->loc;
    call->as.call.trailers = ARENA_ALLOC(&ctx->arena, AstTrailingClosure);
    call->as.call.trailer_count = 1;
    call->as.call.trailers[0].closure = empty;
    TcType *result = tc_check_expr(ctx, call, hint, false);
    if (!ctx->silent) {
        tc_set_expr_type(ctx, b->init, result);
        tc_expr_slot(ctx, b->init)->call = tc_expr_slot(ctx, call)->call;
    }
    return result;
}

/* A declaration fixes the type of its names. A variable that its value left
 * open would otherwise take the type of whatever use comes first. */
static void close_open_parts(TcContext *ctx, TcType *ty, uint32_t first, unsigned depth) {
    ty = tc_resolve(ctx, ty);
    if (depth > 12u) return;
    switch (ty->kind) {
        case TC_TY_VAR:
            if (ty->as.var.id < first || ctx->tvars[ty->as.var.id].lit_kind != TC_LIT_NONE) return;
            (void)tc_unify(ctx, ty, tc_mk_unknown(ctx), NULL);
            return;
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: case TC_TY_METATYPE:
            close_open_parts(ctx, ty->as.inner, first, depth + 1u);
            return;
        case TC_TY_DICT:
            close_open_parts(ctx, ty->as.dict.key, first, depth + 1u);
            close_open_parts(ctx, ty->as.dict.val, first, depth + 1u);
            return;
        case TC_TY_TUPLE:
            for (uint32_t i = 0; i < ty->as.tuple.count; ++i)
                close_open_parts(ctx, ty->as.tuple.elems[i].type, first, depth + 1u);
            return;
        case TC_TY_NOMINAL:
            for (uint32_t i = 0; i < ty->as.nominal.type_arg_count; ++i)
                close_open_parts(ctx, ty->as.nominal.type_args[i], first, depth + 1u);
            return;
        case TC_TY_FUNC:
            for (uint32_t i = 0; i < ty->as.func.param_count; ++i)
                close_open_parts(ctx, ty->as.func.params[i].type, first, depth + 1u);
            close_open_parts(ctx, ty->as.func.ret, first, depth + 1u);
            return;
        default: return;
    }
}

static TcType *tuple_pattern_hint(TcContext *ctx, const AstPattern *pat) {
    while (pat && pat->kind == PAT_VALUE_BINDING) pat = pat->as.binding.inner;
    if (!pat || pat->kind != PAT_TUPLE || pat->as.tuple.elem_count < 2) return NULL;
    uint32_t n = pat->as.tuple.elem_count;
    TcTupleElem *elems = ARENA_ALLOC_N(&ctx->arena, TcTupleElem, n);
    for (uint32_t i = 0; i < n; ++i) {
        elems[i].label = pat->as.tuple.elems[i].label;
        elems[i].type = tc_mk_tvar(ctx, TC_LIT_NONE, false);
    }
    return tc_mk_tuple(ctx, elems, n);
}

TcType *tc_check_binding_value(TcContext *ctx, const AstPatternBinding *b, TcType *hint) {
    uint32_t first = ctx->deferred_count, first_var = ctx->tvar_count;
    if (!ctx->in_closure) ++ctx->closure_epoch;
    const AstExpr *outer = ctx->whole_value, *whole = !hint && !ctx->in_closure ? b->init : NULL;
    while (whole && whole->kind == EXPR_TUPLE && whole->as.tuple.elem_count == 1) whole = whole->as.tuple.elems[0].value;
    ctx->whole_value = whole;
    TcType *pat_hint = !hint ? tuple_pattern_hint(ctx, b->pattern) : NULL;
    TcType *type = check_binding_expr(ctx, b, hint ? hint : pat_hint);
    ctx->whole_value = outer;
    if (hint) tc_record_wanted(ctx, b->init, hint);
    if (!hint) {
        /* Only visit literals introduced here. Previously inferred aggregate
         * types can share arbitrarily deep subtrees. */
        tc_finish_literals(ctx, first);
        type = tc_resolve(ctx, type);
        if (ctx->silent && type->kind == TC_TY_VAR)
            tc_default_literal(ctx, type->as.var.id, b->init->loc);
        if (!ctx->silent) close_open_parts(ctx, type, first_var, 0);
        type = tc_plain_optional(ctx, type);
    }
    return type;
}

TcType *tc_open_lazy_type(TcContext *ctx, const AstDecl *lazy) {
    const AstPattern *name = lazy->as.var_decl.bindings[0].pattern;
    TcType *type = tc_pattern_type(ctx, name);
    if (type) return type;
    type = tc_mk_tvar(ctx, TC_LIT_NONE, false);
    ctx->tvars[type->as.var.id].undecided = true;
    tc_record_pattern_type(ctx, name, type);
    return type;
}

/* The type of a local variable that expansion made from its value, which stands in the getter. */
static TcType *local_getter_type(TcContext *ctx, const AstPatternBinding *b, const AstExpr *in_getter) {
    TcType *known = tc_pattern_type(ctx, b->pattern);
    if (known) return known;
    const AstPatternBinding value = {.pattern = b->pattern, .init = (AstExpr *)(uintptr_t)in_getter};
    const bool silent = ctx->silent, failed = ctx->spec_had_error;
    const uint32_t mark = tc_trail_mark(ctx);
    TcType *type = tc_mk_tvar(ctx, TC_LIT_NONE, false);
    ctx->silent = true;
    ctx->spec_had_error = false;
    TcType *found = tc_check_binding_value(ctx, &value, NULL);
    tc_default_type_literals(ctx, found, value.init->loc, 0);
    int32_t cost = 0;
    if (!ctx->spec_had_error) (void)tc_unify(ctx, type, found, &cost);
    if (ctx->spec_had_error || tc_type_has_unknown(ctx, type, 0)) {
        tc_trail_rollback(ctx, mark);
        type = tc_mk_unknown(ctx);
    }
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    tc_record_pattern_type(ctx, b->pattern, type);
    return type;
}

/* The storage of a local one comes before the getter that has the value, so whoever asks first looks at that. */
static TcType *local_lazy_type(TcContext *ctx, const AstDecl *lazy) {
    const AstPatternBinding *b = &lazy->as.var_decl.bindings[0];
    return local_getter_type(ctx, b, ast_lazy_value(b));
}

static bool is_bare_placeholder(const AstType *at) {
    while (at && at->kind == TYPE_TUPLE && at->as.tuple.elem_count == 1 && !at->as.tuple.elems[0].label.len)
        at = at->as.tuple.elems[0].type;
    return at && at->kind == TYPE_NAMED && !at->as.named.base &&
           !at->as.named.generic_arg_count && sv_eq_cstr(at->as.named.name.name, "_");
}

void tc_check_var_decl(TcContext *ctx, const AstDecl *decl, bool is_global) {
    (void)is_global;
    bool is_mut = (decl->kind == DECL_VAR);
    for (uint32_t i = 0; i < decl->as.var_decl.binding_count; i++) {
        const AstPatternBinding *b = &decl->as.var_decl.bindings[i];
        const AstExpr *made = b->type || b->init || b->storage_of || b->typed_by_getter ? NULL : tc_getter_value(b);
        TcType *annot = made ? local_getter_type(ctx, b, made)
                      : b->storage_of ? tc_mk_opt(ctx, local_lazy_type(ctx, b->storage_of))
                      : b->typed_by_getter ? local_lazy_type(ctx, decl)
                      : !b->type ? NULL : b->init && !is_bare_placeholder(b->type) ? tc_resolve_open_type(ctx, b->type)
                                        : tc_resolve_ast_type(ctx, b->type);
        TcType *final_ty = annot;
        TcWrapping *wrapping = NULL;
        if (is_mut && decl->attrs.count && b->pattern && b->pattern->kind == PAT_IDENT &&
            (!b->has_accessor_block || b->init)) {
            TcType *value = annot ? annot : tc_mk_tvar(ctx, TC_LIT_NONE, false);
            wrapping = tc_open_wrapping(ctx, &decl->attrs, value);
            if (wrapping) {
                if (!wrapping->matches && !wrapping->from_library && !wrapping->is_generic)
                    tc_diag_emit(ctx, TC_DIAG_ERROR, decl->loc,
                                 "property type '%s' does not match 'wrappedValue' type '%s'", tc_ty_str(ctx, value),
                                 tc_ty_str(ctx, wrapping->levels[wrapping->count - 1u].property.type));
                tc_check_wrapped_value(ctx, wrapping, b);
                final_ty = value;
            }
        }
        if (wrapping) {
            /* checked above */
        } else if (b->init) {
            bool outer = ctx->in_await;
            ctx->in_await = outer || (decl->mods & MOD_ASYNC);
            TcType *init_ty = tc_check_binding_value(ctx, b, annot);
            ctx->in_await = outer;
            if (annot) {
                int32_t c = 0;
                if (!tc_assignable(ctx, init_ty, annot, &c)) {
                    tc_diag_emit(ctx, TC_DIAG_ERROR, b->init->loc,
                                 "cannot convert value of type '%s' to specified type '%s'",
                                 tc_ty_str(ctx, init_ty), tc_ty_str(ctx, annot));
                    final_ty = annot;
                }
            } else {
                /* `weak var x = object` can lose the object, so x is optional. */
                final_ty = decl->mods & MOD_WEAK ? tc_flatten_opt(ctx, init_ty) : init_ty;
            }
        } else if (!annot && tc_is_made_variable(ctx, b->pattern)) {
            final_ty = tc_mk_tvar(ctx, TC_LIT_NONE, false); /* see typecheck_built.c */
        } else if (!annot) {
            tc_diag_emit(ctx, TC_DIAG_ERROR, decl->loc,
                         "type annotation missing in pattern");
            final_ty = tc_mk_error(ctx);
        }
        /* Computed property getter/setter/observers */
        if (b->has_accessor_block && annot) {
            if (b->accessor_count == 0 && !b->init) {
                TcType *rty = tc_resolve(ctx, annot);
                bool is_void_or_never = (rty->kind == TC_TY_PRIM &&
                                         (rty->as.prim == TC_PRIM_VOID || rty->as.prim == TC_PRIM_NEVER));
                if (!is_void_or_never && rty->kind != TC_TY_ERROR &&
                    !tc_builder_from_attrs(ctx, &decl->attrs)) {
                    tc_diag_emit(ctx, TC_DIAG_ERROR, decl->loc,
                                 "missing return in computed property expected to return '%s'",
                                 tc_ty_str(ctx, annot));
                }
            }
        }
        /* A local lazy var's getter holds its initializer, which must not see the variable itself. */
        if (b->is_lazy) {
            for (uint32_t a = 0; final_ty && a < b->accessor_count; a++)
                tc_check_accessor_body(ctx, decl, &b->accessors[a], sv_empty(), final_ty);
        }
        /* The names of a tuple pattern have types of their own. */
        if (final_ty && !wrapping && !b->storage_of && b->pattern && b->pattern->kind == PAT_IDENT)
            tc_check_reference_ownership(ctx, decl->mods, b->type, final_ty, decl->loc);
        if (final_ty) {
            TcSymbol *prior = ctx->cur_scope->syms;
            ctx->wrapped_binding = wrapping && wrapping->from_library;
            tc_bind_pattern(ctx, b->pattern, final_ty, wrapping ? wrapping->access != TC_INDEX_GET : is_mut, false);
            ctx->wrapped_binding = false;
            for (TcSymbol *v = ctx->cur_scope->syms; v != prior; v = v->next) {
                v->ast_decl = decl;
                if (!is_mut) continue;
                v->fixed = TC_FIXED_GET_ONLY;
                v->is_mutable = v->is_mutable && (wrapping || tc_binding_writable(b));
            }
            if (!b->init && (annot || tc_is_made_variable(ctx, b->pattern)) && !b->has_accessor_block &&
                !(wrapping && tc_wrapping_has_default(ctx, wrapping, false))) {
                for (TcSymbol *v = ctx->cur_scope->syms; v != prior; v = v->next) {
                    /* An uninitialized optional var implicitly contains nil. */
                    if (v->is_mutable && tc_unwrap_alias(ctx, tc_resolve(ctx, v->type))->kind == TC_TY_OPTIONAL)
                        continue;
                    v->init_state = TC_INIT_UNINITIALIZED;
                    v->init_owner = ctx->init_flow.owner;
                    v->init_prev = ctx->init_flow.active;
                    ctx->init_flow.active = v;
                }
            }
            if (wrapping) tc_scope_add_wrapping(ctx, wrapping, b->pattern->as.ident.name, true);
        }
        /* The accessors come last because an observer uses the variable itself. */
        if (!b->is_lazy) {
            for (uint32_t a = 0; final_ty && a < b->accessor_count; a++)
                tc_check_accessor_body(ctx, decl, &b->accessors[a], sv_empty(), final_ty);
        }
    }
}

/* A default that serves for every T, such as `[]` for [T], says nothing about T. */
bool tc_fits_as_written(TcContext *ctx, const AstExpr *value, TcType *want) {
    TcType *have = tc_try_context(ctx, value, want);
    if (!have) return false;
    const uint32_t mark = tc_trail_mark(ctx);
    int32_t cost = 0;
    const bool fits = tc_assignable(ctx, have, want, &cost);
    tc_trail_rollback(ctx, mark);
    return fits;
}

/* Whether the clause says more than `T: P`: what a member of T is. */
static bool speaks_of_members(const AstWhereClause *where) {
    for (uint32_t i = 0; where && i < where->req_count; ++i) {
        const AstGenericReq *r = &where->reqs[i];
        if (r->kind != REQ_CONFORM || !r->lhs || r->lhs->kind != TYPE_NAMED || r->lhs->as.named.base) return true;
    }
    return false;
}

/* A default that does not serve for every T is taken for its usual type. What a bound says about a list, a dictionary, `true`,
 * `nil` or the pieces of a string is not known here for a type parameter, so that such a value may serve after all. */
static bool may_serve(TcContext *ctx, const AstExpr *e, const TcFuncParamInfo *param, const AstWhereClause *where) {
    static const struct { AstExprKind kind; const char *protocol; } unclear[] = {
        {EXPR_ARRAY, "ExpressibleByArrayLiteral"}, {EXPR_DICT, "ExpressibleByDictionaryLiteral"},
        {EXPR_BOOL, "ExpressibleByBooleanLiteral"}, {EXPR_NIL, "ExpressibleByNilLiteral"},
        {EXPR_STRING_INTERP, "ExpressibleByStringInterpolation"}};
    switch (e->kind) {
        case EXPR_PREFIX: return may_serve(ctx, e->as.op_expr.rhs, param, where);
        case EXPR_BINARY: return may_serve(ctx, e->as.op_expr.lhs, param, where) || may_serve(ctx, e->as.op_expr.rhs, param, where);
        case EXPR_TERNARY: return may_serve(ctx, e->as.ternary.then_expr, param, where) || may_serve(ctx, e->as.ternary.else_expr, param, where);
        case EXPR_TUPLE:
            for (uint32_t i = 0; i < e->as.tuple.elem_count; ++i)
                if (may_serve(ctx, e->as.tuple.elems[i].value, param, where)) return true;
            return false;
        case EXPR_CLOSURE:
            return e->as.closure.body_count == 1 && e->as.closure.body[0]->kind == STMT_EXPR &&
                   may_serve(ctx, e->as.closure.body[0]->as.expr, param, where);
        default: break;
    }
    for (size_t k = 0; k < sizeof(unclear) / sizeof(unclear[0]); ++k) {
        if (e->kind != unclear[k].kind) continue;
        /* `\(x)` needs a piece that only an equation for the pieces of T can promise. */
        if (e->kind == EXPR_STRING_INTERP && !speaks_of_members(where)) return false;
        for (uint32_t g = 0; g < ctx->active_gen_count; ++g) {
            TcType *t = tc_mk_gen(ctx, ctx->active_gens[g].name, ctx->active_gens[g].id);
            if (tc_names_param(ctx, param->type, t->as.gen_param.id, 0) && tc_gen_param_satisfies_proto(ctx, t, unclear[k].protocol)) return true;
        }
    }
    return false;
}

/* The protocol that `T: P`, in the brackets or behind `where`, names for a parameter; NULL: none. */
static const AstType *bound_of(const TcGenParamInfo *g, const AstWhereClause *where) {
    if (g->constraint) return g->constraint;
    for (uint32_t i = 0; where && i < where->req_count; ++i) {
        const AstGenericReq *r = &where->reqs[i];
        if (r->kind == REQ_CONFORM && r->lhs && r->lhs->kind == TYPE_NAMED && !r->lhs->as.named.base &&
            sv_eq(r->lhs->as.named.name.name, g->name)) return r->rhs;
    }
    return NULL;
}

/* A variable for each parameter, which the default may fix. */
static void open_params(TcContext *ctx, TcSubst *open, const TcGenParamInfo *gen_params, uint32_t count,
                        const AstWhereClause *where) {
    for (uint32_t g = 0; g < count; ++g) {
        TcType *var = tc_mk_tvar(ctx, TC_LIT_NONE, false);
        ctx->tvars[var->as.var.id].constraint = bound_of(&gen_params[g], where);
        tc_subst_add(open, gen_params[g].id, var);
    }
}

/* Of a function, or of a case of an enum: its `gen_params` and `where` are its own, and it `makes` a value of the owner. */
typedef struct Defaults {
    const AstParam *written;
    const TcFuncParamInfo *params;
    uint32_t written_count, param_count;
    TcGenParamInfo *gen_params;
    uint32_t gen_param_count;
    const AstWhereClause *where;
    bool makes;
} Defaults;

typedef struct TcDeferredLocal {
    const AstDecl *decl;
    TcSymbol *func;
    TcScope scope;
    TcType *self_ty;
    uint32_t owner_idx;
    bool is_mutating;
    struct TcLaterBlock *inner;
    struct TcDeferredLocal *next;
} TcDeferredLocal;

typedef struct TcLaterBlock {
    TcScope *scope;
    uint32_t owner_idx;
    bool has_later_var;
    TcDeferredLocal *deferred;
    TcDeferredLocal **deferred_tail;
    struct TcLaterBlock *parent;
} TcLaterBlock;

static void check_param_defaults(TcContext *ctx, const Defaults *d, uint32_t owner_idx) {
    const TcFuncParamInfo *params = d->params;
    const uint32_t count = d->param_count < d->written_count ? d->param_count : d->written_count;
    TcGenParamInfo *gen_params = d->gen_params;
    const uint32_t gen_param_count = d->gen_param_count;
    bool any_def = false;
    for (uint32_t i = 0; i < count && !any_def; i++) any_def = d->written[i].default_val != NULL;
    if (!any_def) return;

    TcType *saved_self = ctx->cur_self_type;
    uint32_t saved_owner = ctx->cur_owner_idx;
    const TcInitialValue saved = ctx->initial;
    /* A member default has no self. A local function can capture the enclosing self in its defaults. */
    if (owner_idx != TC_NO_INDEX && (ctx->cur_scope == &ctx->global_scope || ctx->cur_scope == ctx->type_scope)) {
        TcType *owner_self = ctx->typedefs[owner_idx].kind == TC_NOM_PROTOCOL
            ? tc_mk_nominal(ctx, sv_empty(), sv_from_cstr("Self"), NULL, 0, owner_idx)
            : tc_build_owner_self_type(ctx, &ctx->typedefs[owner_idx], owner_idx);
        ctx->cur_self_type = tc_mk_meta(ctx, owner_self);
        ctx->initial = (TcInitialValue){.kind = TC_INITIAL_DEFAULT, .owner = owner_idx};
    } else if (owner_idx == TC_NO_INDEX) ctx->cur_self_type = NULL;
    else if (tc_without_self(ctx)) {
        /* The default has its own expression, outside the closure that created the local function.
         * It can name Self, but still has no self variable to capture. */
        ctx->initial = (TcInitialValue){.kind = TC_INITIAL_LOCAL_DEFAULT, .owner = owner_idx};
    }
    ctx->cur_owner_idx = owner_idx;
    /* `where T: P` promises as much as `<T: P>`, and `where C.Element == Int` says what a C.Element is. */
    TcBodyScope bounds;
    uint32_t bound_owner = owner_idx;
    (void)tc_enter_bounds(ctx, &bounds, ctx->cur_self_type, &bound_owner, ctx->cur_ext_where, gen_params, gen_param_count, d->where);

    for (uint32_t i = 0; i < count; i++) {
        const AstExpr *dv = d->written[i].default_val;
        if (!dv) continue;
        TcType *want = params[i].type, *fn = tc_unwrap_alias(ctx, tc_resolve(ctx, want));
        if (fn->kind == TC_TY_FUNC && tc_written_autoclosure(d->written[i].type)) want = fn->as.func.ret;
        /* f<T: P>(x: T = S()) gives T a type where the argument is left out. */
        TcSubst open = {0};
        open_params(ctx, &open, gen_params, gen_param_count, d->where);
        if (owner_idx < ctx->typedef_count) {
            const TcTypeDef *owner = &ctx->typedefs[owner_idx];
            open_params(ctx, &open, owner->gen_params, owner->gen_param_count,
                        owner->ast_decl && owner->ast_decl->kind != DECL_TYPEALIAS ? &owner->ast_decl->as.type_decl.where_clause : NULL);
        }
        want = tc_body_type(ctx, want);
        /* `x: T = .zero` takes a member that the bounds of T promise, `x: T = .cat` one of `extension P where Self == Cat`. */
        bool promised = tc_resolve(ctx, want)->kind == TC_TY_GEN_PARAM && tc_expr_starts_with_implicit_member(dv);
        bool unclear = false;
        if (open.count && !tc_fits_as_written(ctx, dv, want)) {
            TcType *fixed = tc_subst(ctx, want, &open, 0);
            if (!promised || tc_fits_as_written(ctx, dv, fixed)) {
                unclear = may_serve(ctx, dv, &params[i], d->where);
                want = fixed;
            }
        }
        const uint32_t errors = ctx->error_count;
        TcType *dt = tc_check_expr(ctx, dv, want, false);
        int32_t c = 0;
        const bool fits = tc_assignable(ctx, dt, want, &c);
        /* Callers ask which type the function for the default gives: only an answer without a doubt is one. */
        tc_record_wanted(ctx, dv, unclear || !fits || ctx->error_count != errors ? tc_mk_error(ctx) : want);
        if (!fits) {
            tc_diag_emit(ctx, TC_DIAG_ERROR, dv->loc,
                         "cannot convert default value of type '%s' to parameter type '%s'",
                         tc_ty_str(ctx, dt), tc_ty_str(ctx, params[i].type));
        }
    }

    tc_leave_bounds(ctx, &bounds);
    ctx->initial = saved;
    ctx->cur_self_type = saved_self;
    ctx->cur_owner_idx = saved_owner;
}

void tc_check_case_defaults(TcContext *ctx, const TcMemberDef *m, uint32_t owner_idx) {
    const AstDecl *d = m->ast_decl;
    for (uint32_t i = 0; i < d->as.enum_case.elem_count; ++i) {
        const AstEnumCaseElem *e = &d->as.enum_case.elems[i];
        if (!sv_eq(e->name.name, m->name)) continue;
        const Defaults all = {.written = e->assoc_params, .params = m->params, .written_count = e->assoc_count,
                              .param_count = m->param_count, .makes = true};
        check_param_defaults(ctx, &all, owner_idx);
    }
}

/* Swift 6 disallows introducing a parameter that is directly equated to
 * another parameter or a fixed type. A dependent member is a valid target,
 * and a method can still constrain a parameter of its enclosing type. */
static void check_redundant_parameters(TcContext *ctx, const AstWhereClause *where,
                                       const TcGenParamInfo *gps, uint32_t count) {
    for (uint32_t i = 0; i < where->req_count && count; ++i) {
        const AstGenericReq *r = &where->reqs[i];
        if (r->kind != REQ_SAME_TYPE || !r->lhs || !r->rhs ||
            r->lhs->kind != TYPE_NAMED || r->rhs->kind != TYPE_NAMED ||
            r->lhs->as.named.base || r->rhs->as.named.base) continue;
        for (uint32_t j = 0; j < count; ++j) {
            StrView name = gps[j].name;
            const AstType *other = sv_eq(name, r->lhs->as.named.name.name) ? r->rhs :
                                   sv_eq(name, r->rhs->as.named.name.name) ? r->lhs : NULL;
            if (!other || other->as.named.generic_arg_count) continue;
            uint32_t id;
            if (tc_lookup_active_gen(ctx, other->as.named.name.name, &id)) {
                /* An associated type with a bound of its own is active too. */
                if (id == gps[j].id || (id < ctx->gen_slot_cap && ctx->gen_slots[id].kind == TC_GEN_MEMBER_PLACE)) continue;
            } else if (tc_resolve_ast_type(ctx, other)->kind == TC_TY_GEN_PARAM) continue;
            tc_diag_emit(ctx, TC_DIAG_ERROR, other->loc,
                         "same-type requirement makes generic parameter '%.*s' redundant",
                         (int)name.len, name.ptr);
            break;
        }
    }
}

static bool consumes_value(const TcContext *ctx, const AstDecl *decl, uint32_t owner) {
    return decl->kind == DECL_FUNC && (decl->mods & MOD_CONSUMING) && owner < ctx->typedef_count &&
           tc_is_value_type_def(&ctx->typedefs[owner]);
}

void tc_check_func_body(TcContext *ctx, const AstDecl *decl, TcType *ret_ty,
                        TcFuncParamInfo *params, uint32_t param_count,
                        TcGenParamInfo *gen_params, uint32_t gen_param_count,
                        TcType *self_ty, uint32_t owner_idx, bool is_mutating, bool is_init) {
    const Defaults defaults = {decl->as.func_decl.params, params, decl->as.func_decl.param_count, params ? param_count : 0,
                               gen_params, gen_param_count, &decl->as.func_decl.where_clause, decl->kind == DECL_INIT};
    check_param_defaults(ctx, &defaults, owner_idx);
    if (!decl->as.func_decl.has_body || (ctx->opts.bodies_left_out && !decl->as.func_decl.body_count)) return;
    tc_push_scope(ctx);
    tc_note_body(ctx, decl);
    TcBodyScope bounds;
    uint32_t bound_errs = ctx->error_count, bound_diags = ctx->diags.count;
    bool saved_silent = ctx->silent, saved_spec_err = ctx->spec_had_error;
    ctx->silent = true;
    ctx->spec_had_error = false;
    self_ty = tc_enter_bounds(ctx, &bounds, self_ty, &owner_idx, ctx->cur_ext_where, gen_params, gen_param_count,
                              &decl->as.func_decl.where_clause);
    bool bounds_failed = ctx->spec_had_error || ctx->error_count != bound_errs;
    ctx->error_count = bound_errs;
    ctx->diags.count = bound_diags;
    ctx->silent = saved_silent;
    ctx->spec_had_error = saved_spec_err;
    uint32_t literals = ctx->deferred_count;
    TcType *sig_ret = decl->kind == DECL_SUBSCRIPT && ctx->words.yields ? ctx->words.yields : ret_ty;
    tc_assume_signature(ctx, params, param_count, sig_ret,
                        !ctx->opts.image || gen_param_count || decl->as.func_decl.where_clause.req_count);
    if (bounds_failed) tc_apply_body_bounds(ctx, &decl->as.func_decl.where_clause);
    /* Nested parameter and result types can contain projections too.
     * Normalize a local copy, leaving the declaration polymorphic. */
    ret_ty = tc_body_type(ctx, ret_ty);
    /* `init!` makes a value that is no Optional, and its body may fail as that of `init?`. */
    if (is_init && decl->kind == DECL_INIT && sv_eq_cstr(decl->as.func_decl.failable, "!") && ret_ty->kind != TC_TY_OPTIONAL)
        ret_ty = tc_mk_opt(ctx, ret_ty);
    TcType *saved_ret = ctx->cur_ret_type;
    uint32_t saved_owner = ctx->cur_owner_idx;
    bool saved_mut = ctx->in_mutating;
    bool saved_init = ctx->in_init;
    bool saved_throws = ctx->cur_is_throws;
    bool saved_cl = ctx->in_closure;

    TcBodyWords saved_words = ctx->words;
    /* The accessors of a subscript have said what they yield. */
    if (decl->kind != DECL_SUBSCRIPT) ctx->words = (TcBodyWords){.discards = consumes_value(ctx, decl, owner_idx)};
    else if (ctx->words.yields) ctx->words.yields = tc_body_type(ctx, ctx->words.yields);
    ctx->cur_ret_type = ret_ty;
    ctx->cur_self_type = self_ty;
    ctx->cur_owner_idx = owner_idx;
    ctx->words.local_actor = owner_idx < ctx->typedef_count && ctx->typedefs[owner_idx].kind == TC_NOM_ACTOR &&
                             !(decl->mods & (MOD_STATIC | MOD_CLASS | MOD_NONISOLATED));
    check_redundant_parameters(ctx, &decl->as.func_decl.where_clause, gen_params, gen_param_count);
    ctx->in_mutating = is_mutating || (decl->mods & MOD_CONSUMING);
    ctx->in_init = is_init;
    ctx->cur_is_throws = (decl->mods & MOD_THROWS) != 0;
    TcInitFlow saved_init_flow = tc_init_enter(ctx, decl);
    const AstAccessor *get = decl->kind == DECL_SUBSCRIPT ? tc_getter(decl, sv_empty()) : NULL;
    const AstType *thrown = get ? get->throws_type : decl->as.func_decl.throws_type;
    if (thrown) ctx->init_flow.throws_as = tc_body_type(ctx, tc_resolve_ast_type(ctx, thrown));
    ctx->in_closure = false;
    ++ctx->closure_epoch;

    for (uint32_t i = 0; i < param_count; i++) {
        if (params[i].internal_name.len > 0 && !sv_eq_cstr(params[i].internal_name, "_")) {
            TcType *vt = params[i].is_variadic ? tc_mk_array(ctx, params[i].type) : params[i].type;
            vt = tc_body_type(ctx, vt);
            TcWrapping *w = tc_param_wrapping(ctx, decl, i, vt);
            /* The function owns a consuming or sending parameter and may change it. */
            bool owned = (params[i].facts.own == TC_OWN_CONSUMING && !params[i].facts.fixed) || params[i].facts.sending;
            TcSymbol *added = tc_scope_add_var(ctx, params[i].internal_name, vt,
                                               w ? w->access == TC_INDEX_REF_SET
                                                 : params[i].is_inout || owned);
            added->param = i < decl->as.func_decl.param_count ? &decl->as.func_decl.params[i] : NULL;
            if (w) tc_scope_add_wrapping(ctx, w, params[i].internal_name, false);
        }
    }

    TcType *builder = NULL;
    if (decl->kind == DECL_FUNC) builder = tc_member_builder(ctx, decl, NULL, decl->as.func_decl.name.name);
    else if (decl->kind == DECL_SUBSCRIPT && (ret_ty->kind != TC_TY_PRIM || ret_ty->as.prim != TC_PRIM_VOID))
        builder = ctx->words.builder;
    bool runs = true;
    for (uint32_t i = 0; i < param_count; ++i)
        if (!params[i].is_variadic && tc_uninhabited(ctx, params[i].type)) runs = false;
    const void *owner = tc_body_owner(decl, builder ? get : NULL);
    check_returning_body(ctx, decl->as.func_decl.body, decl->as.func_decl.body_count, owner, builder,
                         runs && !is_init, "function", decl->loc);

    ctx->words = saved_words;
    ctx->cur_ret_type = saved_ret;
    ctx->cur_owner_idx = saved_owner;
    ctx->in_mutating = saved_mut;
    ctx->in_init = saved_init;
    ctx->cur_is_throws = saved_throws;
    ctx->init_flow = saved_init_flow;
    ctx->in_closure = saved_cl;
    tc_finish_literals(ctx, literals);
    tc_leave_bounds(ctx, &bounds);
    tc_pop_scope(ctx);
}

static void init_check_back_edge(TcContext *ctx, const TcInitPath *back, SrcLoc loc) {
    if (!back->arrived || ctx->opts.flow_elsewhere) return;
    for (TcInitSlot *p = back->slots; p; p = p->next) {
        if (!p->symbol->is_mutable && p->entry == TC_INIT_UNINITIALIZED &&
            p->exit != TC_INIT_UNINITIALIZED)
            tc_diag_emit(ctx, TC_DIAG_ERROR, loc,
                         "immutable value '%.*s' may only be initialized once",
                         (int)p->symbol->name.len, p->symbol->name.ptr);
    }
}

static TcSymbol *declare_local_func(TcContext *ctx, const AstDecl *d) {
    TcGenParamInfo *gps = NULL;
    uint32_t ng = d->as.func_decl.generics.param_count;
    if (ng > 0) {
        gps = ARENA_ALLOC_N(&ctx->arena, TcGenParamInfo, ng);
        for (uint32_t g = 0; g < ng; g++) {
            gps[g] = (TcGenParamInfo){0};
            gps[g].name = arena_copy_sv(&ctx->arena, d->as.func_decl.generics.params[g].name.name);
            gps[g].id = ctx->next_gen_id++;
            if (!d->as.func_decl.generics.params[g].is_suppressed)
                gps[g].constraint = d->as.func_decl.generics.params[g].constraint;
        }
    }
    tc_open_opaque_params(ctx, d, &gps, &ng);
    uint32_t sg = tc_push_gen_params(ctx, gps, ng);
    uint32_t np = d->as.func_decl.param_count;
    TcFuncParamInfo *ps = tc_alloc_params(ctx, np);
    for (uint32_t p = 0; p < np; p++) {
        const AstParam *ap = &d->as.func_decl.params[p];
        ps[p].label = arena_copy_sv(&ctx->arena, ap->label.len > 0 ? ap->label : ap->name.name);
        ps[p].internal_name = arena_copy_sv(&ctx->arena, ap->name.name);
        ps[p].is_inout = tc_written_inout(ap->type);
        ps[p].is_variadic = ap->is_variadic;
        ps[p].has_default = (ap->default_val != NULL);
        ps[p].type = tc_resolve_ast_type(ctx, ap->type);
        tc_note_param(ctx, &ps[p], ap);
    }
    TcType *rt = d->as.func_decl.ret_type ? tc_resolve_ast_type(ctx, d->as.func_decl.ret_type) : tc_mk_void(ctx);
    TcSymbol *local = tc_scope_add_func(ctx, ctx->cur_scope, d->as.func_decl.name.name,
                                        ps, np, rt, gps, ng, (d->mods & MOD_THROWS) != 0,
                                        (d->mods & MOD_ASYNC) != 0, false, false, false);
    local->ast_decl = d;
    tc_describe_function(ctx, local->type, d);
    tc_pop_gen_params(ctx, sg);
    return local;
}

static TcSymbol *declared_local_func(TcContext *ctx, const AstDecl *d) {
    for (TcSymbol *sym = ctx->cur_scope->syms; sym; sym = sym->next)
        if (sym->kind == TC_SYM_FUNC && sym->ast_decl == d) return sym;
    return NULL;
}

/* A block can call its functions before they are written, and two of them
 * can call each other. */
static void hoist_local_funcs(TcContext *ctx, AstStmt *const *stmts, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        const AstDecl *d = stmts[i] && stmts[i]->kind == STMT_DECL ? stmts[i]->as.decl : NULL;
        if (d && d->kind == DECL_FUNC && !declared_local_func(ctx, d)) (void)declare_local_func(ctx, d);
    }
}

/* `throw .code` names a member of the error type that is declared here. A
 * concrete type is enough; anything else is compared by the thrown value. */
static TcType *thrown_context(TcContext *ctx) {
    TcType *type = ctx->init_flow.throws_as;
    if (!type) return tc_error_existential(ctx);
    type = type ? tc_unwrap_alias(ctx, tc_resolve(ctx, type)) : NULL;
    return type && type->kind == TC_TY_NOMINAL && type->as.nominal.type_def_idx < ctx->typedef_count &&
           ctx->typedefs[type->as.nominal.type_def_idx].kind != TC_NOM_PROTOCOL ? type : NULL;
}

static void check_stmt_body(TcContext *ctx, const AstStmt *s) {
    if (!s) return;
    switch (s->kind) {
        case STMT_EXPR: {
            if (tc_check_word_stmt(ctx, s->as.expr)) break;
            TcType *et = tc_resolve(ctx, tc_check_expr(ctx, s->as.expr, NULL, false));
            tc_check_ignored(ctx, s->as.expr);
            if ((et && et->kind == TC_TY_PRIM && et->as.prim == TC_PRIM_NEVER) || expr_is_never(ctx, s->as.expr))
                ctx->init_flow.dead = true;
            break;
        }
        case STMT_DECL: {
            const AstDecl *d = s->as.decl;
            if (!d) break;
            if (d->kind == DECL_LET || d->kind == DECL_VAR) {
                tc_check_var_decl(ctx, d, false);
            } else if (d->kind == DECL_STRUCT || d->kind == DECL_CLASS || d->kind == DECL_ENUM ||
                       d->kind == DECL_ACTOR || d->kind == DECL_PROTOCOL) {
                TcLaterBlock *saved_later = ctx->later_blocks;
                ctx->later_blocks = NULL;
                tc_check_local_type(ctx, d);
                ctx->later_blocks = saved_later;
            } else if (d->kind == DECL_FUNC) {
                /* Local function */
                TcSymbol *f = declared_local_func(ctx, d);
                if (!f) f = declare_local_func(ctx, d);
                tc_check_func_body(ctx, d, f->ret_type, f->params, f->param_count, f->gen_params,
                                   f->gen_param_count, ctx->cur_self_type, ctx->cur_owner_idx,
                                   ctx->in_mutating || ctx->in_init, false);
            }
            break;
        }
        case STMT_RETURN:
            if (ctx->in_closure) ctx->closure_has_return = true;
            if (!ctx->cur_ret_type) {
                if (s->as.expr) (void)tc_check_expr(ctx, s->as.expr, NULL, false);
                break;
            }
            if (!s->as.expr) {
                TcType *rr = tc_resolve(ctx, ctx->cur_ret_type);
                if (rr->kind == TC_TY_VAR) {
                    int32_t c = 0;
                    (void)tc_unify(ctx, rr, tc_mk_void(ctx), &c);
                } else if (!(rr->kind == TC_TY_PRIM && rr->as.prim == TC_PRIM_VOID) &&
                           rr->kind != TC_TY_ERROR && !ctx->in_init) {
                    tc_diag_emit(ctx, TC_DIAG_ERROR, s->loc,
                                 "non-void function should return a value");
                }
            } else {
                TcType *rr = tc_resolve(ctx, ctx->cur_ret_type);
                /* Later results cannot say what the first `return nil` of a closure is. */
                if (ctx->in_closure && s->as.expr->kind == EXPR_NIL && rr->kind == TC_TY_VAR &&
                    ctx->tvars[rr->as.var.id].lit_kind == TC_LIT_NONE && !ctx->tvars[rr->as.var.id].open)
                    tc_diag_emit(ctx, TC_DIAG_ERROR, s->as.expr->loc, "'nil' requires a contextual type");
                TcOpaqueHole holes[16];
                uint32_t hole_count = 0;
                TcType *ret_expected = !ctx->in_closure
                    ? tc_open_return_opaque(ctx, ctx->cur_ret_type, holes, &hole_count, 16u)
                    : ctx->cur_ret_type;
                TcType *et = tc_check_expr(ctx, s->as.expr, tc_context_of_value(ctx, s->as.expr, ret_expected), false);
                if (ctx->in_closure && tc_resolve(ctx, et)->kind == TC_TY_ERROR) ctx->closure_ret_check_err = true;
                tc_record_wanted(ctx, s->as.expr, ctx->cur_ret_type);
                int32_t c = 0;
                const AstExpr *ret_inner = s->as.expr;
                while (ret_inner->kind == EXPR_UNSAFE) ret_inner = ret_inner->as.unary.inner;
                if ((ret_inner->kind == EXPR_INOUT) != ctx->words.returns_place) {
                    tc_diag_emit(ctx, TC_DIAG_ERROR, s->as.expr->loc, ctx->words.returns_place
                                     ? "returning mutable value from a mutate accessor requires explicit '&'"
                                     : "'&' may only be used to pass an argument to inout parameter");
                } else if (!tc_assignable(ctx, et, ret_expected, &c) ||
                           !tc_check_return_opaque_holes(ctx, holes, hole_count)) {
                    tc_diag_emit(ctx, TC_DIAG_ERROR, s->as.expr->loc,
                                 "cannot convert return expression of type '%s' to return type '%s'",
                                 tc_ty_str(ctx, et), tc_ty_str(ctx, ctx->cur_ret_type));
                }
            }
            break;
        case STMT_THROW:
            if (s->as.expr) {
                TcType *thrown = tc_check_expr(ctx, s->as.expr, thrown_context(ctx), false);
                /* A catch clause sees any Error here, whatever is thrown. */
                tc_note_thrown(ctx, tc_error_existential(ctx));
                thrown = tc_unwrap_alias(ctx, tc_resolve(ctx, thrown));
                if (thrown->kind == TC_TY_PRIM && !tc_check_type_conforms(ctx, thrown, sv_from_cstr("Error"), 0))
                    tc_diag_emit(ctx, TC_DIAG_ERROR, s->as.expr->loc,
                                 "thrown expression type '%s' does not conform to 'Error'", tc_ty_str(ctx, thrown));
            }
            tc_init_join(ctx, ctx->init_flow.throws);
            break;
        case STMT_BREAK:
        case STMT_CONTINUE: {
            bool loop = s->kind == STMT_CONTINUE;
            TcInitPath *path = loop ? ctx->init_flow.continues : ctx->init_flow.breaks;
            StrView name = s->as.label.name;
            if (name.len) {
                TcInitLabel *label = ctx->init_flow.labels;
                while (label && !sv_eq(name, label->name)) label = label->outer;
                path = !label ? NULL : loop ? label->continues : &label->exits;
                if (!path)
                    tc_diag_emit(ctx, TC_DIAG_ERROR, s->loc,
                                 "invalid target '%.*s' for '%s'", (int)name.len, name.ptr,
                                 loop ? "continue" : "break");
            }
            tc_init_join(ctx, path);
            ctx->init_flow.dead = true;
            break;
        }
        case STMT_FALLTHROUGH:
            tc_init_join(ctx, ctx->init_flow.fallthrough);
            ctx->init_flow.dead = true;
            break;
        case STMT_IF: {
            TcInitPath arms = tc_init_fork(ctx);
            tc_push_scope(ctx);
            tc_check_conditions(ctx, s->as.if_stmt.conds, s->as.if_stmt.cond_count);
            const uint32_t otherwise = ctx->cur_scope->otherwise;
            const AstExpr *cond = s->as.if_stmt.cond_count == 1 &&
                                  s->as.if_stmt.conds[0].kind == COND_EXPR
                                ? s->as.if_stmt.conds[0].expr : NULL;
            bool literal = cond && cond->kind == EXPR_BOOL;
            if (literal && !cond->as.bool_val) ctx->init_flow.dead = true;
            tc_check_stmts(ctx, s->as.if_stmt.then_body, s->as.if_stmt.then_count);
            tc_pop_scope(ctx);
            tc_init_join(ctx, &arms);
            tc_init_restore(ctx, &arms);
            if (literal && cond->as.bool_val) ctx->init_flow.dead = true;
            tc_push_scope(ctx);
            ctx->cur_scope->system = otherwise;
            if (s->as.if_stmt.else_if) tc_check_stmt(ctx, s->as.if_stmt.else_if);
            else tc_check_stmts(ctx, s->as.if_stmt.else_body, s->as.if_stmt.else_count);
            tc_pop_scope(ctx);
            tc_init_join(ctx, &arms);
            tc_init_commit(ctx, &arms);
            break;
        }
        case STMT_GUARD: {
            /* Bindings exist only on the successful guard path. */
            TcSymbol *before = ctx->cur_scope->syms;
            const uint32_t system = ctx->cur_scope->system;
            tc_check_conditions(ctx, s->as.if_stmt.conds, s->as.if_stmt.cond_count);
            TcSymbol *success = ctx->cur_scope->syms;
            for (TcSymbol *v = success; v && v != before; v = v->next) v->is_guard = true;
            const uint32_t promised = ctx->cur_scope->system, otherwise = ctx->cur_scope->otherwise;
            ctx->cur_scope->syms = before;
            ctx->cur_scope->system = system;
            ctx->cur_scope->otherwise = 0;
            TcInitPath normal = tc_init_fork(ctx);
            tc_push_scope(ctx);
            ctx->cur_scope->system = otherwise;
            tc_check_stmts(ctx, s->as.if_stmt.else_body, s->as.if_stmt.else_count);
            tc_pop_scope(ctx);
            /* The names of a guard of the script itself are globals, which exist in any case. */
            if (!ctx->init_flow.dead && ctx->cur_scope->parent &&
                !tc_stmts_definitely_return(ctx, s->as.if_stmt.else_body, s->as.if_stmt.else_count))
                tc_diag_emit(ctx, TC_DIAG_ERROR, s->loc, "'guard' body must not fall through");
            ctx->cur_scope->syms = success;
            ctx->cur_scope->system = promised;
            tc_init_restore(ctx, &normal);
            break;
        }
        case STMT_WHILE:
            tc_push_scope(ctx);
            tc_check_conditions(ctx, s->as.while_stmt.conds, s->as.while_stmt.cond_count);
            tc_check_stmts(ctx, s->as.while_stmt.body, s->as.while_stmt.body_count);
            tc_pop_scope(ctx);
            break;
        case STMT_REPEAT_WHILE:
            tc_push_scope(ctx);
            tc_check_stmts(ctx, s->as.repeat_while.body, s->as.repeat_while.body_count);
            /* The condition does not see the names of the body. */
            tc_pop_scope(ctx);
            tc_push_scope(ctx);
            tc_init_join(ctx, ctx->init_flow.continues);
            tc_init_commit(ctx, ctx->init_flow.continues);
            if (s->as.repeat_while.cond) {
                TcType *ct = tc_check_expr(ctx, s->as.repeat_while.cond, tc_mk_bool(ctx), false);
                int32_t c = 0;
                if (!tc_assignable(ctx, ct, tc_mk_bool(ctx), &c)) {
                    tc_diag_emit(ctx, TC_DIAG_ERROR, s->as.repeat_while.cond->loc,
                                 "cannot convert value of type '%s' to 'Bool'", tc_ty_str(ctx, ct));
                }
            }
            tc_pop_scope(ctx);
            break;
        case STMT_FOR_IN: {
            uint32_t literals = ctx->deferred_count;
            TcType *annot = s->as.for_in.type ? tc_resolve_open_type(ctx, s->as.for_in.type) : NULL;
            /* `for x: T in [...]` gives the elements of the literal their type. */
            TcType *listed = annot && s->as.for_in.sequence->kind == EXPR_ARRAY
                ? tc_mk_array(ctx, annot) : NULL;
            TcType *seq = tc_check_expr(ctx, s->as.for_in.sequence, listed, false);
            bool async = s->as.for_in.is_await;
            TcType *elem = async ? tc_async_iteration_element(ctx, seq) : tc_iteration_element(ctx, seq);
            /* The loop's own type is final before its body is looked at. */
            if (elem && annot) {
                int32_t ignored = 0;
                (void)tc_assignable(ctx, elem, annot, &ignored);
            }
            tc_finish_literals(ctx, literals);
            TcType *failure = NULL;
            if (s->as.for_in.is_try && (!async || tc_failure(ctx, seq, &failure) != TC_EFFECT_NO)) tc_note_thrown(ctx, failure);
            TcType *walked = tc_resolve(ctx, seq);
            if (!elem && walked->kind == TC_TY_VAR && ctx->tvars[walked->as.var.id].lit_kind == TC_LIT_NONE)
                elem = tc_mk_unknown(ctx); /* nothing said what the sequence is */
            if (!elem) {
                tc_diag_emit(ctx, TC_DIAG_ERROR, s->as.for_in.sequence->loc,
                             "type '%s' does not conform to protocol '%s'", tc_ty_str(ctx, seq),
                             async ? "AsyncSequence" : "Sequence");
                elem = tc_mk_error(ctx);
            }
            tc_record_for_in(ctx, s->as.for_in.pattern, seq, elem);
            if (annot) elem = annot; /* `for x: T in` */
            tc_push_scope(ctx);
            uint32_t errors = ctx->error_count;
            if (!s->as.for_in.is_case) tc_check_iteration_pattern(ctx, s->as.for_in.pattern, elem);
            if (ctx->error_count != errors) elem = tc_mk_error(ctx);
            tc_bind_pattern(ctx, s->as.for_in.pattern, elem, false, s->as.for_in.is_case);
            if (s->as.for_in.where_expr) {
                TcType *wt = tc_check_expr(ctx, s->as.for_in.where_expr, tc_mk_bool(ctx), false);
                int32_t c = 0;
                if (!tc_assignable(ctx, wt, tc_mk_bool(ctx), &c)) {
                    tc_diag_emit(ctx, TC_DIAG_ERROR, s->as.for_in.where_expr->loc,
                                 "cannot convert where clause of type '%s' to 'Bool'", tc_ty_str(ctx, wt));
                }
            }
            tc_check_stmts(ctx, s->as.for_in.body, s->as.for_in.body_count);
            tc_pop_scope(ctx);
            break;
        }
        case STMT_SWITCH: {
            /* The subject has its type before any pattern is looked at. */
            uint32_t literals = ctx->deferred_count;
            TcType *subj = tc_check_expr(ctx, s->as.switch_stmt.subject, NULL, false);
            if (ctx->opts.image) tc_image_settle_literals(ctx, subj);
            else tc_finish_literals(ctx, literals);
            TcInitPath exits = tc_init_fork(ctx);
            bool unmatched = tc_init_switch_unmatched(ctx, s, subj);
            uint32_t errors = ctx->error_count;
            if (unmatched) tc_init_join(ctx, &exits);
            TcInitPath *outer_breaks = ctx->init_flow.breaks;
            TcInitPath *outer_next = ctx->init_flow.fallthrough;
            TcInitPath next = {0};
            ctx->init_flow.breaks = &exits;
            for (uint32_t i = 0; i < s->as.switch_stmt.case_count; i++) {
                const AstSwitchCase *sc = &s->as.switch_stmt.cases[i];
                tc_init_restore(ctx, &exits);
                if (next.arrived) {
                    tc_init_join(ctx, &next);
                    tc_init_commit(ctx, &next);
                }
                next = tc_init_fork(ctx);
                ctx->init_flow.fallthrough = &next;
                tc_push_scope(ctx);
                for (uint32_t p = 0; p < sc->pattern_count; p++) {
                    tc_bind_pattern(ctx, sc->patterns[p], subj, false, true);
                    if (sc->where_clauses && sc->where_clauses[p]) {
                        (void)tc_check_expr(ctx, sc->where_clauses[p], tc_mk_bool(ctx), false);
                    }
                }
                tc_fix_names(ctx);
                tc_check_stmts(ctx, sc->stmts, sc->stmt_count);
                tc_pop_scope(ctx);
                tc_init_join(ctx, &exits);
            }
            ctx->init_flow.breaks = outer_breaks;
            ctx->init_flow.fallthrough = outer_next;
            tc_init_commit(ctx, &exits);
            if (unmatched && ctx->error_count == errors && !ctx->opts.flow_elsewhere)
                tc_diag_emit(ctx, TC_DIAG_ERROR, s->loc, "switch must be exhaustive");
            break;
        }
        case STMT_DEFER: {
            TcInitFlow saved = tc_init_enter(ctx, s);
            TcBodyWords words = ctx->words;
            ctx->words = (TcBodyWords){0};
            tc_push_scope(ctx);
            tc_check_stmts(ctx, s->as.block.body, s->as.block.body_count);
            tc_pop_scope(ctx);
            ctx->words = words;
            ctx->init_flow = saved;
            break;
        }
        case STMT_DO: {
            TcInitPath exits = tc_init_fork(ctx);
            TcInitPath errors = tc_init_fork(ctx);
            TcInitPath *outer = ctx->init_flow.throws;
            if (s->as.do_stmt.catch_count) ctx->init_flow.throws = &errors;
            TcThrown thrown = {0}, *enclosing = ctx->init_flow.thrown;
            if (s->as.do_stmt.catch_count) ctx->init_flow.thrown = &thrown;
            TcType *throws_as = ctx->init_flow.throws_as;
            if (s->as.do_stmt.throws_type)
                ctx->init_flow.throws_as = tc_resolve_ast_type(ctx, s->as.do_stmt.throws_type);
            else if (s->as.do_stmt.catch_count) ctx->init_flow.throws_as = NULL;
            tc_push_scope(ctx);
            tc_check_stmts(ctx, s->as.do_stmt.body, s->as.do_stmt.body_count);
            tc_pop_scope(ctx);
            tc_init_join(ctx, &exits);
            ctx->init_flow.throws = outer;
            ctx->init_flow.thrown = enclosing;
            ctx->init_flow.throws_as = throws_as;
            for (uint32_t i = 0; i < s->as.do_stmt.catch_count; i++) {
                if (errors.arrived) tc_init_commit(ctx, &errors);
                else tc_init_restore(ctx, &errors);
                tc_push_scope(ctx);
                const AstCatchClause *clause = &s->as.do_stmt.catches[i];
                TcType *caught = tc_caught_error_type(ctx, s, &thrown);
                if (!clause->pattern_count)
                    tc_scope_add_var(ctx, sv_from_cstr("error"), caught, false);
                for (uint32_t p = 0; p < clause->pattern_count; ++p) {
                    /* `catch where error is E`: without a pattern the name is there too. */
                    if (!clause->patterns[p]) tc_scope_add_var(ctx, sv_from_cstr("error"), caught, false);
                    tc_bind_pattern(ctx, clause->patterns[p], caught, false, true);
                    if (clause->where_clauses && clause->where_clauses[p])
                        (void)tc_check_expr(ctx, clause->where_clauses[p], tc_mk_bool(ctx), false);
                }
                tc_fix_names(ctx);
                tc_check_stmts(ctx, s->as.do_stmt.catches[i].body, s->as.do_stmt.catches[i].body_count);
                tc_pop_scope(ctx);
                tc_init_join(ctx, &exits);
            }
            if (enclosing && thrown.count && !ctx->silent) {
                TcType *left = tc_caught_error_type(ctx, s, &thrown);
                if (!tc_catches_everything(s)) tc_note_thrown(ctx, thrown.unknown ? NULL : left);
            }
            tc_init_commit(ctx, &exits);
            break;
        }
        case STMT_LABELED: {
            /* A label can also name an if, switch or do. Its breaks join
             * normal completion without changing unlabelled jump targets. */
            TcInitLabel label = {ctx->init_flow.labels, s->as.labeled.stmt,
                                 s->as.labeled.label.name, tc_init_fork(ctx), NULL};
            /* A labelled continue can also restart a do block. */
            TcInitPath restart = {0};
            if (label.statement && label.statement->kind == STMT_DO) {
                restart = tc_init_fork(ctx);
                label.continues = &restart;
            }
            ctx->init_flow.labels = &label;
            tc_check_stmt(ctx, label.statement);
            init_check_back_edge(ctx, &restart, s->loc);
            ctx->init_flow.labels = label.outer;
            tc_init_join(ctx, &label.exits);
            tc_init_commit(ctx, &label.exits);
            break;
        }
        default:
            break;
    }
}

void tc_check_stmt(TcContext *ctx, const AstStmt *s) {
    if (!s) return;
    if (s->kind != STMT_WHILE && s->kind != STMT_REPEAT_WHILE && s->kind != STMT_FOR_IN) {
        check_stmt_body(ctx, s);
        if (ctx->left_rule_count) tc_check_left_rules(ctx, false);
        if (s->kind == STMT_RETURN || s->kind == STMT_THROW) ctx->init_flow.dead = true;
        return;
    }

    /* A loop has both exit edges and back edges. A let initialized on
     * a back edge could be written again, even if the loop can be skipped. */
    bool repeat = s->kind == STMT_REPEAT_WHILE;
    const AstExpr *cond = repeat ? s->as.repeat_while.cond : NULL;
    if (s->kind == STMT_WHILE && s->as.while_stmt.cond_count == 1 &&
        s->as.while_stmt.conds[0].kind == COND_EXPR)
        cond = s->as.while_stmt.conds[0].expr;
    bool constant = cond && cond->kind == EXPR_BOOL;
    bool may_stop = !constant || !cond->as.bool_val;
    bool may_repeat = !constant || cond->as.bool_val;
    TcInitPath exits = tc_init_fork(ctx), back = tc_init_fork(ctx);
    TcInitPath *outer_breaks = ctx->init_flow.breaks;
    TcInitPath *outer_continues = ctx->init_flow.continues;
    ctx->init_flow.breaks = &exits;
    ctx->init_flow.continues = &back;
    TcInitLabel *label = ctx->init_flow.labels;
    if (label && label->statement == s) label->continues = &back;
    if (!repeat && may_stop) tc_init_join(ctx, &exits);
    if (!repeat && !may_repeat) ctx->init_flow.dead = true;
    check_stmt_body(ctx, s);
    tc_init_join(ctx, &back);
    tc_init_commit(ctx, &back);
    if (may_repeat) init_check_back_edge(ctx, &back, s->loc);
    if (may_stop) tc_init_join(ctx, &exits);
    ctx->init_flow.breaks = outer_breaks;
    ctx->init_flow.continues = outer_continues;
    if (label && label->statement == s) label->continues = NULL;
    tc_init_commit(ctx, &exits);
}

/* A local function (body and defaults) can see ordinary `let`/`var` bindings declared later in its enclosing
 * block(s), before falling back to type members or globals. Locals already in scope at its declaration (including
 * prior guards, parameters, outer locals, and `self`) keep their meaning; later `guard` bindings are never visible. */
static void check_deferred_local(TcContext *ctx, TcLaterBlock *outer, TcDeferredLocal *item) {
    TcScope *saved = ctx->cur_scope;
    TcScope *end = &item->scope;
    while (end->parent && !end->parent->is_later &&
           end->parent != ctx->type_scope && end->parent != &ctx->global_scope) {
        TcScope *next = ARENA_ALLOC(&ctx->arena, TcScope);
        *next = *end->parent;
        end = end->parent = next;
    }
    TcScope *tail = end->parent;
    /* Keep implicit `self` ahead of later bindings so a later `let self = ...` cannot shadow it. */
    if (item->self_ty && !tc_without_self(ctx)) {
        TcScope *self_stop = ARENA_ALLOC(&ctx->arena, TcScope);
        *self_stop = (TcScope){0};
        ctx->cur_scope = self_stop;
        tc_scope_add_var(ctx, sv_from_cstr("self"), NULL, false);
        end = end->parent = self_stop;
    }
    /* Splice ordinary later bindings from enclosing blocks, innermost block first. */
    for (TcLaterBlock *b = item->inner; b; b = b->parent) {
        if (b->scope && b->scope->syms) {
            TcScope *later = ARENA_ALLOC(&ctx->arena, TcScope);
            *later = *b->scope;
            later->is_later = true;
            later->parent = NULL;
            end = end->parent = later;
        }
        if (b == outer) break;
    }
    end->parent = tail;
    ctx->cur_scope = &item->scope;
    tc_check_func_body(ctx, item->decl, item->func->ret_type, item->func->params, item->func->param_count,
                       item->func->gen_params, item->func->gen_param_count, item->self_ty, item->owner_idx,
                       item->is_mutating, false);
    ctx->cur_scope = saved;
}

void tc_check_stmts(TcContext *ctx, AstStmt *const *stmts, uint32_t count) {
    if (ctx->building && tc_build_arm(ctx, stmts, count)) return;
    TcSymbol *outer = ctx->init_flow.active;
    /* The types of a body can refer to each other in any order. */
    bool types = false, has_var = false;
    uint32_t last_var = 0;
    for (uint32_t i = 0; i < count; i++) {
        const AstStmt *s = stmts[i];
        const AstDecl *d = s && s->kind == STMT_DECL ? s->as.decl : NULL;
        if (d && (d->kind == DECL_VAR || d->kind == DECL_LET)) {
            has_var = true;
            last_var = i;
        } else if (d && d->kind != DECL_FUNC) {
            tc_hoist_local_type(ctx, d);
            types = true;
        }
    }
    if (types) tc_hoist_local_members(ctx, stmts, count);
    hoist_local_funcs(ctx, stmts, count);

    TcLaterBlock *blk = ARENA_ALLOC(&ctx->arena, TcLaterBlock);
    *blk = (TcLaterBlock){
        .scope = ctx->cur_scope,
        .owner_idx = ctx->cur_owner_idx,
        .has_later_var = has_var && ctx->cur_scope->parent != NULL,
        .deferred = NULL,
        .deferred_tail = &blk->deferred,
        .parent = ctx->later_blocks,
    };
    ctx->later_blocks = blk;

    for (uint32_t i = 0; i < count; i++) {
        blk->has_later_var = has_var && ctx->cur_scope->parent != NULL && i < last_var;
        const AstDecl *d = stmts[i] && stmts[i]->kind == STMT_DECL ? stmts[i]->as.decl : NULL;
        if (!ctx->silent && d && d->kind == DECL_FUNC && ctx->cur_scope->parent) {
            TcLaterBlock *wait = NULL;
            for (TcLaterBlock *b = blk; b && b->owner_idx == ctx->cur_owner_idx; b = b->parent) {
                if (b->has_later_var) wait = b;
            }
            if (wait) {
                TcSymbol *f = declared_local_func(ctx, d);
                if (!f) f = declare_local_func(ctx, d);
                TcDeferredLocal *item = ARENA_ALLOC(&ctx->arena, TcDeferredLocal);
                *item = (TcDeferredLocal){
                    .decl = d,
                    .func = f,
                    .scope = *ctx->cur_scope,
                    .self_ty = ctx->cur_self_type,
                    .owner_idx = ctx->cur_owner_idx,
                    .is_mutating = ctx->in_mutating || ctx->in_init,
                    .inner = blk,
                    .next = NULL,
                };
                *wait->deferred_tail = item;
                wait->deferred_tail = &item->next;
                continue;
            }
        }
        tc_check_stmt(ctx, stmts[i]);
    }
    blk->has_later_var = false;
    for (TcDeferredLocal *p = blk->deferred; p; p = p->next) check_deferred_local(ctx, blk, p);
    ctx->later_blocks = blk->parent;
    ctx->init_flow.active = outer;
}
