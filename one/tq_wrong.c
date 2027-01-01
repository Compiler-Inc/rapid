/* tq_wrong.c: errors of a body that the checker does not see: hidden members that are used, types where a value is wanted,
 * characters with more than one of them, cases of another enum. */
#include "ck.h"
#include "tq_checker.h"

#define TEXT(s) (int)(s).len, (s).ptr

static SrcLoc name_loc(const AstExpr *e) { return e->kind == EXPR_MEMBER && e->as.member.member.loc.line ? e->as.member.member.loc : e->loc; }

/* The declaration of this file that `place` belongs to; NULL in the body of a library function. */
static const Dcl *owner_here(TqFile *f, const TqPlace *place) {
    const Dcl *owner = f->cx->file == ONE_NO_FILE ? NULL : tq_place_owner(f, place);
    return owner && (owner->file == f->cx->file || owner->kind == DCL_MODULE) ? owner : NULL;
}

/* ---- Characters ---- */

/* Known without the rules of Unicode: a plain literal in ASCII. */
static bool is_one_character(StrView lit) {
    if (lit.len < 2 || lit.ptr[0] != '"' || lit.ptr[lit.len - 1] != '"' || (lit.len >= 6 && lit.ptr[1] == '"')) return true;
    for (uint32_t i = 1; i + 1 < lit.len; i++)
        if ((unsigned char)lit.ptr[i] >= 0x80 || lit.ptr[i] == '\\') return true;
    return lit.len == 3;
}

static void check_character(TqFile *f, const TqNode *n) {
    const TqLiteral *l = n->literal;
    const Conf *conf;
    if (n->expr->kind != EXPR_STRING || !l || !ty_known(l->raw) || is_one_character(n->expr->as.lit)) return;
    const Dcl *by_string = dcl_known(f->cx, DCL_K_BY_STRING);
    if (!by_string || ty_conforms(f->cx, l->raw, by_string, tq_place_sig(f, n->place), &conf) != TY_NO) return;
    const char *type = ck_type_text(f->cx, l->type);
    const AstExpr *above = n->parent ? n->parent->expr : NULL;
    switch (n->role) {
        case TQ_ROLE_ARG:
            if (above && above->kind == EXPR_BINARY && sv_eq_cstr(above->as.op_expr.op, "~=")) {
                (void)ck_error(f->cx, n->expr->loc, "cannot_match_expr_pattern_with_value", "expression pattern of type 'String' cannot match values of type '%s'", type);
                return;
            }
            if (above && above->kind == EXPR_BINARY) {
                const bool left = n->index == 0;
                (void)ck_error(f->cx, n->expr->loc, "cannot_apply_binop_to_args", "binary operator '%.*s' cannot be applied to operands of type '%s' and '%s'",
                               TEXT(above->as.op_expr.op), left ? "String" : type, left ? type : "String");
                return;
            }
            (void)ck_error(f->cx, n->expr->loc, "cannot_convert_argument_value", "cannot convert value of type 'String' to expected argument type '%s'", type);
            return;
        case TQ_ROLE_RESULT:
            (void)ck_error(f->cx, n->expr->loc, "cannot_convert_to_return_type", "cannot convert return expression of type 'String' to return type '%s'", type);
            return;
        case TQ_ROLE_ASSIGNED:
            (void)ck_error(f->cx, n->expr->loc, "cannot_convert_assign", "cannot assign value of type 'String' to type '%s'", type);
            return;
        case TQ_ROLE_ELEMENT:
            (void)ck_error(f->cx, n->expr->loc, "cannot_convert_array_element", "cannot convert value of type 'String' to expected element type '%s'", type);
            return;
        default:
            (void)ck_error(f->cx, n->expr->loc, "cannot_convert_initializer_value", "cannot convert value of type 'String' to specified type '%s'", type);
            return;
    }
}

/* ---- Inits ---- */

/* `P()` for a protocol, and what one init may call on self or super. */
static void check_init_call(TqFile *f, const TqNode *n, const Dcl *callee, const Dcl *owner) {
    const AstExpr *e = n->expr->kind == EXPR_CALL ? tq_strip(n->expr->as.call.callee) : NULL, *on = NULL;
    if (!e) return;
    if (e->kind == EXPR_MEMBER && sv_eq_cstr(e->as.member.member.name, "init")) on = tq_strip(e->as.member.base);
    const Dcl *of = dcl_nominal(f->cx, callee);
    const AstExpr *named = on ? on : e;
    const TcDeclRef *type = tc_expr_decl(f->mod->tc, named);
    const StrView written = named->kind == EXPR_IDENT ? named->as.ident.name : named->kind == EXPR_MEMBER ? named->as.member.member.name : sv_empty();
    /* A type parameter can shadow the protocol that supplies its initializer. */
    const Ty *base = n->call->callee.base_type;
    if (type && type->kind == TC_REF_TYPE && of && of->kind == DCL_PROTOCOL && sv_eq(of->name, written) &&
        (ty_is(base, TY_METATYPE) || ty_is(base, TY_EXIST_META)) && ty_is(base->as.inner, TY_EXIST)) {
        (void)ck_error(f->cx, e->loc, "construct_protocol_by_name", "type 'any %.*s' cannot be instantiated", TEXT(of->name));
        return;
    }
    if (!on || (on->kind != EXPR_SELF && on->kind != EXPR_SUPER) || owner->kind != DCL_INIT || n->place->closure || !owner->ast || !of) return;
    if (on->kind == EXPR_SUPER && of->kind == DCL_CLASS && callee->flags & DCL_F_CONVENIENCE)
        (void)ck_error(f->cx, on->loc, "chain_convenience_init", "must call a designated initializer of the superclass '%.*s'", TEXT(of->name));
    if (on->kind == EXPR_SELF && dcl_nominal(f->cx, owner)->kind == DCL_CLASS && !(owner->flags & DCL_F_CONVENIENCE) && ck_is_written(f->cx, owner))
        (void)ck_error(f->cx, ck_loc(f->cx, owner), "delegating_designated_init",
                       "designated initializer for '%.*s' cannot delegate (with 'self.init'); did you mean this to be a convenience initializer?", TEXT(of->name));
    const bool forced = n->parent && n->parent->expr->kind == EXPR_FORCE_UNWRAP;
    if (callee->flags & DCL_F_FAILABLE && callee->ast && sv_eq_cstr(callee->ast->as.func_decl.failable, "?") && !(owner->flags & DCL_F_FAILABLE) && !forced)
        (void)ck_error(f->cx, on->loc, "delegate_chain_nonoptional_to_optional", "a non-failable initializer cannot %s to failable initializer '%s' written with 'init?'",
                       on->kind == EXPR_SELF ? "delegate" : "chain", ck_name(f->cx, callee));
}

/* ---- Uses ---- */

static void check_use(TqFile *f, const Dcl *d, const Dcl *from, SrcLoc loc) {
    if (ck_use(f->cx, d, from, f->cx->file, loc)) (void)ck_check_available(f->cx, d, from, loc);
}

/* Lookup leaves out what is hidden as long as it finds something else. */
void tq_check_use(TqFile *f, const TqNode *n) {
    const Dcl *from = owner_here(f, n->place);
    if (!from) return;
    if (n->ref && n->ref->decl) check_use(f, n->ref->decl, from, name_loc(n->expr));
    /* The name of the callee is an expression of its own, but not that of an init or a subscript. */
    const Dcl *callee = n->call ? n->call->callee.decl : NULL;
    if (callee && (callee->kind == DCL_INIT || callee->kind == DCL_SUBSCRIPT)) check_use(f, callee, from, n->expr->loc);
    for (uint32_t i = 0; n->key_path && i < n->key_path->part_count; ++i) {
        const Dcl *part = n->key_path->parts[i].ref.decl;
        if (part) check_use(f, part, from, n->expr->loc);
    }
    check_character(f, n);
    if (callee && callee->kind == DCL_INIT) check_init_call(f, n, callee, from);
}

static bool is_metatype(const TqFile *f, const AstExpr *e) {
    const TcType *t = tc_expr_type(f->mod->tc, e);
    return t && t->kind == TC_TY_METATYPE;
}

/* `let t = S`: the places that take a value and no other form of a type. `[S]()` and `(S, S).self` are types as a whole. */
static bool wants_value(const TqFile *f, const TqNode *n) {
    const TqNode *up = n->parent;
    switch (n->role) {
        case TQ_ROLE_BINDING: case TQ_ROLE_RESULT: case TQ_ROLE_ASSIGNED: return true;
        case TQ_ROLE_ARG: return up && up->expr->kind == EXPR_CALL;
        case TQ_ROLE_ELEMENT: case TQ_ROLE_TUPLE: return up && !up->in_type && !is_metatype(f, up->expr) && tc_expr_type(f->mod->tc, up->expr) && wants_value(f, up);
        default: return false;
    }
}

/* A type that is written like a value. */
void tq_check_type_use(TqFile *f, TqNode *n) {
    const AstExpr *e = n->expr;
    if (n->var || !is_metatype(f, e)) return;
    const Dcl *from = owner_here(f, n->place);
    /* An alias can impose requirements that disappear in its expansion. */
    if (from && e->kind == EXPR_SPECIALIZE) {
        const TcDeclRef *base = tc_expr_decl(f->mod->tc, e->as.specialize.base);
        if (base && base->kind == TC_REF_TYPE && base->declaration && base->declaration->kind == DECL_TYPEALIAS) {
            const AstType *written = tq_written_type(f, e);
            const Dcl *alias = tq_source_decl(f, base->declaration, base->name);
            if (alias && alias->kind == DCL_TYPEALIAS && written && written->kind == TYPE_NAMED)
                ck_check_arguments(f->cx, written, alias, from);
        }
    }
    if (from && !n->in_type && (e->kind == EXPR_ARRAY || e->kind == EXPR_DICT || e->kind == EXPR_SPECIALIZE) && wants_value(f, n))
        (void)ck_error(f->cx, e->loc, "value_of_metatype_type", "expected member name or initializer call after type name");
    if (e->kind != EXPR_MEMBER && e->kind != EXPR_IDENT) return;
    const TcType *checked = tc_expr_type(f->mod->tc, e);
    const Ty *t = from ? tq_type_of(f, checked, n->place) : NULL;
    const Dcl *d = ty_is(t, TY_METATYPE) ? ty_decl(t->as.inner) : NULL;
    const StrView name = e->kind == EXPR_MEMBER ? e->as.member.member.name : e->as.ident.name;
    if (d && sv_eq(d->name, name)) check_use(f, d, from, name_loc(e));
    const TcDeclRef *ref = tc_expr_decl(f->mod->tc, e);
    if (from && ref && ref->kind == TC_REF_TYPE && sv_eq(ref->name, name) && !n->in_type && wants_value(f, n))
        (void)ck_error(f->cx, e->loc, "value_of_metatype_type", "expected member name or initializer call after type name");
}

/* The enum whose case the pattern names, NULL if it says `.a` or is something else. */
static const Dcl *named_enum(TqFile *f, const TqPatternRec *p) {
    const AstPattern *x = p->pattern;
    if (x->kind == PAT_ENUM_CASE) {
        if (p->match) return NULL;
        const Ty *named = x->as.enum_case.type ? tq_resolve(f, x->as.enum_case.type, p->place) : NULL;
        return named ? ty_decl(named) : NULL;
    }
    const AstExpr *e = x->kind == PAT_EXPR && !p->match && !p->binds ? tq_strip(x->as.expr_pat.expr) : NULL;
    if (!e || e->kind != EXPR_MEMBER) return NULL;
    const Dcl *named = tq_pattern_case_of(f, p);
    return named ? named->parent : NULL;
}

/* `case F.b` for a value of another enum. */
void tq_check_pattern(TqFile *f, const TqPatternRec *p) {
    const AstPattern *x = p->pattern;
    const Dcl *from = owner_here(f, p->place), *want = from ? named_enum(f, p) : NULL;
    const Ty *value = want ? tq_pattern_ty(f, p) : NULL;
    const Dcl *have = value ? ty_decl(value) : NULL;
    if (!have || !want || have == want || (have->kind != DCL_ENUM && have->kind != DCL_STRUCT) || want->kind != DCL_ENUM) return;
    if (dcl_is_known(f->cx, want, DCL_K_OPTIONAL)) return;
    (void)ck_error(f->cx, x->loc, "cannot_match_value_with_pattern", "pattern of type '%.*s' cannot match '%s'", TEXT(want->name), ck_type_text(f->cx, value));
}

/* The checker was silent about something of this expression. */
void tq_check_unanswered(TqFile *f, const TqNode *n) {
    const Dcl *from = owner_here(f, n->place);
    const TcDeclRef *ref = n->expr->kind == EXPR_IDENT && !n->var ? tc_expr_decl(f->mod->tc, n->expr) : NULL;
    if (from && n->expr->kind == EXPR_IDENT && !n->var && (!ref || ref->kind == TC_REF_NONE)) ck_unfound(f->cx, n->expr, from, n->place->closure != NULL);
}
