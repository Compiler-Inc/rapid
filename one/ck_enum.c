/* ck_enum.c: enums: raw types that no literal gives a value of, payloads beside raw values, enums that contain themselves. */
#include "ck.h"
#include "dcl_in.h"

#define NAME(d) (int)(d)->name.len, (d)->name.ptr

/* ---- Raw types ---- */

static bool takes_literals(OneCx *cx, const Ty *raw) {
    static const DclKnown protocols[] = {DCL_K_BY_INTEGER, DCL_K_BY_FLOAT, DCL_K_BY_STRING, DCL_K_BY_CLUSTER, DCL_K_BY_SCALAR};
    for (uint32_t i = 0; i < sizeof protocols / sizeof *protocols; i++) {
        const Dcl *p = dcl_known(cx, protocols[i]);
        const Conf *conf;
        if (!p || ty_conforms(cx, raw, p, NULL, &conf) != TY_NO) return true;       /* or not known */
    }
    return false;
}

void ck_check_raw_type(OneCx *cx, const Dcl *type, const Dcl *raw, SrcLoc loc) {
    AstGenericClause own;
    AstWhereClause where;
    DclList cases;
    if (raw->ast && !dcl_own_generics(raw, &own, &where) && raw->parent->kind == DCL_MODULE && !takes_literals(cx, ty_nominal(cx, raw, NULL, 0)))
        (void)ck_error(cx, loc, "raw_type_not_literal_convertible", "raw type '%.*s' is not expressible by a string, integer, or floating-point literal", NAME(raw));
    if (!dcl_cases(cx, type, &cases)) return;
    if (!cases.count) (void)ck_error(cx, loc, "empty_enum_raw_type", "an enum with no cases cannot declare a raw type");
    for (uint32_t i = 0; i < cases.count; i++) {
        const Dcl *c = cases.items[i];
        if (ck_is_written(cx, c) && c->ast->as.enum_case.elems[c->sub].has_assoc_params)
            (void)ck_error(cx, ck_loc(cx, c), "enum_with_raw_type_case_with_argument", "enum with raw type cannot have cases with arguments");
    }
}

/* ---- Enums that contain themselves ---- */

typedef struct Search { OneCx *cx; const Dcl *root; DclVec seen; } Search;

static bool holds_root(Search *s, const Ty *t);

/* Something that `d` stores in place. */
static bool parts_hold_root(Search *s, const Dcl *d) {
    DclList parts;
    if (d->kind == DCL_STRUCT) {
        if (!dcl_fields(s->cx, d, &parts)) return false;
        for (uint32_t i = 0; i < parts.count; i++)
            if (holds_root(s, dcl_type(s->cx, parts.items[i]))) return true;
        return false;
    }
    if (d->flags & DCL_F_INDIRECT || !dcl_cases(s->cx, d, &parts)) return false;
    for (uint32_t i = 0; i < parts.count; i++) {
        const DclParam *params;
        uint32_t count;
        if (parts.items[i]->flags & DCL_F_INDIRECT || !dcl_params(s->cx, parts.items[i], &params, &count)) continue;
        for (uint32_t k = 0; k < count; k++)
            if (holds_root(s, params[k].type)) return true;
    }
    return false;
}

static bool holds_root(Search *s, const Ty *t) {
    if (!ty_known(t)) return false;
    const Ty *inner = ty_wrapped(s->cx, t);
    if (inner) return holds_root(s, inner);
    if (t->kind == TY_TUPLE) {
        for (uint32_t i = 0; i < t->as.tuple.count; i++)
            if (holds_root(s, t->as.tuple.elems[i].type)) return true;
        return false;
    }
    const Dcl *d = t->kind == TY_NOMINAL ? t->as.nominal.decl : NULL;
    if (!d || (d->kind != DCL_STRUCT && d->kind != DCL_ENUM) || dcl_from_image(d)) return false;
    if (d == s->root) return true;
    for (uint32_t i = 0; i < s->seen.count; i++)
        if (s->seen.items[i] == d) return false;
    *ONE_PUSH(s->cx->scratch, &s->seen) = d;
    return parts_hold_root(s, d);
}

void ck_check_contained(OneCx *cx, const Dcl *type) {
    Search s = {.cx = cx, .root = type};
    if (!ck_is_written(cx, type)) return;
    if (type->kind == DCL_ENUM && parts_hold_root(&s, type))
        (void)ck_error(cx, ck_loc(cx, type), "recursive_enum_not_indirect", "recursive enum '%.*s' is not marked 'indirect'", NAME(type));
}
