#define _POSIX_C_SOURCE 200809L

#include "typecheck_internal.h"
#include "typecheck_image.h"

/* Closures. */

static void scan_shorthand_stmt(const AstStmt *s, int32_t *max_idx, bool *found);
static void scan_shorthand_expr(const AstExpr *e, int32_t *max_idx, bool *found);

static void scan_shorthand_stmts(AstStmt *const *stmts, uint32_t count, int32_t *max_idx, bool *found) {
    for (uint32_t i = 0; i < count; i++) scan_shorthand_stmt(stmts[i], max_idx, found);
}

/* `case $1` compares with it. */
static void scan_shorthand_pattern(const AstPattern *p, int32_t *max_idx, bool *found) {
    if (!p) return;
    switch (p->kind) {
        case PAT_VALUE_BINDING: scan_shorthand_pattern(p->as.binding.inner, max_idx, found); break;
        case PAT_TUPLE:
            for (uint32_t i = 0; i < p->as.tuple.elem_count; ++i)
                scan_shorthand_pattern(p->as.tuple.elems[i].pat, max_idx, found);
            break;
        case PAT_ENUM_CASE: scan_shorthand_pattern(p->as.enum_case.sub_pat, max_idx, found); break;
        case PAT_OPTIONAL: scan_shorthand_pattern(p->as.optional.inner, max_idx, found); break;
        case PAT_IS: scan_shorthand_pattern(p->as.is_pat.sub, max_idx, found); break;
        case PAT_EXPR: scan_shorthand_expr(p->as.expr_pat.expr, max_idx, found); break;
        default: break;
    }
}

static void scan_shorthand_conds(const AstCondition *conds, uint32_t count, int32_t *max_idx, bool *found) {
    for (uint32_t i = 0; i < count; ++i) {
        scan_shorthand_pattern(conds[i].pattern, max_idx, found);
        scan_shorthand_expr(conds[i].expr, max_idx, found);
    }
}

static void scan_shorthand_stmt(const AstStmt *s, int32_t *max_idx, bool *found) {
    if (!s) return;
    switch (s->kind) {
        case STMT_EXPR:
        case STMT_RETURN:
        case STMT_THROW:
            scan_shorthand_expr(s->as.expr, max_idx, found);
            break;
        case STMT_DECL:
            if (s->as.decl && (s->as.decl->kind == DECL_LET || s->as.decl->kind == DECL_VAR)) {
                for (uint32_t i = 0; i < s->as.decl->as.var_decl.binding_count; i++) {
                    scan_shorthand_expr(s->as.decl->as.var_decl.bindings[i].init, max_idx, found);
                }
            }
            break;
        case STMT_IF:
        case STMT_GUARD:
            scan_shorthand_conds(s->as.if_stmt.conds, s->as.if_stmt.cond_count, max_idx, found);
            scan_shorthand_stmts(s->as.if_stmt.then_body, s->as.if_stmt.then_count, max_idx, found);
            scan_shorthand_stmt(s->as.if_stmt.else_if, max_idx, found);
            scan_shorthand_stmts(s->as.if_stmt.else_body, s->as.if_stmt.else_count, max_idx, found);
            break;
        case STMT_WHILE:
            scan_shorthand_conds(s->as.while_stmt.conds, s->as.while_stmt.cond_count, max_idx, found);
            scan_shorthand_stmts(s->as.while_stmt.body, s->as.while_stmt.body_count, max_idx, found);
            break;
        case STMT_REPEAT_WHILE:
            scan_shorthand_stmts(s->as.repeat_while.body, s->as.repeat_while.body_count, max_idx, found);
            scan_shorthand_expr(s->as.repeat_while.cond, max_idx, found);
            break;
        case STMT_FOR_IN:
            scan_shorthand_pattern(s->as.for_in.pattern, max_idx, found);
            scan_shorthand_expr(s->as.for_in.sequence, max_idx, found);
            scan_shorthand_expr(s->as.for_in.where_expr, max_idx, found);
            scan_shorthand_stmts(s->as.for_in.body, s->as.for_in.body_count, max_idx, found);
            break;
        case STMT_SWITCH:
            scan_shorthand_expr(s->as.switch_stmt.subject, max_idx, found);
            for (uint32_t i = 0; i < s->as.switch_stmt.case_count; i++) {
                const AstSwitchCase *sc = &s->as.switch_stmt.cases[i];
                for (uint32_t j = 0; j < sc->pattern_count; ++j) scan_shorthand_pattern(sc->patterns[j], max_idx, found);
                for (uint32_t j = 0; sc->where_clauses && j < sc->pattern_count; ++j)
                    scan_shorthand_expr(sc->where_clauses[j], max_idx, found);
                scan_shorthand_stmts(sc->stmts, sc->stmt_count, max_idx, found);
            }
            break;
        case STMT_DEFER:
            scan_shorthand_stmts(s->as.block.body, s->as.block.body_count, max_idx, found);
            break;
        case STMT_DO:
            scan_shorthand_stmts(s->as.do_stmt.body, s->as.do_stmt.body_count, max_idx, found);
            for (uint32_t i = 0; i < s->as.do_stmt.catch_count; ++i) {
                const AstCatchClause *cc = &s->as.do_stmt.catches[i];
                for (uint32_t j = 0; j < cc->pattern_count; ++j) scan_shorthand_pattern(cc->patterns[j], max_idx, found);
                for (uint32_t j = 0; cc->where_clauses && j < cc->pattern_count; ++j)
                    scan_shorthand_expr(cc->where_clauses[j], max_idx, found);
                scan_shorthand_stmts(cc->body, cc->body_count, max_idx, found);
            }
            break;
        case STMT_LABELED:
            scan_shorthand_stmt(s->as.labeled.stmt, max_idx, found);
            break;
        case STMT_IF_CONFIG:
            for (uint32_t i = 0; i < s->as.if_config.clause_count; ++i) {
                const AstIfConfigClause *cl = &s->as.if_config.clauses[i];
                scan_shorthand_stmts(cl->stmts, cl->stmt_count, max_idx, found);
            }
            break;
        default:
            break;
    }
}

static void scan_shorthand_expr(const AstExpr *e, int32_t *max_idx, bool *found) {
    if (!e) return;
    switch (e->kind) {
        case EXPR_CLOSURE:
            /* A nested closure has its own parameters, but captures are
             * initialized in the enclosing scope. */
            for (uint32_t i = 0; i < e->as.closure.capture_count; ++i)
                scan_shorthand_expr(e->as.closure.captures[i].init, max_idx, found);
            break;
        case EXPR_IDENT: {
            StrView n = e->as.ident.name;
            if (n.len >= 2 && n.ptr[0] == '$' && isdigit((unsigned char)n.ptr[1])) {
                bool all_digits = true;
                int32_t val = 0;
                for (uint32_t i = 1; i < n.len; i++) {
                    if (!isdigit((unsigned char)n.ptr[i])) { all_digits = false; break; }
                    int digit = n.ptr[i] - '0';
                    if (val > (INT32_MAX - 1 - digit) / 10)
                        val = INT32_MAX - 1;
                    else
                        val = val * 10 + digit;
                }
                if (all_digits) {
                    *found = true;
                    if (val > *max_idx) *max_idx = val;
                }
            }
            break;
        }
        case EXPR_MEMBER:
            scan_shorthand_expr(e->as.member.base, max_idx, found);
            break;
        case EXPR_SPECIALIZE:
            scan_shorthand_expr(e->as.specialize.base, max_idx, found);
            break;
        case EXPR_OPTIONAL_CHAIN:
        case EXPR_FORCE_UNWRAP:
        case EXPR_AWAIT:
        case EXPR_UNSAFE:
        case EXPR_CONSUME:
        case EXPR_COPY:
        case EXPR_EACH:
        case EXPR_REPEAT:
        case EXPR_INOUT:
            scan_shorthand_expr(e->as.unary.inner, max_idx, found);
            break;
        case EXPR_TRY:
            scan_shorthand_expr(e->as.try_expr.expr, max_idx, found);
            break;
        case EXPR_CAST:
            scan_shorthand_expr(e->as.cast.expr, max_idx, found);
            break;
        case EXPR_CALL:
        case EXPR_SUBSCRIPT:
            scan_shorthand_expr(e->as.call.callee, max_idx, found);
            for (uint32_t i = 0; i < e->as.call.arg_count; i++) {
                scan_shorthand_expr(e->as.call.args[i].value, max_idx, found);
            }
            for (uint32_t i = 0; i < e->as.call.trailer_count; i++) {
                scan_shorthand_expr(e->as.call.trailers[i].closure, max_idx, found);
            }
            break;
        case EXPR_PREFIX:
        case EXPR_POSTFIX:
        case EXPR_BINARY:
        case EXPR_ASSIGN:
            scan_shorthand_expr(e->as.op_expr.lhs, max_idx, found);
            scan_shorthand_expr(e->as.op_expr.rhs, max_idx, found);
            break;
        case EXPR_TERNARY:
            scan_shorthand_expr(e->as.ternary.cond, max_idx, found);
            scan_shorthand_expr(e->as.ternary.then_expr, max_idx, found);
            scan_shorthand_expr(e->as.ternary.else_expr, max_idx, found);
            break;
        case EXPR_ARRAY:
            for (uint32_t i = 0; i < e->as.array.elem_count; i++) {
                scan_shorthand_expr(e->as.array.elems[i], max_idx, found);
            }
            break;
        case EXPR_TUPLE:
            for (uint32_t i = 0; i < e->as.tuple.elem_count; i++) {
                scan_shorthand_expr(e->as.tuple.elems[i].value, max_idx, found);
            }
            break;
        case EXPR_DICT:
            for (uint32_t i = 0; i < e->as.dict.elem_count; i++) {
                scan_shorthand_expr(e->as.dict.elems[i].key, max_idx, found);
                scan_shorthand_expr(e->as.dict.elems[i].value, max_idx, found);
            }
            break;
        case EXPR_KEYPATH:
            for (uint32_t i = 0; i < e->as.keypath.comp_count; ++i) {
                const AstKeyPathComp *part = &e->as.keypath.comps[i];
                for (uint32_t j = 0; j < part->arg_count; ++j) scan_shorthand_expr(part->args[j].value, max_idx, found);
            }
            break;
        case EXPR_STRING_INTERP:
            for (uint32_t i = 0; i < e->as.interp.part_count; i++) {
                scan_shorthand_expr(e->as.interp.parts[i], max_idx, found);
            }
            break;
        case EXPR_POUND_EXPR:
            for (uint32_t i = 0; i < e->as.pound.arg_count; ++i)
                scan_shorthand_expr(e->as.pound.args[i].value, max_idx, found);
            for (uint32_t i = 0; i < e->as.pound.trailer_count; ++i)
                scan_shorthand_expr(e->as.pound.trailers[i].closure, max_idx, found);
            if (e->as.pound.expansion) scan_shorthand_expr(e->as.pound.expansion, max_idx, found);
            break;
        case EXPR_IF:
        case EXPR_SWITCH:
        case EXPR_DO:
            scan_shorthand_stmt(e->as.stmt_expr.stmt, max_idx, found);
            break;
        default:
            break;
    }
}

/* Whether only the place where a closure stands says what its parameters are. */
bool tc_closure_lacks_types(const AstExpr *closure) {
    for (uint32_t i = 0; i < closure->as.closure.param_count; ++i)
        if (!closure->as.closure.params[i].type) return true;
    int32_t last = -1;
    bool shorthand = false;
    if (!closure->as.closure.param_count)
        scan_shorthand_stmts(closure->as.closure.body, closure->as.closure.body_count, &last, &shorthand);
    return shorthand;
}

/* `[x]` can also name a property of self, a wrapper's `_x` or `$x`, or a
 * declaration of a module that could not be read. */
static TcType *implicit_capture(TcContext *ctx, StrView name) {
    TcMemberDef ms[4];
    uint32_t n = ctx->cur_self_type && ctx->cur_owner_idx != TC_NO_INDEX
        ? tc_collect_members_rec(ctx, ctx->cur_owner_idx, name, ctx->cur_self_type->kind == TC_TY_METATYPE,
                                 true, ms, 4, 0) : 0;
    for (uint32_t i = 0; i < n; ++i)
        if (ms[i].kind == TC_MEM_VAR || ms[i].kind == TC_MEM_LET) return ms[i].type;
    if (name.len > 1 && (name.ptr[0] == '$' || name.ptr[0] == '_')) {
        TcSymbol *wrapped = tc_lookup_var_only(ctx, sv_make(name.ptr + 1, name.len - 1));
        if (wrapped && wrapped->is_wrapped) return tc_mk_unknown(ctx);
    }
    return n || tc_name_may_be_imported(ctx, name) ? tc_mk_unknown(ctx) : NULL;
}

/* Capture initializers belong to the enclosing scope. In particular, an
 * initializer mentioning $0 must see the outer closure's first parameter. */
static void push_closure_scope(TcContext *ctx, const AstExpr *expr) {
    uint32_t count = expr->as.closure.capture_count;
    TcType **types = count ? ARENA_ALLOC_N(&ctx->arena, TcType *, count) : NULL;
    for (uint32_t i = 0; i < count; ++i) {
        const AstCaptureItem *ci = &expr->as.closure.captures[i];
        TcType *ty = NULL;
        if (ci->init) {
            ty = tc_check_expr(ctx, ci->init, NULL, false);
        } else if (sv_eq_cstr(ci->name.name, "self")) {
            TcSymbol *local = tc_lookup_var_only(ctx, ci->name.name);
            if (local && local->type) {
                tc_init_read(ctx, local, expr->loc);
                ty = local->type;
            } else if (tc_without_self(ctx)) {
                tc_diag_emit(ctx, TC_DIAG_ERROR, ci->name.loc, "cannot find 'self' in scope");
                ty = tc_mk_error(ctx);
            } else ty = ctx->cur_self_type;
        } else {
            TcSymbol *sym = tc_lookup_var_only(ctx, ci->name.name);
            if (sym) tc_init_read(ctx, sym, expr->loc);
            if (sym) ty = sym->type;
        }
        if (!ty && !ci->init) {
            TcSymbol *functions[2];
            uint32_t n = tc_lookup_funcs(ctx, ci->name.name, functions, 2);
            if (n == 1) ty = functions[0]->type;
            else if (!n) ty = implicit_capture(ctx, ci->name.name);
            if (!n && !ty) {
                tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc, "cannot find capture '%.*s' in scope",
                             (int)ci->name.name.len, ci->name.name.ptr);
                ty = tc_mk_error(ctx);
            }
        }
        for (uint32_t j = 0; j < i; ++j) {
            if (sv_eq(expr->as.closure.captures[j].name.name, ci->name.name)) {
                tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc, "duplicate capture of '%.*s'",
                             (int)ci->name.name.len, ci->name.name.ptr);
                break;
            }
        }
        types[i] = ty && (ci->mods & MOD_WEAK) ? tc_flatten_opt(ctx, ty) : ty;
        tc_check_reference_ownership(ctx, ci->mods, NULL, types[i], expr->loc);
    }
    tc_push_scope(ctx);
    for (uint32_t i = 0; i < count; ++i) {
        if (!types[i]) continue;
        /* A weak capture is a variable, because it can become nil. */
        TcSymbol *captured = tc_scope_add_var(ctx, expr->as.closure.captures[i].name.name, types[i],
                                              (expr->as.closure.captures[i].mods & MOD_WEAK) != 0);
        captured->home = expr;
        captured->fixed = TC_FIXED_CAPTURE;
    }
}

static AstStmt *implicit_branch(TcContext *ctx, const AstStmt *stmt);

/* The parser represents a leading if or switch as a statement. A body
 * with just that statement can return the value of each single-expression
 * branch. Check temporary statement nodes so bindings, guards and return
 * conversions follow the ordinary statement rules. Keep every original
 * expression pointer for queries, including during overload backtracking. */
AstStmt *tc_implicit_result_stmt(TcContext *ctx, const AstStmt *stmt) {
    if (!stmt) return NULL;
    AstStmt copy = *stmt;
    if (stmt->kind == STMT_EXPR) {
        copy.kind = STMT_RETURN;
    } else if (stmt->kind == STMT_IF) {
        if (stmt->as.if_stmt.then_count != 1 ||
            (!stmt->as.if_stmt.else_if && stmt->as.if_stmt.else_count != 1)) return NULL;
        AstStmt *yes = implicit_branch(ctx, stmt->as.if_stmt.then_body[0]);
        if (!yes) return NULL;
        const AstStmt *other = stmt->as.if_stmt.else_if ? stmt->as.if_stmt.else_if
                                                        : stmt->as.if_stmt.else_body[0];
        AstStmt *no = implicit_branch(ctx, other);
        if (!no) return NULL;
        copy.as.if_stmt.then_body = ARENA_ALLOC(&ctx->arena, AstStmt *);
        copy.as.if_stmt.then_body[0] = yes;
        if (stmt->as.if_stmt.else_if) {
            copy.as.if_stmt.else_if = no;
        } else {
            copy.as.if_stmt.else_body = ARENA_ALLOC(&ctx->arena, AstStmt *);
            copy.as.if_stmt.else_body[0] = no;
        }
    } else if (stmt->kind == STMT_SWITCH && stmt->as.switch_stmt.case_count) {
        uint32_t n = stmt->as.switch_stmt.case_count;
        copy.as.switch_stmt.cases = ARENA_ALLOC_N(&ctx->arena, AstSwitchCase, n);
        for (uint32_t i = 0; i < n; ++i) {
            AstSwitchCase *sc = &copy.as.switch_stmt.cases[i];
            *sc = stmt->as.switch_stmt.cases[i];
            if (sc->stmt_count != 1) return NULL;
            AstStmt *value = implicit_branch(ctx, sc->stmts[0]);
            if (!value) return NULL;
            sc->stmts = ARENA_ALLOC(&ctx->arena, AstStmt *);
            sc->stmts[0] = value;
        }
    } else {
        return NULL;
    }
    AstStmt *result = ARENA_ALLOC(&ctx->arena, AstStmt);
    *result = copy;
    return result;
}

/* `{ (@A x) in }` receives the wrapped value, and `{ $x in }` a projected one
 * whose type is the wrapper itself unless an attribute names another. */
static bool bind_wrapped_parameter(TcContext *ctx, const AstClosureParam *cp, StrView name, TcType *type) {
    bool projected = name.len > 1 && name.ptr[0] == '$';
    if (!projected && (!cp->attrs.count || !name.len || sv_eq_cstr(name, "_"))) return false;
    if (projected) name = sv_make(name.ptr + 1, name.len - 1);
    AstAttr implied = {0};
    AstAttrList attrs = cp->attrs;
    TcType *held = tc_unwrap_alias(ctx, tc_resolve(ctx, type));
    if (projected && !attrs.count && held->kind == TC_TY_NOMINAL) {
        implied.name = held->as.nominal.name;
        implied.loc = cp->first_name.loc;
        attrs = (AstAttrList){&implied, 1};
    }
    TcType *value = projected ? tc_mk_tvar(ctx, TC_LIT_NONE, false) : type;
    if (projected) ctx->tvars[value->as.var.id].open = true;
    TcWrapping *w = attrs.count ? tc_open_wrapping(ctx, &attrs, value) : NULL;
    if (!w) return false;
    if (projected && w->projected) (void)tc_unify(ctx, w->projected, type, NULL);
    tc_scope_add_var(ctx, name, value, w->access == TC_INDEX_REF_SET);
    tc_scope_add_wrapping(ctx, w, name, false);
    return true;
}

/* One branch of such a statement can throw and give no value. */
static AstStmt *implicit_branch(TcContext *ctx, const AstStmt *stmt) {
    if (!stmt || stmt->kind != STMT_THROW) return tc_implicit_result_stmt(ctx, stmt);
    AstStmt *copy = ARENA_ALLOC(&ctx->arena, AstStmt);
    *copy = *stmt;
    return copy;
}

typedef struct TcBranchLeaf {
    const AstExpr *expr;
    struct TcBranchLeaf *next;
} TcBranchLeaf;

/* Check an implicit-result if/switch statement with an unconstrained closure
 * return type by inferring each branch independently and joining their types. */
static TcType *check_implicit_branches(TcContext *ctx, const AstStmt *stmt, TcBranchLeaf **leaves) {
    if (!stmt) return tc_mk_error(ctx);
    if (stmt->kind == STMT_EXPR) {
        TcType *ty = tc_check_expr(ctx, stmt->as.expr, NULL, false);
        TcBranchLeaf *leaf = ARENA_ALLOC(&ctx->arena, TcBranchLeaf);
        leaf->expr = stmt->as.expr;
        leaf->next = *leaves;
        *leaves = leaf;
        return ty;
    }
    if (stmt->kind == STMT_THROW) {
        tc_check_stmt(ctx, stmt);
        return tc_mk_never(ctx);
    }
    if (stmt->kind == STMT_IF) {
        TcInitPath arms = tc_init_fork(ctx);
        tc_push_scope(ctx);
        tc_check_conditions(ctx, stmt->as.if_stmt.conds, stmt->as.if_stmt.cond_count);
        const uint32_t otherwise = ctx->cur_scope->otherwise;
        const AstExpr *cond = stmt->as.if_stmt.cond_count == 1 &&
                              stmt->as.if_stmt.conds[0].kind == COND_EXPR
                            ? stmt->as.if_stmt.conds[0].expr : NULL;
        bool literal = cond && cond->kind == EXPR_BOOL;
        if (literal && !cond->as.bool_val) ctx->init_flow.dead = true;
        TcType *yes = check_implicit_branches(ctx, stmt->as.if_stmt.then_body[0], leaves);
        tc_pop_scope(ctx);
        tc_init_join(ctx, &arms);
        tc_init_restore(ctx, &arms);
        if (literal && cond->as.bool_val) ctx->init_flow.dead = true;
        tc_push_scope(ctx);
        ctx->cur_scope->system = otherwise;
        const AstStmt *other = stmt->as.if_stmt.else_if ? stmt->as.if_stmt.else_if
                                                        : stmt->as.if_stmt.else_body[0];
        TcType *no = check_implicit_branches(ctx, other, leaves);
        tc_pop_scope(ctx);
        tc_init_join(ctx, &arms);
        tc_init_commit(ctx, &arms);
        TcType *joined = tc_join_branches(ctx, yes, no);
        if (joined) return joined;
        tc_diag_emit(ctx, TC_DIAG_ERROR, stmt->loc, "branches have mismatching types '%s' and '%s'",
                     tc_ty_str(ctx, yes), tc_ty_str(ctx, no));
        return tc_mk_error(ctx);
    }
    if (stmt->kind == STMT_SWITCH) {
        uint32_t literals = ctx->deferred_count;
        TcType *subj = tc_check_expr(ctx, stmt->as.switch_stmt.subject, NULL, false);
        if (ctx->opts.image) tc_image_settle_literals(ctx, subj);
        else tc_finish_literals(ctx, literals);
        TcInitPath exits = tc_init_fork(ctx);
        bool unmatched = tc_init_switch_unmatched(ctx, stmt, subj);
        uint32_t errors = ctx->error_count;
        if (unmatched) tc_init_join(ctx, &exits);
        TcInitPath *outer_breaks = ctx->init_flow.breaks;
        TcInitPath *outer_next = ctx->init_flow.fallthrough;
        TcInitPath next = {0};
        ctx->init_flow.breaks = &exits;
        TcType *result = NULL;
        for (uint32_t i = 0; i < stmt->as.switch_stmt.case_count; ++i) {
            const AstSwitchCase *sc = &stmt->as.switch_stmt.cases[i];
            tc_init_restore(ctx, &exits);
            if (next.arrived) {
                tc_init_join(ctx, &next);
                tc_init_commit(ctx, &next);
            }
            next = tc_init_fork(ctx);
            ctx->init_flow.fallthrough = &next;
            tc_push_scope(ctx);
            for (uint32_t p = 0; p < sc->pattern_count; ++p) {
                tc_bind_pattern(ctx, sc->patterns[p], subj, false, true);
                if (sc->where_clauses && sc->where_clauses[p])
                    (void)tc_check_expr(ctx, sc->where_clauses[p], tc_mk_bool(ctx), false);
            }
            tc_fix_names(ctx);
            TcType *arm_ty = check_implicit_branches(ctx, sc->stmts[0], leaves);
            tc_pop_scope(ctx);
            tc_init_join(ctx, &exits);
            if (!result) {
                result = arm_ty;
            } else {
                TcType *joined = tc_join_branches(ctx, result, arm_ty);
                if (!joined) {
                    tc_diag_emit(ctx, TC_DIAG_ERROR, stmt->loc,
                                 "branches have mismatching types '%s' and '%s'",
                                 tc_ty_str(ctx, result), tc_ty_str(ctx, arm_ty));
                    result = tc_mk_error(ctx);
                } else {
                    result = joined;
                }
            }
        }
        ctx->init_flow.breaks = outer_breaks;
        ctx->init_flow.fallthrough = outer_next;
        tc_init_commit(ctx, &exits);
        if (unmatched && ctx->error_count == errors && !ctx->opts.flow_elsewhere)
            tc_diag_emit(ctx, TC_DIAG_ERROR, stmt->loc, "switch must be exhaustive");
        return result ? result : tc_mk_error(ctx);
    }
    return tc_mk_error(ctx);
}

/* Whether the body may change a parameter that is not known to be inout: one that it is written to
 * own, or, if the function type is unknown, one that may be inout. */
static bool own_parameter(TcContext *ctx, const AstClosureParam *p, TcType *type, bool unknown) {
    if (!p || !p->type) return unknown;
    TcParamFacts facts = tc_param_facts(ctx, p->type, type, false);
    return (facts.own == TC_OWN_CONSUMING && !facts.fixed) || facts.sending;
}

/* A closure for a parameter whose type is unknown. Its body is checked with
 * unknown parameters, and only a context can say what it returns. */
static bool unknown_type(TcContext *ctx, const TcType *ty) {
    if (ty->kind == TC_TY_ERROR) return true;
    if (ty->kind == TC_TY_NOMINAL) return ty->as.nominal.type_def_idx == TC_NO_INDEX; /* only a name */
    if (ty->kind != TC_TY_VAR) return false;
    const TcTypeVar *tv = &ctx->tvars[ty->as.var.id];
    return tv->open && !tv->constraint && tv->lit_kind == TC_LIT_NONE;
}

static TcType *contextual_function(TcContext *ctx, TcType *expected) {
    TcType *exp = expected ? tc_unwrap_alias(ctx, tc_resolve(ctx, expected)) : NULL;
    if (exp && exp->kind == TC_TY_OPTIONAL)
        exp = tc_unwrap_alias(ctx, tc_resolve(ctx, exp->as.inner));
    return exp;
}

/* Mix the types of parameters that nested expressions can see into the
 * environment. It is zero while one of them is still open. */
static uint64_t mix_type(TcContext *ctx, uint64_t h, TcType *ty, unsigned depth);

/* A generic parameter of the callee that reached this place unsolved, or a
 * library parameter that was read as the generic type of the same name. */
static bool foreign_result(TcContext *ctx, const TcType *ty) {
    for (unsigned depth = 0; ty->kind == TC_TY_GEN_PARAM && depth < 16u; ++depth) {
        const uint32_t id = ty->as.gen_param.id;
        for (uint32_t i = 0; i < ctx->active_gen_count; ++i)
            if (ctx->active_gens[i].id == id) return false;
        /* A protocol's associated type belongs to the enclosing Self, even
         * though it is not in the list of explicit generic parameters. */
        const TcAssociated *member = id < ctx->gen_slot_cap ? ctx->gen_slots[id].associated : NULL;
        if (member && ctx->opts.image && ctx->cur_owner_idx < ctx->typedef_count &&
            ctx->typedefs[ctx->cur_owner_idx].kind == TC_NOM_PROTOCOL &&
            tc_image_associated(ctx, ctx->cur_owner_idx, member->decl->as.alias_decl.name.name) == member)
            return false;
        const TcProjection *p = id < ctx->gen_slot_cap ? ctx->gen_slots[id].projection : NULL;
        if (!p || !p->base || p->base->kind != TC_TY_GEN_PARAM || p->base == ty) return true;
        ty = p->base;
    }
    if (ty->kind == TC_TY_GEN_PARAM) return true;
    return ty->kind == TC_TY_NOMINAL && !ty->as.nominal.type_arg_count &&
           ty->as.nominal.type_def_idx < ctx->typedef_count &&
           ctx->typedefs[ty->as.nominal.type_def_idx].is_from_sdk &&
           ctx->typedefs[ty->as.nominal.type_def_idx].gen_param_count;
}

static bool ends_in_chain(TcContext *ctx, const AstExpr *e) {
    for (; e && (e->kind == EXPR_TRY || e->kind == EXPR_AWAIT);
         e = e->kind == EXPR_TRY ? e->as.try_expr.expr : e->as.unary.inner)
        if (e->kind == EXPR_TRY && sv_eq_cstr(e->as.try_expr.qualifier, "?")) return true;
    return tc_expr_has_optional_chain(ctx, e);
}

/* Check the shape before solving sibling arguments. A named parameter list
 * fixes the arity of a destructured tuple, while $0, $1 only set a minimum. */
const char *tc_closure_misfit(TcContext *ctx, const AstExpr *expr, TcType *want) {
    want = contextual_function(ctx, want);
    if (want->kind == TC_TY_PRIM || want->kind == TC_TY_TUPLE || want->kind == TC_TY_ARRAY ||
        want->kind == TC_TY_DICT || want->kind == TC_TY_SET)
        return tc_arena_printf(&ctx->arena, "cannot convert a closure to expected argument type '%s'",
                               tc_ty_str(ctx, want));
    if (want->kind != TC_TY_FUNC) return NULL;
    int32_t last = -1;
    bool shorthand = false;
    scan_shorthand_stmts(expr->as.closure.body, expr->as.closure.body_count, &last, &shorthand);
    uint32_t used = expr->as.closure.param_count ? expr->as.closure.param_count : (uint32_t)(last + 1);
    uint32_t have = want->as.func.param_count;
    if (used == have) return NULL;
    if (have == 1) {
        /* One value can be taken apart, and one without content ignored. */
        TcType *only = tc_unwrap_alias(ctx, tc_resolve(ctx, want->as.func.params[0].type));
        if (only->kind == TC_TY_VAR && expr->as.closure.param_count > 1 &&
            ctx->tvars[only->as.var.id].lit_kind == TC_LIT_NONE && !want->as.func.params[0].is_inout &&
            !want->as.func.params[0].is_variadic) {
            uint32_t vid = only->as.var.id;
            if (!ctx->tvars[vid].tuple_arity) {
                tc_trail_push(ctx, vid);
                ctx->tvars[vid].tuple_arity = (uint16_t)used;
                return NULL;
            }
            if (ctx->tvars[vid].tuple_arity == used) return NULL;
        } else if (only->kind == TC_TY_TUPLE) {
            if (used && (expr->as.closure.param_count ? only->as.tuple.count == used : only->as.tuple.count >= used))
                return NULL;
        } else if (unknown_type(ctx, only) || only->kind == TC_TY_VAR ||
                   (!used && only->kind == TC_TY_PRIM && only->as.prim == TC_PRIM_VOID))
            return NULL;
    }
    return tc_arena_printf(&ctx->arena, "contextual closure type expects %u argument(s), "
                           "but %u were used in closure body", have, used);
}

uint32_t tc_closure_takes(const AstExpr *e) {
    int32_t last = -1;
    bool shorthand = false;
    if (e->as.closure.param_count) return e->as.closure.param_count;
    scan_shorthand_stmts(e->as.closure.body, e->as.closure.body_count, &last, &shorthand);
    return (uint32_t)(last + 1);
}

static bool gives_value(TcContext *ctx, TcType *type) {
    type = tc_unwrap_alias(ctx, tc_resolve(ctx, type));
    if (type->kind == TC_TY_TUPLE) return type->as.tuple.count != 0;
    return type->kind != TC_TY_ERROR && !(type->kind == TC_TY_PRIM && type->as.prim == TC_PRIM_VOID);
}

/* Read explicit isolation and @Sendable attributes on a closure with no contextual
 * function type. Returns true only when every word needed for the closure's type
 * is known and stored on fn_ty. */
static bool apply_closure_attrs(TcContext *ctx, const AstExpr *expr,
                                uint32_t explicit_pc, const TcFuncParam *fps, TcType *fn_ty) {
    const AstAttrList *attrs = &expr->as.closure.attrs;
    bool complete = true;
    for (uint32_t i = 0; i < attrs->count; ++i) {
        const StrView name = tc_attribute_name(ctx, &attrs->items[i]);
        if (sv_eq_cstr(name, "Sendable")) {
            fn_ty->as.func.is_sendable = true;
        } else if (tc_names_main_actor(name)) {
            if (fn_ty->as.func.global_actor) complete = false;
            else fn_ty->as.func.is_main_actor = true;
        } else {
            TcType *actor = tc_global_actor(ctx, name);
            if (!actor || fn_ty->as.func.is_main_actor ||
                (fn_ty->as.func.global_actor && fn_ty->as.func.global_actor != actor))
                complete = false;
            else
                fn_ty->as.func.global_actor = actor;
        }
    }
    if (fn_ty->as.func.is_async && !fn_ty->as.func.is_main_actor && !fn_ty->as.func.global_actor)
        complete = false;
    for (uint32_t i = 0; complete && i < explicit_pc; ++i) {
        const AstClosureParam *cp = &expr->as.closure.params[i];
        if (cp->attrs.count || cp->is_variadic ||
            fps[i].facts.own || fps[i].facts.isolated || fps[i].facts.sending || fps[i].facts.autoclosure)
            complete = false;
    }
    return complete;
}

/* When a nil initial value, a parameter and the result share one type, the
 * tuple returned by the closure gives its shape before we check projections
 * such as { pair, x in (pair?.1, x) }. Resolve fields as their inputs become
 * known so chaining through an optional field does not wrap it twice. */
static void infer_tuple_accumulator(TcContext *ctx, const AstExpr *body, TcType *result,
                                    const TcFuncParam *params, uint32_t count) {
    if (result->kind != TC_TY_VAR || ctx->tvars[result->as.var.id].lit_kind != TC_LIT_NIL) return;
    const AstExpr *tuple = tc_unwrap_parens(body);
    if (!tuple || tuple->kind != EXPR_TUPLE || tuple->as.tuple.elem_count < 2) return;
    uint32_t i = 0;
    while (i < count && tc_resolve(ctx, params[i].type) != result) ++i;
    if (i == count) return;

    const uint32_t n = tuple->as.tuple.elem_count;
    const uint32_t mark = tc_trail_mark(ctx), vars = ctx->tvar_count;
    const bool silent = ctx->silent, failed = ctx->spec_had_error, vague = ctx->spec_vague;
    const int32_t cost = ctx->spec_cost;
    const uint32_t dots = ctx->dot_resolutions, overloads = ctx->overload_resolutions;
    const uint32_t omitted = ctx->spec_omitted, defaults = ctx->proto_defaults;
    const AstExpr *open = ctx->open_result;
    const bool whole = ctx->open_result_whole;
    ctx->silent = true;
    TcTupleElem *items = TC_SCRATCH_N(ctx, TcTupleElem, n);
    for (uint32_t j = 0; j < n; ++j) {
        items[j].label = tuple->as.tuple.elems[j].label;
        items[j].type = tc_mk_tvar(ctx, TC_LIT_NONE, false);
    }
    TcType *shape = tc_mk_opt(ctx, tc_mk_tuple(ctx, items, n));
    uint32_t left = n;
    if (tc_unify(ctx, result, shape, NULL)) {
        while (left) {
            const uint32_t before = left;
            for (uint32_t j = 0; j < n; ++j) {
                if (tc_resolve(ctx, items[j].type)->kind != TC_TY_VAR) continue;
                const uint32_t trial = tc_trail_mark(ctx), first = ctx->tvar_count;
                ctx->spec_had_error = false;
                TcType *type = tc_check_expr(ctx, tuple->as.tuple.elems[j].value, NULL, false);
                type = ctx->spec_had_error ? NULL : tc_image_written_out(ctx, tc_literal_default(ctx, type));
                tc_trail_rollback(ctx, trial);
                tc_drop_tvars(ctx, first);
                if (type && !tc_type_has_variable(ctx, type, 0) && !tc_type_has_unknown(ctx, type, 0) &&
                    tc_unify(ctx, items[j].type, type, NULL)) --left;
            }
            if (left == before) break;
        }
    }
    /* A cycle or an unresolved field leaves the caller's type untouched. */
    TcType *fixed = left ? NULL : tc_image_written_out(ctx, shape);
    tc_trail_rollback(ctx, mark);
    tc_drop_tvars(ctx, vars);
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    ctx->spec_vague = vague;
    ctx->spec_cost = cost;
    ctx->dot_resolutions = dots;
    ctx->overload_resolutions = overloads;
    ctx->spec_omitted = omitted;
    ctx->proto_defaults = defaults;
    ctx->open_result = open;
    ctx->open_result_whole = whole;
    if (fixed && !tc_type_has_variable(ctx, fixed, 0)) (void)tc_unify(ctx, result, fixed, NULL);
}

static TcType *check_closure(TcContext *ctx, const AstExpr *expr, TcType *expected, TcClosureUse use) {
    TcType *exp = contextual_function(ctx, expected);
    TcType *exp_fn = exp && exp->kind == TC_TY_FUNC ? exp : NULL;
    bool unknown = exp && unknown_type(ctx, exp);
    TcType *called_result = ctx->called_result;
    ctx->called_result = NULL;

    uint32_t explicit_pc = expr->as.closure.param_count;
    int32_t max_shorthand = -1;
    bool has_shorthand = false;
    scan_shorthand_stmts(expr->as.closure.body, expr->as.closure.body_count, &max_shorthand, &has_shorthand);
    if (explicit_pc && has_shorthand) {
        tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                     "anonymous closure arguments cannot be used with explicit parameters");
        return tc_mk_error(ctx);
    }

    uint32_t param_count = explicit_pc ? explicit_pc : (uint32_t)(max_shorthand + 1);
    /* A dictionary's single tuple element may be destructured by a named
     * parameter list. Keep the original tuple in the final signature. */
    TcType *splat_param_ty = NULL;
    if (exp_fn && exp_fn->as.func.param_count == 1 && param_count != 1) {
        TcType *single = tc_unwrap_alias(ctx, tc_resolve(ctx, exp_fn->as.func.params[0].type));
        bool open = unknown_type(ctx, single);
        if (!param_count) {
            /* A parameter of type Void needs no mention. */
            bool free = single->kind == TC_TY_VAR && ctx->tvars[single->as.var.id].lit_kind == TC_LIT_NONE;
            if (free && !open) (void)tc_unify(ctx, single, tc_mk_void(ctx), NULL);
            if (open || free || (single->kind == TC_TY_PRIM && single->as.prim == TC_PRIM_VOID))
                splat_param_ty = tc_mk_tuple(ctx, NULL, 0);
        } else if (single->kind == TC_TY_TUPLE && (explicit_pc ? single->as.tuple.count == explicit_pc
                                                               : single->as.tuple.count > param_count - 1u)) {
            splat_param_ty = single;
        } else if (open || (single->kind == TC_TY_VAR &&
                            ctx->tvars[single->as.var.id].lit_kind == TC_LIT_NONE)) {
            /* Whatever fills the parameter later has to be a tuple. */
            const bool bind_tuple = !open && single->kind == TC_TY_VAR &&
                                    explicit_pc > 1u &&
                                    ctx->tvars[single->as.var.id].tuple_arity == param_count;
            TcTupleElem *parts = ARENA_ALLOC_N(&ctx->arena, TcTupleElem, param_count);
            for (uint32_t i = 0; i < param_count; ++i)
                parts[i].type = bind_tuple ? tc_mk_tvar(ctx, TC_LIT_NONE, false) : tc_mk_error(ctx);
            splat_param_ty = tc_mk_tuple(ctx, parts, param_count);
            if (bind_tuple) (void)tc_unify(ctx, single, splat_param_ty, NULL);
        }
    }
    if (exp_fn && !splat_param_ty && exp_fn->as.func.param_count != param_count) {
        tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                     "contextual closure type expects %u argument(s), but %u were used in closure body",
                     exp_fn->as.func.param_count, param_count);
        return tc_mk_error(ctx);
    }
    if (!exp_fn && has_shorthand && param_count > TC_MAX_ARGS) {
        tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc, "closure argument index out of range");
        return tc_mk_error(ctx);
    }
    if (exp_fn && expr->as.closure.is_async && !exp_fn->as.func.is_async) {
        tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc, "async closure used in synchronous context");
        return tc_mk_error(ctx);
    }

    push_closure_scope(ctx, expr);
    TcFuncParam *fps = param_count ? ARENA_ALLOC_N(&ctx->arena, TcFuncParam, param_count) : NULL;
    for (uint32_t i = 0; i < param_count; ++i) {
        const AstClosureParam *cp = explicit_pc ? &expr->as.closure.params[i] : NULL;
        char shorthand[16];
        StrView pname;
        if (cp) {
            pname = cp->second_name.name.len ? cp->second_name.name : cp->first_name.name;
            if (pname.len && !sv_eq_cstr(pname, "_")) {
                for (uint32_t j = 0; j < i; ++j) {
                    const AstClosureParam *prev = &expr->as.closure.params[j];
                    StrView other = prev->second_name.name.len ? prev->second_name.name : prev->first_name.name;
                    if (sv_eq(pname, other)) {
                        tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                                     "duplicate closure parameter '%.*s'", (int)pname.len, pname.ptr);
                        tc_pop_scope(ctx);
                        return tc_mk_error(ctx);
                    }
                }
            }
        } else {
            snprintf(shorthand, sizeof(shorthand), "$%u", i);
            pname = sv_from_cstr(shorthand);
        }

        if (splat_param_ty) fps[i].type = splat_param_ty->as.tuple.elems[i].type;
        else if (exp_fn) fps[i] = exp_fn->as.func.params[i];
        if (cp && cp->type) {
            TcType *pt = tc_resolve_open_type(ctx, cp->type);
            bool inout = tc_written_inout(cp->type);
            int32_t c = 0;
            if (fps[i].type && (inout != fps[i].is_inout || cp->is_variadic != fps[i].is_variadic ||
                                (!tc_unify(ctx, pt, fps[i].type, &c) &&
                                 (inout || cp->is_variadic || !tc_assignable(ctx, fps[i].type, pt, &c))))) {
                if (ctx->lift && ctx->lift->closure == expr && !ctx->lift->want && !ctx->lift->called &&
                    i == ctx->lift->param && pt && pt->kind == TC_TY_OPTIONAL && !tc_type_has_variable(ctx, pt, 0))
                    ctx->lift->want = tc_image_written_out(ctx, pt);
                tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                             "cannot convert closure parameter type '%s' to expected type '%s'",
                             tc_ty_str(ctx, pt), tc_ty_str(ctx, fps[i].type));
                tc_pop_scope(ctx);
                return tc_mk_error(ctx);
            }
            fps[i].type = pt;
            fps[i].is_inout = inout;
            fps[i].is_variadic = cp->is_variadic;
        }
        if (!fps[i].type) fps[i].type = unknown ? tc_mk_error(ctx) : tc_mk_tvar(ctx, TC_LIT_NONE, false);
        if (cp && bind_wrapped_parameter(ctx, cp, pname, fps[i].type)) continue;
        /* The body sees all values of a variadic parameter as one array. */
        TcType *seen = fps[i].is_variadic ? tc_mk_array(ctx, fps[i].type) : fps[i].type;
        if (pname.len && !sv_eq_cstr(pname, "_")) {
            TcSymbol *parameter = tc_scope_add_var(ctx, pname, seen, fps[i].is_inout || own_parameter(ctx, cp, seen, unknown));
            parameter->home = expr;
            if (pname.ptr[0] == '$') parameter->fixed = TC_FIXED_IMPLICIT;
        }
    }

    /* Return type */
    const AstType *ret_ast = expr->as.closure.ret_type;
    bool bare_placeholder = ret_ast && ret_ast->kind == TYPE_NAMED && !ret_ast->as.named.base &&
                            !ret_ast->as.named.generic_arg_count && sv_eq_cstr(ret_ast->as.named.name.name, "_");
    TcType *annot_ret = !ret_ast ? NULL : bare_placeholder ? tc_resolve_ast_type(ctx, ret_ast) : tc_resolve_open_type(ctx, ret_ast);
    TcType *ret_ty = annot_ret ? annot_ret
                   : exp_fn ? exp_fn->as.func.ret
                   : unknown ? tc_mk_error(ctx) : called_result ? called_result : tc_mk_tvar(ctx, TC_LIT_NONE, false);
    if (!annot_ret && exp_fn && foreign_result(ctx, tc_resolve(ctx, ret_ty))) ret_ty = tc_mk_error(ctx);
    if (annot_ret && exp_fn) {
        int32_t c = 0;
        if (!tc_assignable(ctx, annot_ret, exp_fn->as.func.ret, &c)) {
            tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                         "cannot convert closure return type '%s' to expected type '%s'",
                         tc_ty_str(ctx, annot_ret), tc_ty_str(ctx, exp_fn->as.func.ret));
            tc_pop_scope(ctx);
            return tc_mk_error(ctx);
        }
    }

    TcType *saved_ret = ctx->cur_ret_type;
    TcBodyWords saved_words = ctx->words;
    ctx->words = (TcBodyWords){0};
    bool saved_in_cl = ctx->in_closure;
    bool saved_cl_ret = ctx->closure_has_return;
    bool saved_cl_err = ctx->closure_ret_check_err;
    ctx->cur_ret_type = ret_ty;
    TcInitFlow saved_init_flow = tc_init_enter(ctx, expr);
    if (expr->as.closure.throws_type)
        ctx->init_flow.throws_as = tc_resolve_ast_type(ctx, expr->as.closure.throws_type);
    else if (exp_fn && exp_fn->as.func.thrown && !use.is_argument &&
             tc_unwrap_alias(ctx, tc_resolve(ctx, expected))->kind == TC_TY_FUNC)
        ctx->init_flow.throws_as = exp_fn->as.func.thrown;
    TcType *throws_as = ctx->init_flow.throws_as;
    bool saved_await = ctx->in_await;
    ctx->in_await = false;
    ctx->in_closure = true;
    const AstExpr *outer_capture = ctx->initial.closure;
    if (tc_without_self(ctx) && !outer_capture) ctx->initial.closure = expr;
    ctx->closure_has_return = false;
    ctx->closure_ret_check_err = false;
    uint64_t saved_env = ctx->closure_env;
    for (uint32_t i = 0; i < param_count; ++i) {
        uint64_t mixed = ctx->closure_env ? mix_type(ctx, ctx->closure_env, fps[i].type, 0) : 0;
        ctx->closure_env = mixed;
    }

    bool never_runs = false;
    for (uint32_t i = 0; i < param_count; ++i) if (tc_uninhabited(ctx, fps[i].type)) never_runs = true;

    uint32_t bc = expr->as.closure.body_count;
    TcType *rret = tc_resolve(ctx, ret_ty);
    bool ret_is_void = (rret->kind == TC_TY_PRIM && rret->as.prim == TC_PRIM_VOID);
    const AstStmt *single = bc == 1 ? expr->as.closure.body[0] : NULL;
    AstStmt *conditional = single && !ret_is_void && single->kind != STMT_EXPR
                         ? tc_implicit_result_stmt(ctx, single) : NULL;
    bool open_conditional = conditional && rret->kind == TC_TY_VAR &&
                            ctx->tvars[rret->as.var.id].lit_kind == TC_LIT_NONE &&
                            !ctx->tvars[rret->as.var.id].open &&
                            !ctx->tvars[rret->as.var.id].constraint;

    TcType *builder = use.builder;
    const void *key = tc_body_key(expr->as.closure.body, bc, expr);
    if (!builder) builder = tc_builder_from_attrs(ctx, &expr->as.closure.attrs);
    const bool returns = (builder || use.unlisted) && tc_body_returns(expr->as.closure.body, bc);
    tc_note_plain_body(ctx, key, returns);
    if (returns) builder = NULL;
    else if (!builder && use.unlisted && !ret_is_void && rret->kind != TC_TY_ERROR && rret->kind != TC_TY_VAR &&
             bc != 1 && !(rret->kind == TC_TY_PRIM && rret->as.prim == TC_PRIM_NEVER) &&
             !tc_stmts_definitely_return(ctx, expr->as.closure.body, bc)) {
        /* A body without a return or single expression needs the parameter's
         * declaration to explain this result. An open result may still be Void. */
        builder = tc_mk_error(ctx);
        tc_refuse_body(ctx, key, "it is not known whether a parameter has a result builder");
    }

    if (!builder && single && (single->kind == STMT_EXPR || single->kind == STMT_RETURN))
        infer_tuple_accumulator(ctx, single->as.expr, rret, fps, param_count);

    if (builder && ctx->opts.build && !use.unlisted) {
        tc_check_built_body(ctx, key, builder, expr->as.closure.body, bc, expr->loc);
    } else if (builder) {
        TcType *built = tc_check_builder_body(ctx, builder, expr->as.closure.body, bc, ret_ty, expr->loc);
        if (!tc_assignable(ctx, built, ret_ty, NULL)) {
            tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                         "cannot convert value of type '%s' to closure result type '%s'",
                         tc_ty_str(ctx, built), tc_ty_str(ctx, ret_ty));
            ret_ty = tc_mk_error(ctx);
        }
    } else if (open_conditional) {
        const int32_t cost = ctx->spec_cost;
        TcBranchLeaf *leaves = NULL;
        TcType *joined = check_implicit_branches(ctx, single, &leaves);
        if (ctx->opts.image) ctx->spec_cost = cost;
        ctx->closure_has_return = true;
        if (joined && joined->kind != TC_TY_ERROR) {
            TcType *rj = tc_resolve(ctx, joined);
            bool joined_void = rj->kind == TC_TY_PRIM && rj->as.prim == TC_PRIM_VOID;
            if (!joined_void) {
                for (TcBranchLeaf *leaf = leaves; leaf; leaf = leaf->next)
                    tc_record_wanted(ctx, leaf->expr, joined);
            }
            int32_t c = 0;
            (void)tc_unify(ctx, ret_ty, joined, &c);
        } else {
            ret_ty = tc_mk_error(ctx);
        }
    } else if (conditional) {
        const int32_t cost = ctx->spec_cost;
        tc_check_stmt(ctx, conditional);
        if (ctx->opts.image) ctx->spec_cost = cost;             /* read after the overload is chosen, so it counts for none */
    } else if (single && single->kind == STMT_EXPR) {
        /* Single-expression implicit return closure */
        /* The result of `x?.f()` is optional, which f itself must not learn from
         * a result type that is still open. */
        bool open_ret = rret->kind == TC_TY_VAR && ctx->tvars[rret->as.var.id].lit_kind == TC_LIT_NONE;
        TcType *want = ret_is_void || (open_ret && ends_in_chain(ctx, single->as.expr)) ? NULL
                     : tc_context_of_value(ctx, single->as.expr, ret_ty);
        bool saved_void_expr = ctx->in_void_single_expr;
        ctx->in_void_single_expr = ret_is_void;
        TcType *et = tc_check_expr(ctx, single->as.expr, want, false);
        ctx->in_void_single_expr = saved_void_expr;
        if (!ret_is_void) tc_record_wanted(ctx, single->as.expr, ret_ty);
        else if (gives_value(ctx, et)) ctx->spec_cost += tc_conversion_cost(ctx, TC_CONV_DISCARD, 0);
        if (!ret_is_void) {
            int32_t c = 0;
            if (!tc_assignable(ctx, et, ret_ty, &c)) {
                tc_diag_emit(ctx, TC_DIAG_ERROR, single->loc,
                             "cannot convert value of type '%s' to closure result type '%s'",
                             tc_ty_str(ctx, et), tc_ty_str(ctx, ret_ty));
                ret_ty = tc_mk_error(ctx);
            }
            if (ctx->opts.image) ctx->spec_cost += c;
        }
    } else if (bc == 0) {
        if (!ret_is_void && !never_runs) {
            int32_t c = 0;                                  /* this also decides a result that is still open */
            if ((rret->kind != TC_TY_VAR || !tc_assignable(ctx, tc_mk_void(ctx), ret_ty, &c)) &&
                rret->kind != TC_TY_ERROR && (!ctx->opts.flow_elsewhere || ctx->silent)) {
                tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                             "missing return in closure expected to return '%s'", tc_ty_str(ctx, ret_ty));
            }
        }
    } else {
        const int32_t cost = ctx->spec_cost;
        tc_check_stmts(ctx, expr->as.closure.body, bc);
        if (ctx->opts.image) ctx->spec_cost = cost;
        rret = tc_resolve(ctx, ret_ty);
        /* A statement body with no returned value defaults to Void even
         * when execution always leaves by throwing or a nonreturning call. */
        if (!ctx->closure_has_return && rret->kind == TC_TY_VAR) {
            int32_t c = 0;
            (void)tc_unify(ctx, rret, tc_mk_void(ctx), &c);
        } else {
            bool need_ret = !(rret->kind == TC_TY_PRIM &&
                              (rret->as.prim == TC_PRIM_VOID || rret->as.prim == TC_PRIM_NEVER)) &&
                            rret->kind != TC_TY_ERROR;
            if (need_ret && !never_runs && (!ctx->opts.flow_elsewhere || ctx->silent) && !tc_stmts_definitely_return(ctx, expr->as.closure.body, bc)) {
                tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                             "missing return in closure expected to return '%s'", tc_ty_str(ctx, ret_ty));
            }
        }
    }

    ctx->cur_ret_type = saved_ret;
    ctx->words = saved_words;
    ctx->closure_env = saved_env;
    ctx->init_flow = saved_init_flow;
    ctx->in_await = saved_await;
    ctx->in_closure = saved_in_cl;
    ctx->initial.closure = outer_capture;
    ctx->closure_has_return = saved_cl_ret;
    /* Conversions inside a statement body do not rank overloads. A return
     * expression that could not be resolved should still lose to one that was. */
    if (ctx->silent && ctx->opts.image && ctx->closure_ret_check_err)
        ctx->spec_cost += tc_conversion_cost(ctx, TC_CONV_UNKNOWN, 20);
    ctx->closure_ret_check_err = saved_cl_err;
    tc_pop_scope(ctx);

    if (splat_param_ty) {
        param_count = 1;
        fps = ARENA_ALLOC(&ctx->arena, TcFuncParam);
        fps[0] = exp_fn->as.func.params[0];
    }
    for (uint32_t i = 0; i < param_count; ++i) {
        fps[i].type = tc_resolve(ctx, fps[i].type);
        if (!exp_fn && !unknown && fps[i].type->kind == TC_TY_VAR &&
            ctx->tvars[fps[i].type->as.var.id].lit_kind == TC_LIT_NONE) {
            tc_diag_emit(ctx, TC_DIAG_ERROR, expr->loc,
                         "unable to infer type of a closure parameter; add a type annotation");
            return tc_mk_error(ctx);
        }
    }
    bool throws, async;
    tc_closure_effects(expr, &throws, &async);
    TcType *fn_ty = tc_mk_func(ctx, fps, param_count, tc_resolve(ctx, ret_ty), throws, async);
    /* Without throws(E) the error is any Error, unless the context names a type. Only what the
     * closure is directly given to does that: not a parameter, nor an optional. */
    TcType *error = throws && throws_as ? tc_resolve(ctx, throws_as) : NULL;
    if (error && error->kind != TC_TY_VAR) tc_set_thrown(ctx, fn_ty, error);
    if (exp_fn) {
        /* The context supplies the async calling convention. Count the
         * conversion here, before both function types have the same effect. */
        if (!async && exp_fn->as.func.is_async && ctx->opts.image)
            ctx->spec_cost += tc_conversion_cost(ctx, TC_CONV_ASYNC, 1);
        fn_ty->as.func.is_async |= exp_fn->as.func.is_async;
        fn_ty->as.func.is_main_actor = exp_fn->as.func.is_main_actor;
        fn_ty->as.func.is_sendable = exp_fn->as.func.is_sendable;
        fn_ty->as.func.is_escaping = exp_fn->as.func.is_escaping;
        fn_ty->as.func.is_isolated_any = exp_fn->as.func.is_isolated_any;
        fn_ty->as.func.global_actor = exp_fn->as.func.global_actor;
    } else if (expr->as.closure.attrs.count) {
        if (apply_closure_attrs(ctx, expr, explicit_pc, fps, fn_ty))
            fn_ty->as.func.is_written = true;
    } else {
        fn_ty->as.func.is_written = true;
    }
    return fn_ty;
}

static uint64_t mix(uint64_t h, uint64_t v) {
    h = (h ^ v) * 0x9e3779b97f4a7c15ULL;
    h ^= h >> 29;
    return h ? h : 1u;
}

static uint64_t mix_type(TcContext *ctx, uint64_t h, TcType *ty, unsigned depth) {
    uint64_t shape = h ? tc_type_shape(ctx, ty, true, depth) : 0;
    return shape ? mix(h, shape) : 0;
}

/* Every overload around a closure tries its body again, and so does every
 * level of nesting. The outcome of a trial depends only on the types of the
 * enclosing closures' parameters and on the context, so keep the last ones. */
#define TC_CLOSURE_TRIALS 1024u

struct TcClosureTrial {
    uint64_t key;
    const AstExpr *expr;
    TcType *type;
    int32_t cost;
    bool failed;
};

TcType *tc_check_closure(TcContext *ctx, const AstExpr *expr, TcType *expected) {
    TcClosureUse use = ctx->closure_use;
    ctx->closure_use = (TcClosureUse){0};
    TcType *exp = contextual_function(ctx, expected);
    if (!ctx->silent || !ctx->closure_env || !exp || ctx->lift) return check_closure(ctx, expr, expected, use);

    TcType *ret = NULL;
    uint64_t key = mix(mix(ctx->closure_env, ctx->closure_epoch),
                       (uint64_t)use.is_argument * 4u + (uint64_t)ctx->in_implicit_chain_base * 2u + use.unlisted);
    if (use.builder) key = mix_type(ctx, key, use.builder, 0);
    if (exp->kind == TC_TY_FUNC) {
        for (uint32_t i = 0; key && i < exp->as.func.param_count; ++i)
            key = mix_type(ctx, mix(key, exp->as.func.params[i].is_inout + exp->as.func.params[i].is_variadic * 2u),
                           exp->as.func.params[i].type, 0);
        TcType *want = tc_resolve(ctx, exp->as.func.ret);
        if (want->kind == TC_TY_VAR) {
            const TcTypeVar *tv = &ctx->tvars[want->as.var.id];
            if (tv->constraint || tv->lit_kind != TC_LIT_NONE) return check_closure(ctx, expr, expected, use);
            ret = want;
            if (key) key = mix(key, tv->open ? 3u : 5u);
        } else if (key) {
            key = mix_type(ctx, key, want, 0);
        }
        if (key) key = mix(key, exp->as.func.param_count * 2u + exp->as.func.is_async);
        if (key && exp->as.func.thrown) {
            /* The caller compares the error types again. */
            TcType *error = tc_resolve(ctx, exp->as.func.thrown);
            key = error->kind == TC_TY_VAR ? mix(key, 7u) : mix_type(ctx, key, error, 0);
        }
    } else if (key) {
        key = unknown_type(ctx, exp) ? mix(key, 11u) : mix_type(ctx, key, exp, 0);
    }
    if (!key) return check_closure(ctx, expr, expected, use);

    if (!ctx->closure_trials)
        ctx->closure_trials = ARENA_ALLOC_N(&ctx->arena, struct TcClosureTrial, TC_CLOSURE_TRIALS);
    struct TcClosureTrial *t = &ctx->closure_trials[mix(key, (uint64_t)(uintptr_t)expr) % TC_CLOSURE_TRIALS];
    if (t->expr == expr && t->key == key) {
        ctx->spec_cost += t->cost;
        if (t->failed) ctx->spec_had_error = true;
        if (ret && !t->failed && t->type->kind == TC_TY_FUNC)
            (void)tc_assignable(ctx, t->type->as.func.ret, ret, NULL);
        return t->type;
    }
    bool had_error = ctx->spec_had_error;
    int32_t cost = ctx->spec_cost;
    ctx->spec_had_error = false;
    ctx->spec_cost = 0;
    TcType *type = check_closure(ctx, expr, expected, use);
    struct TcClosureTrial done = {key, expr, tc_mk_error(ctx), ctx->spec_cost, ctx->spec_had_error};
    ctx->spec_cost += cost;
    ctx->spec_had_error |= had_error;
    if (!done.failed) {
        /* Variables bound here are unbound when the trial ends, so store
         * the type without them. */
        TcSubst none = {.count = 1, .pairs = {{UINT32_MAX, NULL}}};
        done.type = tc_subst(ctx, type, &none, 0);
        if (!mix_type(ctx, 1, done.type, 0)) return type;
    }
    ctx->closure_trials[mix(key, (uint64_t)(uintptr_t)expr) % TC_CLOSURE_TRIALS] = done;
    return type;
}

/* What a written parameter says beyond its type. */
void tc_note_param(TcContext *ctx, TcFuncParamInfo *p, const AstParam *ap) {
    p->attrs = ap->attrs.count ? &ap->attrs : NULL;
    p->builder = tc_bind_builder(ctx, p->attrs);
    p->facts = tc_param_facts(ctx, ap->type, p->type, ap->is_variadic);
    for (uint32_t i = 0; i < ap->attrs.count; ++i)
        if (sv_eq_cstr(ap->attrs.items[i].name, "@autoclosure")) p->facts.autoclosure = true;
}

/* A value whose context or counterpart has an unknown type. Assigning it to
 * that type settles literals such as nil, which only a context can type. */
void tc_accept_unknown(TcContext *ctx, TcType *ty) {
    if (ty) (void)tc_assignable(ctx, ty, tc_mk_error(ctx), NULL);
}

void tc_check_loose(TcContext *ctx, const AstExpr *e) {
    tc_accept_unknown(ctx, tc_check_expr(ctx, e, tc_mk_error(ctx), false));
}

/* A call whose callee is unknown or was refused leaves arguments that no
 * candidate has looked at. They are still expressions of the program. */
void tc_check_skipped_args(TcContext *ctx, const AstExpr *e, uint32_t errors) {
    if (ctx->silent || !e) return;
    const AstCallArg *args;
    const AstTrailingClosure *trailers;
    uint32_t n, nt;
    if (e->kind == EXPR_CALL || e->kind == EXPR_SUBSCRIPT) {
        args = e->as.call.args, n = e->as.call.arg_count;
        trailers = e->as.call.trailers, nt = e->as.call.trailer_count;
    } else if (e->kind == EXPR_POUND_EXPR) {
        args = e->as.pound.args, n = e->as.pound.arg_count;
        trailers = e->as.pound.trailers, nt = e->as.pound.trailer_count;
    } else {
        return;
    }
    /* After a report about the call, or inside a macro whose expansion is
     * not known, a second report would only be a guess. */
    bool keep = ctx->error_count == errors && e->kind != EXPR_POUND_EXPR;
    uint32_t diags = ctx->diags.count, count = ctx->error_count, warnings = ctx->warning_count;
    for (uint32_t i = 0; i < n + nt; ++i) {
        const AstExpr *arg = i < n ? args[i].value : trailers[i - n].closure;
        /* `list[...]` names the operator itself. */
        if (arg && arg->kind == EXPR_IDENT && sv_eq_cstr(arg->as.ident.name, "...")) continue;
        if (arg && !tc_expr_type(ctx, arg)) tc_check_loose(ctx, arg);
    }
    if (keep) return;
    ctx->diags.count = diags;
    ctx->error_count = count;
    ctx->warning_count = warnings;
}
