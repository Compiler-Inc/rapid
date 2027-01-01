/*
 * tb_alias.c: one place that is lent twice to the same call.
 *
 * `f(&x, &x)` hands out the address of x twice. `f(&a.b, &a.b)` with an accessor behind b reads b into two temporaries and
 * writes both back, so that one change is lost. Stock says both while it lowers the call, by comparing what it has made
 * for the two places: that finds only what is the same for certain. Measured, that is
 *  - a base that is one variable, and no property on the way to the accessor that is in memory, whose address is made anew;
 *  - indexes that are constants, parameters or literals, not what a call gives. `x[a]` with a variable a may change.
 * What overlaps in another way is found later, by ir_access.c.
 */
#include "tb.h"

#include <string.h>

typedef struct Steps { ONE_VEC(const TtExpr *) list; } Steps;         /* from the place inwards; the last one is the root */

static void steps_of(TbFn *f, const TtExpr *e, Steps *s) {
    while (e) {
        *ONE_PUSH(f->cx->arena, &s->list) = e;
        switch (e->kind) {
        case TT_E_MEMBER: e = e->lvalue ? e->as.ref.base : NULL; break;
        case TT_E_SUBSCRIPT: e = e->lvalue ? e->as.call.callee.base : NULL; break;
        case TT_E_ELEM: e = e->as.elem.base; break;
        case TT_E_FORCE: case TT_E_OPT_BIND: case TT_E_OPT_SCOPE: e = e->as.unary; break;
        default: return;
        }
    }
}

/* Whether a change of it goes through a temporary that is written back. What a protocol only promises may be memory. */
static bool is_written_back(TbFn *f, const Dcl *d) {
    DclStorage st;
    if (!d || (d->parent && d->parent->kind == DCL_PROTOCOL) || !dcl_storage(f->cx, d, &st)) return false;
    const bool by_address = st.written >> DCL_MUT_ADDRESS & 1u || st.entry_points >> DCL_MUT_ADDRESS & 1u;
    return !by_address && (!st.stored || st.observed);
}

/* A variable that has the same value whenever it is read. */
static bool is_constant(const TtExpr *e) {
    if (e->kind != TT_E_VAR || e->as.ref.base || e->lvalue) return false;
    const Dcl *d = e->as.ref.decl;
    return d->kind == DCL_PARAM || (d->kind == DCL_VAR && d->flags & DCL_F_LET);
}

static bool same_value(const TtExpr *a, const TtExpr *b) {
    if (a->kind != b->kind || a->ty != b->ty) return false;
    switch (a->kind) {
    case TT_E_INT: case TT_E_FLOAT: case TT_E_BOOL: case TT_E_STRING:
        return a->as.lit.negative == b->as.lit.negative && sv_eq(a->as.lit.text, b->as.lit.text);
    case TT_E_VAR: return is_constant(a) && is_constant(b) && a->as.ref.decl == b->as.ref.decl;
    case TT_E_TUPLE:
        if (a->as.list.count != b->as.list.count) return false;
        for (uint32_t i = 0; i < a->as.list.count; i++) if (!same_value(a->as.list.items[i], b->as.list.items[i])) return false;
        return true;
    default: return false;
    }
}

static bool same_indexes(const TtCall *a, const TtCall *b) {
    if (a->arg_count != b->arg_count) return false;
    for (uint32_t i = 0; i < a->arg_count; i++) {
        if (a->args[i].kind != TT_ARG_VALUE || b->args[i].kind != TT_ARG_VALUE || !same_value(a->args[i].expr, b->args[i].expr)) return false;
    }
    return true;
}

typedef enum Meeting { APART, SAME, WRITTEN_BACK } Meeting;

static Meeting meet(TbFn *f, const TtExpr *a, const TtExpr *b, bool is_root) {
    if (a->kind != b->kind) return APART;
    if (a->kind == TT_E_SUBSCRIPT) {
        const bool same = a->as.call.callee.decl == b->as.call.callee.decl && a->as.call.callee.dispatch != TT_SUPER && a->as.call.callee.dispatch != TT_OBJC_SUPER;
        return same && is_written_back(f, a->as.call.callee.decl) && same_indexes(&a->as.call, &b->as.call) ? WRITTEN_BACK : APART;
    }
    if ((a->kind != TT_E_VAR && a->kind != TT_E_MEMBER) || a->as.ref.decl != b->as.ref.decl || a->as.ref.dispatch == TT_SUPER ||
        a->as.ref.dispatch == TT_OBJC_SUPER) return APART;
    const Dcl *d = a->as.ref.decl;
    if (is_root != !a->as.ref.base || d->flags & DCL_F_STATIC) return APART;
    if (d->kind == DCL_PARAM) return SAME;
    if (d->kind != DCL_VAR) return APART;
    if (is_written_back(f, d)) return WRITTEN_BACK;
    return is_root && dcl_is_in_code(d) ? SAME : APART;
}

/* Says it at the second place, `at`. */
static bool compare(TbFn *f, const Steps *a, const Steps *b, SrcLoc at) {
    const uint32_t m = a->list.count, n = b->list.count;
    Meeting how = SAME;
    const TtExpr *step = NULL;
    for (uint32_t i = 1; how == SAME && i <= m && i <= n; i++) {
        step = a->list.items[m - i];
        how = meet(f, step, b->list.items[n - i], i == 1);
    }
    if (how == APART || (how == SAME && m != n)) return false;
    if (how == SAME) {
        tb_refuse(f, SOURCE, BASE, at, "inout arguments are not allowed to alias each other");
    } else if (step->kind == TT_E_SUBSCRIPT) {
        tb_refuse(f, SOURCE, ACCESSORS, at,
                  "inout writeback through subscript occurs in multiple arguments to call, introducing invalid aliasing");
    } else {
        const StrView name = step->as.ref.decl->name;
        tb_refuse(f, SOURCE, ACCESSORS, at, "inout writeback to computed property '%.*s' occurs in multiple arguments to call, "
                  "introducing invalid aliasing", (int)name.len, name.ptr);
    }
    tb_failed(f);           /* what overlaps as well is not looked at any more, as in stock */
    return true;
}

void tb_check_aliases(TbFn *f, const TtCall *c) {
    const TtExpr *self = c->callee.base && c->callee.base->lvalue ? c->callee.base : NULL;
    uint32_t count = self != NULL;
    for (uint32_t i = 0; i < c->arg_count; i++) count += c->args[i].kind == TT_ARG_VALUE && c->args[i].expr->kind == TT_E_INOUT;
    if (count < 2) return;
    Steps *places = ONE_NEW_N(f->cx->arena, Steps, count);
    count = 0;
    if (self) steps_of(f, self, &places[count++]);
    for (uint32_t i = 0; i < c->arg_count; i++) {
        const TtExpr *e = c->args[i].expr;
        if (c->args[i].kind != TT_ARG_VALUE || e->kind != TT_E_INOUT) continue;
        steps_of(f, e->as.unary, &places[count]);
        for (uint32_t k = 0; k < count; k++) if (compare(f, &places[k], &places[count], e->loc)) break;
        count++;
    }
}
