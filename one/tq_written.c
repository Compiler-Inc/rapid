/*
 * tq_written.c: the type that an expression names, as it stands in the source.
 *
 * `G<Int>.In`, `[T]`, `K?`, `(A, b: B)`, `P & Q` and `(any P).Type` parse as names, literals and operators. Here they
 * become the type syntax again, which the declarations resolve like any other written type: with aliases, the types
 * around a type, and every word of a function type.
 */
#include "tq_checker.h"

static AstType *syntax(TqFile *f, const AstExpr *e, bool allow_placeholder);

static AstType *make(TqFile *f, AstTypeKind kind, const AstExpr *e) {
    AstType *t = ONE_NEW(f->cx->arena, AstType);
    t->kind = kind;
    t->loc = e->loc;
    return t;
}

static AstType *around(TqFile *f, AstTypeKind kind, const AstExpr *e, const AstExpr *inner) {
    AstType *of = syntax(f, inner, true);
    if (!of) return NULL;
    AstType *t = make(f, kind, e);
    t->as.unary.inner = of;
    return t;
}

/* A type of a library is one that the checker found. What has no module, a generic parameter, is found by its name. */
static AstType *known_as(TqFile *f, AstType *t, const TcDeclRef *d) {
    if (d->kind != TC_REF_TYPE || d->declaration || !d->owner_module.len) return t;
    const char *module = one_printf(f->cx->scratch, "%.*s", (int)d->owner_module.len, d->owner_module.ptr);
    const char *path = one_printf(f->cx->scratch, "%.*s%s%.*s", (int)d->owner_name.len, d->owner_name.ptr,
                                  d->owner_name.len ? "." : "", (int)d->name.len, d->name.ptr);
    const Dcl *meant = dcl_find_type(f->cx, module, path);
    if (meant && meant->image_id) dcl_note_named(f->cx, t, meant);
    return t;
}

static AstType *name(TqFile *f, const AstExpr *e) {
    const TcDeclRef *d = tc_expr_decl(f->mod->tc, e);
    if (!d || (d->kind != TC_REF_TYPE && d->kind != TC_REF_MODULE)) return NULL;
    if (d->kind == TC_REF_TYPE && !d->declaration && sv_eq_cstr(e->as.ident.name, "Any")) return make(f, TYPE_ANY, e);
    AstType *t = make(f, TYPE_NAMED, e);
    t->as.named.name = e->as.ident;
    return known_as(f, t, d);
}

static AstType *member(TqFile *f, const AstExpr *e) {
    const TcDeclRef *d = tc_expr_decl(f->mod->tc, e);
    if (!d || d->kind != TC_REF_TYPE) return NULL;
    AstType *base = syntax(f, e->as.member.base, false);
    if (!base) return NULL;
    const StrView word = e->as.member.member.name;
    const bool protocol = sv_eq_cstr(word, "Protocol");
    if (!d->declaration && (protocol || sv_eq_cstr(word, "Type"))) {
        AstType *t = make(f, TYPE_METATYPE, e);
        t->as.metatype.base = base;
        t->as.metatype.is_protocol = protocol;
        return t;
    }
    AstType *t = make(f, TYPE_NAMED, e);
    t->as.named.base = base;
    t->as.named.name = e->as.member.member;
    return known_as(f, t, d);
}

static AstType *with_arguments(TqFile *f, const AstExpr *e) {
    const AstType *base = syntax(f, e->as.specialize.base, false);
    if (!base || base->kind != TYPE_NAMED || base->as.named.generic_arg_count) return NULL;
    AstType *t = ONE_NEW(f->cx->arena, AstType);
    *t = *base;                                              /* it may belong to the source */
    const TcDeclRef *d = tc_expr_decl(f->mod->tc, tq_strip(e->as.specialize.base));
    if (d) (void)known_as(f, t, d);
    t->as.named.generic_args = e->as.specialize.type_args;
    t->as.named.generic_arg_count = e->as.specialize.type_arg_count;
    return t;
}

static AstType *dictionary(TqFile *f, const AstExpr *e) {
    if (e->as.dict.elem_count != 1) return NULL;
    AstType *key = syntax(f, e->as.dict.elems[0].key, true), *value = key ? syntax(f, e->as.dict.elems[0].value, true) : NULL;
    if (!value) return NULL;
    AstType *t = make(f, TYPE_DICT, e);
    t->as.dict.key = key;
    t->as.dict.value = value;
    return t;
}

static AstType *tuple(TqFile *f, const AstExpr *e) {
    const uint32_t count = e->as.tuple.elem_count;
    bool has_non_wildcard = false;
    AstTupleTypeElem *elems = ONE_NEW_N(f->cx->arena, AstTupleTypeElem, count);
    for (uint32_t i = 0; i < count; ++i) {
        elems[i].label = e->as.tuple.elems[i].label;
        const AstExpr *v = tq_strip(e->as.tuple.elems[i].value);
        if (!v || !(elems[i].type = syntax(f, v, true))) return NULL;
        if (v->kind != EXPR_WILDCARD) has_non_wildcard = true;
    }
    if (!has_non_wildcard) return NULL;
    AstType *t = make(f, TYPE_TUPLE, e);
    t->as.tuple.elems = elems;
    t->as.tuple.elem_count = count;
    return t;
}

/* `A & B & C` is an operator with the parts before the last one on its left. */
static AstType *composition(TqFile *f, const AstExpr *e) {
    if (!sv_eq_cstr(e->as.op_expr.op, "&")) return NULL;
    uint32_t count = 1;
    for (const AstExpr *p = e; p->kind == EXPR_BINARY && sv_eq_cstr(p->as.op_expr.op, "&"); ) {
        ++count;
        p = tq_strip(p->as.op_expr.lhs);
    }
    AstType **parts = ONE_NEW_N(f->cx->arena, AstType *, count);
    const AstExpr *p = e;
    for (uint32_t i = count; i-- > 1; p = tq_strip(p->as.op_expr.lhs))
        if (!(parts[i] = syntax(f, p->as.op_expr.rhs, false))) return NULL;
    if (!(parts[0] = syntax(f, p, false))) return NULL;
    AstType *t = make(f, TYPE_COMPOSITION, e);
    t->as.comp.types = parts;
    t->as.comp.type_count = count;
    return t;
}

static AstType *syntax(TqFile *f, const AstExpr *e, bool allow_placeholder) {
    e = tq_strip(e);
    if (!e) return NULL;
    switch (e->kind) {
        case EXPR_TYPE: return e->as.type_expr.type;
        case EXPR_WILDCARD: {
            if (!allow_placeholder) return NULL;
            AstType *t = make(f, TYPE_NAMED, e);
            t->as.named.name.name = sv_from_cstr("_");
            t->as.named.name.loc = e->loc;
            return t;
        }
        case EXPR_IDENT: return name(f, e);
        case EXPR_MEMBER: return member(f, e);
        case EXPR_SPECIALIZE: return with_arguments(f, e);
        case EXPR_ARRAY: return e->as.array.elem_count == 1 ? around(f, TYPE_ARRAY, e, e->as.array.elems[0]) : NULL;
        case EXPR_DICT: return dictionary(f, e);
        case EXPR_OPTIONAL_CHAIN: return around(f, TYPE_OPTIONAL, e, e->as.unary.inner);
        case EXPR_TUPLE: return e->as.tuple.elem_count ? tuple(f, e) : NULL;
        case EXPR_BINARY: return composition(f, e);
        default: return NULL;
    }
}

const AstType *tq_written_type(TqFile *f, const AstExpr *e) { return syntax(f, e, false); }

static bool may_be_type(const AstExpr *e) {
    switch (e->kind) {
        case EXPR_ARRAY: return e->as.array.elem_count == 1;
        case EXPR_DICT: return e->as.dict.elem_count == 1;
        case EXPR_TUPLE: return e->as.tuple.elem_count > 1;
        case EXPR_BINARY: return sv_eq_cstr(e->as.op_expr.op, "&");
        case EXPR_OPTIONAL_CHAIN: return true;
        default: return false;
    }
}

bool tq_is_written_type(TqFile *f, TqNode *n) {
    if (!n->written_type) n->written_type = may_be_type(n->expr) && syntax(f, n->expr, false) ? 2 : 1;
    return n->written_type == 2;
}
