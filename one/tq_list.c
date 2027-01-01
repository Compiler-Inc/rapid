/*
 * tq_list.c: the type of `[("one", one), ("two", two)]`, a list of functions that nobody wrote a type for.
 *
 * The checker finds the shape of the type but does not say where such a function runs and whether it is @Sendable. The
 * elements do. Measured: the list has the functions @Sendable if all of them are, and they throw or are async if one is.
 */
#include "tq_checker.h"

/* What gives a part of the list: an expression, or where that is no literal its type. */
typedef struct {
    TqNode *node;
    const Ty *type;
} Source;

typedef struct {
    TqFile *f;
    const TqPlace *place;
} List;

static const Ty *part_type(List *l, const TcType *tc, const Source *from, uint32_t count);

static const TcType *resolved(const List *l, const TcType *t) { return tc_resolve(l->f->mod->tc, (TcType *)(uintptr_t)t); }

static bool has_function(const List *l, const TcType *t, uint32_t depth) {
    if (!t || depth > 16) return false;
    t = resolved(l, t);
    switch (t->kind) {
        case TC_TY_FUNC: return !t->as.func.is_written;
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: case TC_TY_METATYPE: return has_function(l, t->as.inner, depth + 1);
        case TC_TY_DICT: return has_function(l, t->as.dict.key, depth + 1) || has_function(l, t->as.dict.val, depth + 1);
        case TC_TY_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.count; ++i)
                if (has_function(l, t->as.tuple.elems[i].type, depth + 1)) return true;
            return false;
        case TC_TY_NOMINAL:
            for (uint32_t i = 0; i < t->as.nominal.type_arg_count; ++i)
                if (has_function(l, t->as.nominal.type_args[i], depth + 1)) return true;
            return false;
        default: return false;
    }
}

static const Ty *source_type(List *l, const Source *s) {
    if (s->type) return s->type;
    const AstExpr *e = tq_strip(s->node->expr);
    if (e->kind != EXPR_CLOSURE) return tq_expr_type(l->f, s->node);
    if (e->as.closure.attrs.count) return TQ_UNKNOWN(l->f, "a closure with attributes in a list without a type");
    return tq_type_of_closure(l->f, tc_expr_type(l->f->mod->tc, e), l->place);
}

/* ---- Functions ---- */

static const Ty *joined(List *l, const Ty *a, const Ty *b) {
    if (a == b || !a || !b) return a == b ? a : NULL;
    if (a->kind != TY_FUNC || b->kind != TY_FUNC) return TQ_UNKNOWN(l->f, "functions of a list that differ in more than what they throw");
    TyFunc func = a->as.func;
    const TyFunc *other = &b->as.func;
    bool same = func.param_count == other->param_count && func.iso == other->iso && func.global_actor == other->global_actor &&
                func.rep == other->rep && func.sending_result == other->sending_result && func.escaping == other->escaping;
    for (uint32_t i = 0; same && i < func.param_count; ++i) {
        const TyParam *p = &func.params[i], *q = &other->params[i];
        same = p->type == q->type && p->own == q->own && p->isolated == q->isolated && p->autoclosure == q->autoclosure &&
               p->sending == q->sending;
    }
    if (!same || (func.thrown && other->thrown && func.thrown != other->thrown))
        return TQ_UNKNOWN(l->f, "functions of a list that differ in more than what they throw");
    func.sendable = func.sendable && other->sendable;
    func.async = func.async || other->async;
    if (!func.thrown) func.thrown = other->thrown;
    func.result = joined(l, func.result, other->result);
    return func.result ? ty_func(l->f->cx, &func) : NULL;
}

static const Ty *joined_all(List *l, const Source *from, uint32_t count, bool functions) {
    const Ty *all = NULL;
    for (uint32_t i = 0; i < count; ++i) {
        const Ty *t = source_type(l, &from[i]);
        if (!t) return NULL;
        if (functions && t->kind != TY_FUNC) return TQ_UNKNOWN(l->f, "a list of functions with something else in it");
        if (!functions && all && t != all) return TQ_UNKNOWN(l->f, "a list whose elements have different types with functions in them");
        all = all ? joined(l, all, t) : t;
        if (!all) return NULL;
    }
    return all ? all : TQ_UNKNOWN(l->f, "a list of functions without one");
}

/* ---- What the list is made of ---- */

static const Ty *argument(const Ty *t, uint32_t i) { return ty_is(t, TY_NOMINAL) && i < t->as.nominal.arg_count ? t->as.nominal.args[i] : NULL; }

/* The elements of the inner lists, or their keys or values. */
static const Ty *inner_type(List *l, const TcType *tc, const Source *from, uint32_t count, AstExprKind kind, uint32_t which) {
    uint32_t total = 0, n = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const AstExpr *e = from[i].node ? tq_strip(from[i].node->expr) : NULL;
        total += e && e->kind == kind ? (kind == EXPR_ARRAY ? e->as.array.elem_count : e->as.dict.elem_count) : 1;
    }
    Source *parts = ONE_NEW_N(l->f->cx->scratch, Source, total + 1);
    for (uint32_t i = 0; i < count; ++i) {
        const AstExpr *e = from[i].node ? tq_strip(from[i].node->expr) : NULL;
        if (e && e->kind == kind) {
            const uint32_t here = kind == EXPR_ARRAY ? e->as.array.elem_count : e->as.dict.elem_count;
            for (uint32_t k = 0; k < here; ++k) {
                const AstExpr *part = kind == EXPR_ARRAY ? e->as.array.elems[k] : which ? e->as.dict.elems[k].value : e->as.dict.elems[k].key;
                if (!(parts[n++].node = tq_node(l->f, part))) return TQ_UNKNOWN(l->f, "a part of a list that nobody has walked");
            }
        } else {
            const Ty *whole = source_type(l, &from[i]);
            if (!whole) return NULL;
            if (!(parts[n++].type = argument(whole, which))) return TQ_UNKNOWN(l->f, "a list among functions that is none");
        }
    }
    return part_type(l, tc, parts, n);
}

static const Ty *optional_type(List *l, const TcType *tc, const Source *from, uint32_t count) {
    Source *some = ONE_NEW_N(l->f->cx->scratch, Source, count + 1);
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const AstExpr *e = from[i].node ? tq_strip(from[i].node->expr) : NULL;
        if (e && e->kind == EXPR_NIL) continue;
        some[n] = from[i];
        if (!e || !tq_is_literal(e)) {
            const Ty *t = source_type(l, &from[i]);
            if (!t) return NULL;
            const Ty *wrapped = ty_wrapped(l->f->cx, t);
            if (wrapped) some[n] = (Source){.type = wrapped};
        }
        ++n;
    }
    const Ty *inner = part_type(l, tc->as.inner, some, n);
    return inner ? ty_optional(l->f->cx, inner) : NULL;
}

static const Ty *tuple_of(List *l, const TcType *tc, const Source *from, uint32_t count) {
    const uint32_t parts = tc->as.tuple.count;
    TyElem *elems = ONE_NEW_N(l->f->cx->scratch, TyElem, parts + 1);
    Source *of = ONE_NEW_N(l->f->cx->scratch, Source, count + 1);
    for (uint32_t k = 0; k < parts; ++k) {
        for (uint32_t i = 0; i < count; ++i) {
            const AstExpr *e = from[i].node ? tq_strip(from[i].node->expr) : NULL;
            of[i] = (Source){0};
            if (e && e->kind == EXPR_TUPLE) {
                if (e->as.tuple.elem_count != parts) return TQ_UNKNOWN(l->f, "tuples of a list with different numbers of elements");
                const StrView label = e->as.tuple.elems[k].label;
                if (label.len && !sv_eq(label, tc->as.tuple.elems[k].label)) return TQ_UNKNOWN(l->f, "tuples of a list with different labels");
                if (!(of[i].node = tq_node(l->f, e->as.tuple.elems[k].value))) return TQ_UNKNOWN(l->f, "a part of a list that nobody has walked");
                continue;
            }
            const Ty *whole = source_type(l, &from[i]);
            if (!whole) return NULL;
            if (whole->kind != TY_TUPLE || whole->as.tuple.count != parts || !sv_eq(whole->as.tuple.elems[k].label, tc->as.tuple.elems[k].label))
                return TQ_UNKNOWN(l->f, "tuples of a list with different labels");
            of[i].type = whole->as.tuple.elems[k].type;
        }
        elems[k].label = tc->as.tuple.elems[k].label;
        if (!(elems[k].type = part_type(l, tc->as.tuple.elems[k].type, of, count))) return NULL;
    }
    return ty_tuple(l->f->cx, elems, parts);
}

static const Ty *library_type(List *l, DclKnown which, const Ty *first, const Ty *second) {
    const Dcl *d = dcl_known(l->f->cx, which);
    const Ty *args[] = {first, second};
    return d ? ty_nominal(l->f->cx, d, args, second ? 2 : 1) : TQ_UNKNOWN(l->f, "a type of the library is not known");
}

static const Ty *part_type(List *l, const TcType *tc, const Source *from, uint32_t count) {
    tc = tc ? resolved(l, tc) : NULL;
    if (!tc || !has_function(l, tc, 0)) return tq_type_of(l->f, tc, l->place);
    switch (tc->kind) {
        case TC_TY_FUNC: return joined_all(l, from, count, true);
        case TC_TY_OPTIONAL: return optional_type(l, tc, from, count);
        case TC_TY_TUPLE: return tuple_of(l, tc, from, count);
        case TC_TY_ARRAY: {
            const Ty *element = inner_type(l, tc->as.inner, from, count, EXPR_ARRAY, 0);
            return element ? library_type(l, DCL_K_ARRAY, element, NULL) : NULL;
        }
        case TC_TY_DICT: {
            const Ty *key = inner_type(l, tc->as.dict.key, from, count, EXPR_DICT, 0);
            const Ty *value = key ? inner_type(l, tc->as.dict.val, from, count, EXPR_DICT, 1) : NULL;
            return value ? library_type(l, DCL_K_DICTIONARY, key, value) : NULL;
        }
        default: return joined_all(l, from, count, false);
    }
}

bool tq_has_function(TqFile *f, const TcType *t) { return has_function(&(List){.f = f}, t, 0); }

const Ty *tq_list_type(TqFile *f, TqNode *n) {
    List l = {.f = f, .place = n->place};
    const TcType *tc = tc_expr_type(f->mod->tc, n->expr);
    const AstExprKind kind = n->expr->kind;
    if ((kind != EXPR_ARRAY && kind != EXPR_DICT) || !tc || !has_function(&l, tc, 0)) return NULL;
    const uint32_t parts = kind == EXPR_ARRAY ? n->expr->as.array.elem_count : n->expr->as.dict.elem_count;
    if (!parts && n->role != TQ_ROLE_PLAIN) {             /* the place says it: `[[f], []]` */
        const Ty *want = tq_expr_want(f, n);
        while (want && ty_wrapped(f->cx, want)) want = ty_wrapped(f->cx, want);
        return want;
    }
    while (resolved(&l, tc)->kind == TC_TY_OPTIONAL) tc = resolved(&l, tc)->as.inner;
    if (resolved(&l, tc)->kind != (kind == EXPR_ARRAY ? TC_TY_ARRAY : TC_TY_DICT)) return NULL;
    return part_type(&l, tc, &(Source){.node = n}, 1);
}
