#define _POSIX_C_SOURCE 200809L

#include "typecheck_internal.h"

/* One traversal of the syntax tree for every later question about it, so
 * that no check has its own idea of where expressions can occur. */

static void walk_stmts(const TcWalker *w, AstStmt *const *stmts, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) tc_walk_stmt(w, stmts[i]);
}

static void walk_args(const TcWalker *w, const AstCallArg *args, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) tc_walk_expr(w, args[i].value);
}

static void walk_trailers(const TcWalker *w, const AstTrailingClosure *trailers, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) tc_walk_expr(w, trailers[i].closure);
}

static void walk_conditions(const TcWalker *w, const AstCondition *conds, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        tc_walk_expr(w, conds[i].expr);
        tc_walk_pattern(w, conds[i].pattern);
    }
}

/* What a result builder made of a body has the expressions of that body in it. */
static void walk_body(const TcWalker *w, AstStmt *const *body, uint32_t count, const void *owner) {
    if (w->made) (void)tc_built_body(w->made, tc_body_key(body, count, owner), &body, &count, NULL);
    walk_stmts(w, body, count);
}

static void walk_accessors(const TcWalker *w, const AstDecl *var, const AstAccessor *accessors, uint32_t count) {
    for (uint32_t i = 0; !w->no_accessors && i < count; ++i) {
        if (w->enter_accessor) w->enter_accessor(w->data, var, &accessors[i]);
        walk_body(w, accessors[i].body, accessors[i].body_count, &accessors[i]);
        if (w->leave_accessor) w->leave_accessor(w->data, var, &accessors[i]);
    }
}

static void walk_clauses(const TcWalker *w, const AstIfConfigClause *clauses, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        for (uint32_t d = 0; d < clauses[i].decl_count; ++d) tc_walk_decl(w, clauses[i].decls[d]);
        walk_stmts(w, clauses[i].stmts, clauses[i].stmt_count);
    }
}

void tc_walk_pattern(const TcWalker *w, const AstPattern *p) {
    if (!p) return;
    switch (p->kind) {
        case PAT_VALUE_BINDING: tc_walk_pattern(w, p->as.binding.inner); break;
        case PAT_TUPLE:
            for (uint32_t i = 0; i < p->as.tuple.elem_count; ++i) tc_walk_pattern(w, p->as.tuple.elems[i].pat);
            break;
        case PAT_ENUM_CASE: tc_walk_pattern(w, p->as.enum_case.sub_pat); break;
        case PAT_OPTIONAL: tc_walk_pattern(w, p->as.optional.inner); break;
        case PAT_IS: tc_walk_pattern(w, p->as.is_pat.sub); break;
        case PAT_EXPR: tc_walk_expr(w, p->as.expr_pat.expr); break;
        default: break;
    }
}

void tc_walk_expr(const TcWalker *w, const AstExpr *e) {
    if (!e || (w->enter_expr && !w->enter_expr(w->data, e))) return;
    switch (e->kind) {
        case EXPR_STRING_INTERP:
            if (w->made && tc_replaced(w->made, e, NULL)) {
                tc_walk_expr(w, tc_replaced(w->made, e, NULL));
                break;
            }
            for (uint32_t i = 0; i < e->as.interp.part_count; ++i) tc_walk_expr(w, e->as.interp.parts[i]);
            break;
        case EXPR_MEMBER: tc_walk_expr(w, e->as.member.base); break;
        case EXPR_OPTIONAL_CHAIN: case EXPR_FORCE_UNWRAP: case EXPR_AWAIT: case EXPR_UNSAFE:
        case EXPR_CONSUME: case EXPR_COPY: case EXPR_EACH: case EXPR_REPEAT: case EXPR_INOUT:
            tc_walk_expr(w, e->as.unary.inner);
            break;
        case EXPR_CALL: case EXPR_SUBSCRIPT:
            tc_walk_expr(w, e->as.call.callee);
            walk_args(w, e->as.call.args, e->as.call.arg_count);
            walk_trailers(w, e->as.call.trailers, e->as.call.trailer_count);
            break;
        case EXPR_SPECIALIZE: tc_walk_expr(w, e->as.specialize.base); break;
        case EXPR_PREFIX: case EXPR_POSTFIX: case EXPR_BINARY: case EXPR_ASSIGN:
            tc_walk_expr(w, e->as.op_expr.lhs);
            tc_walk_expr(w, e->as.op_expr.rhs);
            break;
        case EXPR_TERNARY:
            tc_walk_expr(w, e->as.ternary.cond);
            tc_walk_expr(w, e->as.ternary.then_expr);
            tc_walk_expr(w, e->as.ternary.else_expr);
            break;
        case EXPR_CAST: tc_walk_expr(w, e->as.cast.expr); break;
        case EXPR_TRY: tc_walk_expr(w, e->as.try_expr.expr); break;
        case EXPR_CLOSURE:
            for (uint32_t i = 0; i < e->as.closure.capture_count; ++i)
                tc_walk_expr(w, e->as.closure.captures[i].init);
            walk_body(w, e->as.closure.body, e->as.closure.body_count, e);
            break;
        case EXPR_TUPLE: walk_args(w, e->as.tuple.elems, e->as.tuple.elem_count); break;
        case EXPR_ARRAY:
            for (uint32_t i = 0; i < e->as.array.elem_count; ++i) tc_walk_expr(w, e->as.array.elems[i]);
            break;
        case EXPR_DICT:
            for (uint32_t i = 0; i < e->as.dict.elem_count; ++i) {
                tc_walk_expr(w, e->as.dict.elems[i].key);
                tc_walk_expr(w, e->as.dict.elems[i].value);
            }
            break;
        case EXPR_KEYPATH:
            for (uint32_t i = 0; i < e->as.keypath.comp_count; ++i)
                if (e->as.keypath.comps[i].kind == KEYPATH_SUBSCRIPT)
                    walk_args(w, e->as.keypath.comps[i].args, e->as.keypath.comps[i].arg_count);
            break;
        case EXPR_POUND_EXPR:
            if (ast_is_expanded(e)) {
                tc_walk_expr(w, e->as.pound.expansion);
                break;
            }
            walk_args(w, e->as.pound.args, e->as.pound.arg_count);
            walk_trailers(w, e->as.pound.trailers, e->as.pound.trailer_count);
            break;
        case EXPR_IF: case EXPR_SWITCH: case EXPR_DO: tc_walk_stmt(w, e->as.stmt_expr.stmt); break;
        case EXPR_IF_CONFIG: tc_walk_expr(w, e->as.if_config.base); break;
        default: break;
    }
    if (w->leave_expr) w->leave_expr(w->data, e);
}

void tc_walk_stmt(const TcWalker *w, const AstStmt *s) {
    if (!s || (w->enter_stmt && !w->enter_stmt(w->data, s))) return;
    switch (s->kind) {
        case STMT_DECL: tc_walk_decl(w, s->as.decl); break;
        case STMT_EXPR: case STMT_RETURN: case STMT_THROW: tc_walk_expr(w, s->as.expr); break;
        case STMT_DEFER: walk_stmts(w, s->as.block.body, s->as.block.body_count); break;
        case STMT_IF: case STMT_GUARD:
            walk_conditions(w, s->as.if_stmt.conds, s->as.if_stmt.cond_count);
            walk_stmts(w, s->as.if_stmt.then_body, s->as.if_stmt.then_count);
            tc_walk_stmt(w, s->as.if_stmt.else_if);
            walk_stmts(w, s->as.if_stmt.else_body, s->as.if_stmt.else_count);
            break;
        case STMT_SWITCH:
            tc_walk_expr(w, s->as.switch_stmt.subject);
            for (uint32_t i = 0; i < s->as.switch_stmt.case_count; ++i) {
                const AstSwitchCase *c = &s->as.switch_stmt.cases[i];
                if (c->if_config || c->directive) continue;
                for (uint32_t k = 0; k < c->pattern_count; ++k) {
                    tc_walk_pattern(w, c->patterns[k]);
                    if (c->where_clauses) tc_walk_expr(w, c->where_clauses[k]);
                }
                walk_stmts(w, c->stmts, c->stmt_count);
            }
            break;
        case STMT_FOR_IN:
            tc_walk_expr(w, s->as.for_in.sequence);
            tc_walk_pattern(w, s->as.for_in.pattern);
            tc_walk_expr(w, s->as.for_in.where_expr);
            walk_stmts(w, s->as.for_in.body, s->as.for_in.body_count);
            break;
        case STMT_WHILE:
            walk_conditions(w, s->as.while_stmt.conds, s->as.while_stmt.cond_count);
            walk_stmts(w, s->as.while_stmt.body, s->as.while_stmt.body_count);
            break;
        case STMT_REPEAT_WHILE:
            walk_stmts(w, s->as.repeat_while.body, s->as.repeat_while.body_count);
            tc_walk_expr(w, s->as.repeat_while.cond);
            break;
        case STMT_DO:
            walk_stmts(w, s->as.do_stmt.body, s->as.do_stmt.body_count);
            for (uint32_t i = 0; i < s->as.do_stmt.catch_count; ++i) {
                const AstCatchClause *c = &s->as.do_stmt.catches[i];
                for (uint32_t k = 0; k < c->pattern_count; ++k) {
                    tc_walk_pattern(w, c->patterns[k]);
                    if (c->where_clauses) tc_walk_expr(w, c->where_clauses[k]);
                }
                walk_stmts(w, c->body, c->body_count);
            }
            break;
        case STMT_LABELED: tc_walk_stmt(w, s->as.labeled.stmt); break;
        case STMT_IF_CONFIG: walk_clauses(w, s->as.if_config.clauses, s->as.if_config.clause_count); break;
        default: break;
    }
    if (w->leave_stmt) w->leave_stmt(w->data, s);
}

void tc_walk_decl(const TcWalker *w, const AstDecl *d) {
    if (!d || (w->enter_decl && !w->enter_decl(w->data, d))) return;
    switch (d->kind) {
        case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM: case DECL_PROTOCOL:
        case DECL_EXTENSION:
            for (uint32_t i = 0; i < d->as.type_decl.member_count; ++i) tc_walk_decl(w, d->as.type_decl.members[i]);
            break;
        case DECL_ENUM_CASE:
            for (uint32_t i = 0; i < d->as.enum_case.elem_count; ++i) {
                const AstEnumCaseElem *el = &d->as.enum_case.elems[i];
                for (uint32_t k = 0; k < el->assoc_count; ++k) tc_walk_expr(w, el->assoc_params[k].default_val);
                tc_walk_expr(w, el->raw_value);
            }
            break;
        case DECL_FUNC: case DECL_INIT: case DECL_DEINIT: case DECL_SUBSCRIPT:
            for (uint32_t i = 0; i < d->as.func_decl.param_count; ++i)
                tc_walk_expr(w, d->as.func_decl.params[i].default_val);
            walk_body(w, d->as.func_decl.body, d->as.func_decl.body_count, d);
            walk_accessors(w, d, d->as.func_decl.accessors, d->as.func_decl.accessor_count);
            break;
        case DECL_VAR: case DECL_LET:
            for (uint32_t i = 0; i < d->as.var_decl.binding_count; ++i) {
                tc_walk_expr(w, d->as.var_decl.bindings[i].init);
                walk_accessors(w, d, d->as.var_decl.bindings[i].accessors, d->as.var_decl.bindings[i].accessor_count);
            }
            break;
        case DECL_POUND_EXPR: tc_walk_expr(w, d->as.pound_decl.expr); break;
        case DECL_IF_CONFIG: walk_clauses(w, d->as.if_config.clauses, d->as.if_config.clause_count); break;
        case DECL_STMT: tc_walk_stmt(w, d->as.stmt_decl.stmt); break;
        default: break;
    }
    if (w->leave_decl) w->leave_decl(w->data, d);
}
