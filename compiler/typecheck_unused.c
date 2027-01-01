#define _POSIX_C_SOURCE 200809L

#include "typecheck_internal.h"

/* Statements that do nothing: a function or a type that is only named, and storage that is assigned to itself. The stock
 * compiler refuses those. What it only warns about is not said here yet. */

static const AstExpr *bare(const AstExpr *e) {
    while (e && e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1 && !e->as.tuple.elems[0].label.len)
        e = e->as.tuple.elems[0].value;
    return e;
}

/* ---- x = x ---- */

/* The storage of this property is in the object or value itself: neither a getter, `lazy` nor a wrapper stands in between. */
static bool is_stored(const TcContext *ctx, const TcDeclRef *ref) {
    if (ref->origin != TC_ORIGIN_SOURCE || !ref->declaration || ref->is_static || !ref->owner_type || ref->owner_type > ctx->typedef_count) return false;
    const TcTypeDef *td = &ctx->typedefs[ref->owner_type - 1u];
    for (uint32_t i = 0; i < td->member_count; ++i) {
        const TcMemberDef *m = &td->members[i];
        if (m->ast_decl == ref->declaration && !m->is_static && sv_eq(m->name, ref->name))
            return !m->is_computed && !m->wrapping && !(m->ast_decl->mods & MOD_LAZY);
    }
    return false;
}

static bool same_variable(const TcDeclRef *a, const TcDeclRef *b) {
    return a && b && a->kind == TC_REF_VAR && b->kind == TC_REF_VAR && a->binding && a->binding == b->binding;
}

/* The value of this type is not converted to a superclass before the property is found in it. */
static bool declares(TcContext *ctx, TcType *type, const TcDeclRef *property) {
    return type && tc_get_type_def_for_type(ctx, tc_unwrap_alias(ctx, tc_resolve(ctx, type))) + 1u == property->owner_type;
}

/* Both are members of `self`, written or left out, or of the same variable. */
static bool same_owner(TcContext *ctx, const AstExpr *a, const TcDeclRef *ra, const AstExpr *b, const TcDeclRef *rb) {
    const AstExpr *base_a = a->kind == EXPR_MEMBER ? bare(a->as.member.base) : NULL;
    const AstExpr *base_b = b->kind == EXPR_MEMBER ? bare(b->as.member.base) : NULL;
    const bool self_a = base_a ? base_a->kind == EXPR_SELF : a->kind == EXPR_IDENT && ra->implicit_self;
    const bool self_b = base_b ? base_b->kind == EXPR_SELF : b->kind == EXPR_IDENT && rb->implicit_self;
    if (self_a || self_b) return self_a && self_b && ctx->cur_owner_idx + 1u == ra->owner_type;
    return base_a && base_b && base_a->kind == EXPR_IDENT && base_b->kind == EXPR_IDENT &&
           same_variable(tc_expr_decl(ctx, base_a), tc_expr_decl(ctx, base_b)) && declares(ctx, tc_expr_type(ctx, base_a), ra);
}

void tc_check_self_assignment(TcContext *ctx, const AstExpr *assignment) {
    const AstExpr *to = bare(assignment->as.op_expr.lhs), *from = bare(assignment->as.op_expr.rhs);
    if (ctx->silent || ctx->in_closure || !to || !from) return;     /* measured: nothing is said inside a closure */
    const char *what = NULL;
    if (to->kind == EXPR_SELF && from->kind == EXPR_SELF) {
        what = "variable";
    } else {
        const TcDeclRef *a = tc_expr_decl(ctx, to), *b = tc_expr_decl(ctx, from);
        if (!a || !b) return;
        if (to->kind == EXPR_IDENT && from->kind == EXPR_IDENT && same_variable(a, b)) what = "variable";
        else if (a->kind == TC_REF_PROPERTY && b->kind == TC_REF_PROPERTY && a->declaration == b->declaration &&
                 sv_eq(a->name, b->name) && is_stored(ctx, a) && same_owner(ctx, to, a, from, b)) what = "property";
    }
    if (what) tc_diag_emit(ctx, TC_DIAG_ERROR, assignment->loc, "assigning a %s to itself", what);
}

/* ---- A name alone ---- */

static bool is_discardable(const TcContext *ctx, const AstExpr *call) {
    const TcDeclRef *ref = tc_expr_decl(ctx, call);
    if (!ref && call->kind == EXPR_CALL) ref = tc_expr_decl(ctx, call->as.call.callee);
    const AstDecl *d = ref ? ref->declaration : NULL;
    if (!d) return true;                                      /* nothing is said about a function that is not known */
    for (uint32_t i = 0; i < d->attrs.count; ++i) if (sv_eq_cstr(d->attrs.items[i].name, "@discardableResult")) return true;
    return false;
}

/* Neither suspension nor a throwing call changes which declaration supplied the result. */
static const AstExpr *without_effects(const AstExpr *e) {
    for (e = bare(e); e;) {
        if (e->kind == EXPR_AWAIT) e = bare(e->as.unary.inner);
        else if (e->kind == EXPR_TRY && !sv_eq_cstr(e->as.try_expr.qualifier, "?")) e = bare(e->as.try_expr.expr);
        else break;
    }
    return e;
}

static SrcLoc start_of(const AstExpr *e) {
    for (;;) {
        if (e->kind == EXPR_MEMBER && e->as.member.base) e = e->as.member.base;
        else if (e->kind == EXPR_CALL || e->kind == EXPR_SUBSCRIPT) e = e->as.call.callee;
        else if (e->kind == EXPR_SPECIALIZE) e = e->as.specialize.base;
        else if (e->kind == EXPR_OPTIONAL_CHAIN) e = e->as.unary.inner;
        else return e->loc;
    }
}

/* A call stands where the name of the function does; `T.method(value)` where it begins. */
static SrcLoc place_of(TcContext *ctx, const AstExpr *e) {
    while (e->kind == EXPR_CALL) {
        const AstExpr *callee = bare(e->as.call.callee);
        if (callee->kind == EXPR_MEMBER && callee->as.member.base && tc_names_type(ctx, callee->as.member.base)) {
            const TcDeclRef *ref = tc_expr_decl(ctx, callee);
            if (ref && ref->kind == TC_REF_METHOD && !ref->is_static) return start_of(callee);
        }
        e = callee;
    }
    return e->kind == EXPR_MEMBER && e->as.member.member.loc.line ? e->as.member.member.loc : e->loc;
}

/* A variable, or a part of one, that could be written here. The stock compiler only warns about those. */
static bool is_variable(TcContext *ctx, const AstExpr *e) {
    if (e->kind != EXPR_IDENT && e->kind != EXPR_MEMBER && e->kind != EXPR_SUBSCRIPT) return false;
    const TcDeclRef *ref = tc_expr_decl(ctx, e);
    if (!ref && e->kind != EXPR_SUBSCRIPT) return true;       /* what is not known is not refused */
    if (ref && (ref->kind == TC_REF_FUNC || ref->kind == TC_REF_METHOD || ref->kind == TC_REF_INIT || ref->kind == TC_REF_CASE)) return false;
    const bool failed = ctx->spec_had_error;
    ctx->silent = true;
    const bool yes = tc_check_place(ctx, e, TC_PLACE_SET, e->loc);
    ctx->silent = false;
    ctx->spec_had_error = failed;
    return yes;
}

/* `e` stands as a statement and nobody takes its value. */
void tc_check_ignored(TcContext *ctx, const AstExpr *e) {
    const AstExpr *inner = without_effects(e);
    if (ctx->silent || !inner || inner->kind == EXPR_ASSIGN) return;
    TcType *type = tc_expr_type(ctx, inner);
    type = type ? tc_unwrap_alias(ctx, tc_resolve(ctx, type)) : NULL;
    if (!type) return;
    if (type->kind == TC_TY_METATYPE && tc_names_type(ctx, inner)) {
        tc_diag_emit(ctx, TC_DIAG_ERROR, start_of(inner), "expected member name or initializer call after type name");
        return;
    }
    if (type->kind != TC_TY_FUNC) return;
    if (inner->kind == EXPR_CLOSURE) {
        tc_diag_emit(ctx, TC_DIAG_ERROR, inner->loc, "closure expression is unused");
        return;
    }
    if ((inner->kind == EXPR_CALL && is_discardable(ctx, inner)) || is_variable(ctx, inner)) return;
    tc_diag_emit(ctx, TC_DIAG_ERROR, place_of(ctx, inner), "function is unused");
}
