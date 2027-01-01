/*
 * typecheck_interp.c: interpolated strings. "a\(x)" means a block that makes a value to collect the pieces, calls
 * appendLiteral and appendInterpolation on it, and makes the string of it. That block is checked as if it were written
 * there, so that overloads, labels, defaults and extensions of the program count as they do in every other call.
 */
#include "typecheck_internal.h"

static const char by_interpolation[] = "ExpressibleByStringInterpolation";

bool tc_takes_interpolation(TcContext *ctx, TcType *type) {
    if (type->kind == TC_TY_GEN_PARAM) return tc_gen_param_satisfies_proto(ctx, type, by_interpolation);
    if (type->kind == TC_TY_PRIM) return tc_prim_conforms(type->as.prim, sv_from_cstr(by_interpolation));
    uint32_t tid = type->kind == TC_TY_NOMINAL ? tc_get_type_def_for_type(ctx, type) : TC_NO_INDEX;
    return tid != TC_NO_INDEX && ctx->typedefs[tid].kind != TC_NOM_PROTOCOL &&
           (ctx->opts.image ? tc_check_type_conforms(ctx, type, sv_from_cstr(by_interpolation), 0)
                            : tc_extended_conforms(ctx, tid, sv_from_cstr(by_interpolation)));
}

/* The type of the literal: what the place wants if a literal like this can be one, else String. */
static TcType *literal_type(TcContext *ctx, TcType *expected) {
    if (!expected) return tc_mk_string(ctx);
    TcType *own = tc_unwrap_alias(ctx, tc_resolve(ctx, expected));
    while (own->kind == TC_TY_OPTIONAL) own = tc_unwrap_alias(ctx, tc_resolve(ctx, own->as.inner));
    return tc_takes_interpolation(ctx, own) ? own : tc_mk_string(ctx);
}

static bool is_string(TcContext *ctx, TcType *t) {
    int32_t cost = 0;
    uint32_t mark = tc_trail_mark(ctx);
    bool same = tc_unify(ctx, t, tc_mk_string(ctx), &cost);
    tc_trail_rollback(ctx, mark);
    return same;
}

/* The parser makes a call of `\(x, k: 1)`, at the place of its first argument. */
static const AstExpr *argument_list(const AstExpr *part) {
    if (part->kind != EXPR_CALL || !part->as.call.arg_count || part->as.call.trailer_count) return NULL;
    const AstExpr *callee = part->as.call.callee;
    return callee->kind == EXPR_IDENT && callee->loc.offset == part->as.call.args[0].loc.offset ? part : NULL;
}

static bool has_argument_list(const AstExpr *e) {
    for (uint32_t i = 1; i < e->as.interp.part_count; i += 2)
        if (argument_list(e->as.interp.parts[i])) return true;
    return false;
}

/* The parts for themselves: enough for a trial, and all there is when the calls are not known. */
static void check_parts(TcContext *ctx, const AstExpr *e, bool custom) {
    for (uint32_t i = 0; i < e->as.interp.part_count; i++) {
        const AstExpr *part = e->as.interp.parts[i], *list = argument_list(part);
        for (uint32_t k = 0; k < (list ? list->as.call.arg_count : 1u); ++k) {
            const AstExpr *value = list ? list->as.call.args[k].value : part;
            (void)tc_check_expr(ctx, value, custom && tc_awaits_context(value, 0) ? tc_mk_error(ctx) : NULL, false);
        }
    }
}

AstExpr *tc_type_callee(TcContext *ctx, const AstExpr *e, TcType *type) {
    AstExpr *callee = ARENA_ALLOC(&ctx->arena, AstExpr);
    callee->kind = EXPR_TYPE;
    callee->loc = e->loc;
    tc_ensure_expr_slot(ctx, callee)->val = tc_mk_meta(ctx, type);
    return callee;
}

static AstExpr *make_tree(TcContext *ctx, const AstExpr *e, TcType *type, const char **why) {
    *why = "the type of an interpolated string is not known";
    if (tc_type_has_unknown(ctx, type, 0) || tc_type_has_variable(ctx, type, 0)) return NULL;
    TcType *collects = tc_project_type(ctx, type, sv_from_cstr("StringInterpolation"));
    *why = "the type that collects the pieces of a string is not known";
    if (!collects || tc_type_has_unknown(ctx, collects, 0) || tc_type_has_variable(ctx, collects, 0)) return NULL;
    *why = "the pieces of an interpolated string could not be read";
    return ctx->opts.interpolate(ctx->opts.interpolate_data, &ctx->arena, e, tc_type_callee(ctx, e, collects),
                                 tc_type_callee(ctx, e, type));
}

TcAround tc_set_aside(TcContext *ctx) {
    TcAround a = {ctx->settled, ctx->tried, ctx->current_expr, ctx->building, ctx->closure_use, ctx->in_implicit_chain_base};
    ctx->settled = NULL;
    ctx->tried = NULL;
    ctx->building = NULL;
    ctx->closure_use = (TcClosureUse){0};
    ctx->in_implicit_chain_base = false;
    return a;
}

void tc_take_back(TcContext *ctx, const TcAround *a) {
    ctx->settled = a->settled;
    ctx->tried = a->tried;
    ctx->current_expr = a->current;
    ctx->building = a->building;
    ctx->closure_use = a->closure_use;
    ctx->in_implicit_chain_base = a->chain_base;
}

/* Every statement is settled before the next one, the value last. */
static TcType *check_tree(TcContext *ctx, const AstExpr *tree) {
    AstStmt *const *body = tree->as.stmt_expr.stmt->as.do_stmt.body;
    const uint32_t count = tree->as.stmt_expr.stmt->as.do_stmt.body_count;
    TcAround around = tc_set_aside(ctx);
    tc_push_scope(ctx);
    for (uint32_t i = 0; i + 1 < count; ++i) {
        uint32_t first = ctx->deferred_count;
        tc_check_stmt(ctx, body[i]);
        tc_finish_literals(ctx, first);
    }
    TcType *type = tc_check_expr(ctx, body[count - 1]->as.expr, NULL, false);
    tc_pop_scope(ctx);
    tc_take_back(ctx, &around);
    return type;
}

static const char still_open[] = "the type of a value in a string is still open where the string stands";

/* An overload that was chosen for a type that the rest of the statement still decides could be the wrong one. */
static const char *undecided_part(TcContext *ctx, const AstExpr *e) {
    for (uint32_t i = 1; i < e->as.interp.part_count; i += 2) {
        const AstExpr *part = e->as.interp.parts[i], *list = argument_list(part);
        for (uint32_t k = 0; k < (list ? list->as.call.arg_count : 1u); ++k) {
            const AstExpr *value = list ? list->as.call.args[k].value : part;
            TcType *t = tc_expr_type(ctx, value);
            if (!t && value->kind == EXPR_TUPLE && !value->as.tuple.elem_count) continue;       /* `\()` */
            if (!t || tc_type_has_unknown(ctx, t, 0)) return "the type of a value in a string is not known";
            if (tc_type_has_variable(ctx, t, 0)) return still_open;
        }
    }
    return NULL;
}

/* Measured: the pieces of a string are looked at when the statement around it has settled everything else, its
 * literals too: in `[1, 2].map { "\($0)" }` each one is an Int. */
void tc_check_after_statement(TcContext *ctx, const AstExpr *e, TcType *type) {
    tc_record_deferred_lit(ctx, 0, e->loc);
    TcDeferredLit *lit = &ctx->deferred_lits[ctx->deferred_count - 1u];
    lit->string = e;
    lit->type = type;
    lit->self_type = ctx->cur_self_type;
    lit->owner = ctx->cur_owner_idx;
    /* What is declared later in the same scopes is no name for it. */
    TcScope **end = &lit->scope;
    for (const TcScope *s = ctx->cur_scope; s; s = s->parent) {
        if (s == &ctx->global_scope) { *end = &ctx->global_scope; break; }
        TcScope *copy = ARENA_ALLOC(&ctx->arena, TcScope);
        *copy = *s;
        copy->parent = NULL;
        *end = copy;
        end = &copy->parent;
    }
    TcExprMapSlot *slot = tc_ensure_expr_slot(ctx, e);
    slot->replaced = NULL;
    slot->replaced_why = still_open;
}

typedef struct Names {
    TcContext *ctx;
    bool open;
} Names;

static bool find_open(void *data, const AstExpr *e) {
    Names *n = data;
    const TcSymbol *s = e->kind == EXPR_IDENT ? tc_lookup_var_only(n->ctx, e->as.ident.name) : NULL;
    n->open = n->open || (s && s->type && tc_type_has_variable(n->ctx, s->type, 0));
    return !n->open;
}

/* A value of the string has a type that something around it still decides. */
static bool names_open(TcContext *ctx, const AstExpr *e) {
    Names n = {ctx, false};
    const TcWalker w = {.data = &n, .enter_expr = find_open};
    for (uint32_t i = 1; i < e->as.interp.part_count && !n.open; i += 2) tc_walk_expr(&w, e->as.interp.parts[i]);
    return n.open;
}

static void build_string(TcContext *ctx, const AstExpr *e, const AstExpr *tree, TcType *type) {
    const int32_t cost = ctx->spec_cost;
    TcType *made = check_tree(ctx, tree);
    ctx->spec_cost = cost;          /* which piece takes which call says nothing about the calls around the string */
    if (ctx->silent) return;
    int32_t none = 0;
    const char *why = undecided_part(ctx, e);
    if (!why && !tc_unify(ctx, made, type, &none)) why = "the calls that build a string give another type";
    TcExprMapSlot *slot = tc_ensure_expr_slot(ctx, e);
    slot->replaced = why ? NULL : tree;
    slot->replaced_why = why;
    if (!why) tc_set_expr_type(ctx, tree, type);
}

bool tc_finish_interpolation(TcContext *ctx, const AstExpr *e, TcType *type) {
    if (names_open(ctx, e)) return false;
    const char *why;
    const AstExpr *tree = make_tree(ctx, e, type, &why);
    if (tree) build_string(ctx, e, tree, type);
    return true;
}

TcType *tc_check_interpolation(TcContext *ctx, const AstExpr *e, TcType *expected) {
    if (expected && tc_resolve(ctx, expected)->kind == TC_TY_ERROR && has_argument_list(e)) {
        /* `\(x, privacy: .public)`: which type has such a piece is not known here, but it is not String. */
        check_parts(ctx, e, true);
        if (!ctx->silent) {
            TcExprMapSlot *slot = tc_ensure_expr_slot(ctx, e);
            slot->replaced = NULL;
            slot->replaced_why = "the type of an interpolated string is not known";
        }
        return tc_mk_unknown(ctx);
    }
    TcType *type = literal_type(ctx, expected);
    const bool custom = !is_string(ctx, type);
    if (custom) ctx->spec_cost += 2;
    /* Whether a String takes a value never depends on the value: without labels there is a call for each. */
    if (ctx->silent && !custom && !has_argument_list(e)) {
        check_parts(ctx, e, false);
        return type;
    }
    const char *why;
    const AstExpr *tree = make_tree(ctx, e, type, &why);
    if (!tree) {
        check_parts(ctx, e, custom);
        if (ctx->silent) return type;
        /* A member after this literal can still bind the generic arguments of the
         * interpolated type. Build its collector once the statement is solved. */
        if (custom && tc_type_has_variable(ctx, type, 0)) tc_check_after_statement(ctx, e, type);
        TcExprMapSlot *slot = tc_ensure_expr_slot(ctx, e);
        slot->replaced = NULL;
        slot->replaced_why = why;
        return type;
    }
    if (!ctx->silent && names_open(ctx, e)) tc_check_after_statement(ctx, e, type);
    else build_string(ctx, e, tree, type);
    return type;
}

/* How far a declaration can be seen; 2 where nothing is written. */
static uint32_t seen_from(uint64_t mods) {
    return mods & (MOD_PUBLIC | MOD_OPEN) ? 4 : mods & MOD_PACKAGE ? 3 : mods & MOD_FILEPRIVATE ? 1 : mods & MOD_PRIVATE ? 0 : 2;
}

static bool is_discardable(const AstDecl *d) {
    for (uint32_t i = 0; i < d->attrs.count; ++i) {
        StrView name = d->attrs.items[i].name;
        if (name.len && name.ptr[0] == '@') name = sv_make(name.ptr + 1, name.len - 1);
        if (sv_eq_cstr(name, "discardableResult")) return true;
    }
    return false;
}

/* Whether the literal can call it: nobody has to use what it gives, and it is seen wherever the type is. */
static bool collects_value(TcContext *ctx, const TcTypeDef *td, const TcMemberDef *m) {
    if (m->kind != TC_MEM_FUNC) return false;
    if (!m->ast_decl) return true;                      /* of a library, whose compiler looked at it */
    const TcType *result = m->ret_type ? tc_unwrap_alias(ctx, tc_resolve(ctx, m->ret_type)) : NULL;
    const bool gives = result && !(result->kind == TC_TY_TUPLE && !result->as.tuple.count) &&
                       !(result->kind == TC_TY_PRIM && result->as.prim == TC_PRIM_VOID);
    if (gives && !is_discardable(m->ast_decl)) return false;
    const uint64_t written = MOD_PUBLIC | MOD_OPEN | MOD_PACKAGE | MOD_INTERNAL | MOD_FILEPRIVATE | MOD_PRIVATE;
    if (td->parent) return true;                        /* the type around it can hide more */
    if (!(m->ast_decl->mods & written)) {
        /* An extension can say it for all that is in it. */
        bool inside = false;
        for (uint32_t i = 0; i < td->ast_decl->as.type_decl.member_count; ++i)
            inside |= td->ast_decl->as.type_decl.members[i] == m->ast_decl;
        if (!inside) return true;
    }
    uint32_t type = seen_from(td->ast_decl->mods);
    if (!type) type = 1;                                /* private in a file is the whole file */
    return seen_from(m->ast_decl->mods) >= type;
}

/* A type that collects pieces needs a method for the values, which no requirement of its protocol says. */
void tc_check_collects_values(TcContext *ctx, uint32_t tid) {
    enum { ENOUGH = 64 };
    const TcTypeDef *td = &ctx->typedefs[tid];
    if (!ctx->opts.image || td->kind == TC_NOM_PROTOCOL || td->kind == TC_NOM_TYPEALIAS || !td->ast_decl ||
        !tc_extended_conforms(ctx, tid, sv_from_cstr("StringInterpolationProtocol"))) return;
    TcMemberDef found[ENOUGH];
    const uint32_t n = tc_collect_members_rec(ctx, tid, sv_from_cstr("appendInterpolation"), false, true, found, ENOUGH, 0);
    for (uint32_t i = 0; i < n; ++i)
        if (collects_value(ctx, &ctx->typedefs[tid], &found[i])) return;
    tc_diag_emit(ctx, TC_DIAG_ERROR, ctx->typedefs[tid].ast_decl->as.type_decl.name.loc,
                 "type conforming to 'StringInterpolationProtocol' does not implement a valid 'appendInterpolation' method");
}
