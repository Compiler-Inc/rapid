/* ck_unfound.c: a name in a body that the checker left open, since an import might declare it. Here every place where it could
 * be declared is asked. Costs a walk over the function around the name: only where the file is refused anyway. */
#include "ck.h"
#include "dcl_in.h"
#include "desugar.h"

#include <string.h>

typedef struct Around { const void *node; bool is_function; } Around;

typedef struct Look {
    OneCx *cx;
    const AstExpr *use;
    StrView name;
    ONE_VEC(Around) stack;          /* the declarations, statements and closures around the place of the walk */
    Around *around;                 /* those around `use` */
    uint32_t depth;
    bool declared;                  /* the function declares the name somewhere */
    bool later;                     /* a variable of a block around `use`, behind it */
    bool inside;                    /* a function or closure between that block and `use`: it may run later */
} Look;

static void meet(Look *l, StrView name) { l->declared = l->declared || sv_eq(name, l->name); }
static void enter(Look *l, const void *node, bool is_function) { *ONE_PUSH(l->cx->scratch, &l->stack) = (Around){node, is_function}; }

static void meet_params(Look *l, const AstParam *params, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) meet(l, params[i].name.name);
}

static bool names(const AstPattern *p, StrView name) {
    if (!p) return false;
    if (p->kind == PAT_IDENT) return sv_eq(p->as.ident.name, name);
    if (p->kind == PAT_VALUE_BINDING) return names(p->as.binding.inner, name);
    if (p->kind == PAT_TUPLE)
        for (uint32_t i = 0; i < p->as.tuple.elem_count; i++)
            if (names(p->as.tuple.elems[i].pat, name)) return true;
    return false;
}

/* Of the nodes around `use`, whether one behind the block at `from` is a function. */
static bool is_in_function(const Look *l, uint32_t from) {
    for (uint32_t i = from + 1; i < l->depth; i++)
        if (l->around[i].is_function) return true;
    return false;
}

static DsWalk meet_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    Look *l = ctx;
    const AstDecl *d = *slot;
    (void)scope;
    switch (d->kind) {
        case DECL_FUNC: case DECL_INIT: case DECL_SUBSCRIPT:
            meet(l, d->as.func_decl.name.name);
            meet_params(l, d->as.func_decl.params, d->as.func_decl.param_count);
            for (uint32_t i = 0; i < d->as.func_decl.generics.param_count; i++) meet(l, d->as.func_decl.generics.params[i].name.name);
            break;
        case DECL_STRUCT: case DECL_ENUM: case DECL_CLASS: case DECL_ACTOR: case DECL_PROTOCOL: meet(l, d->as.type_decl.name.name); break;
        case DECL_TYPEALIAS: meet(l, d->as.alias_decl.name.name); break;
        case DECL_VAR: case DECL_LET: {
            const uint32_t n = l->stack.count;                               /* the block, then the statement */
            const bool encloses = l->depth && n >= 2 && n - 2 < l->depth && l->around[n - 2].node == l->stack.items[n - 2].node;
            for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++)
                if (names(d->as.var_decl.bindings[i].pattern, l->name) && encloses && d->loc.offset > l->use->loc.offset) {
                    l->later = true;
                    l->inside |= is_in_function(l, n - 2);
                }
            break;
        }
        case DECL_IF_CONFIG: case DECL_MACRO: case DECL_POUND_EXPR: l->declared = true; break;    /* they may declare anything */
        default: break;
    }
    enter(l, d, d->kind == DECL_FUNC);
    return DS_GO;
}

static DsWalk meet_stmt(void *ctx, AstStmt **slot, const DsScope *scope) {
    (void)scope;
    enter(ctx, *slot, false);
    return DS_GO;
}

static DsWalk meet_in_pattern(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    if ((*slot)->kind == EXPR_IDENT) meet(ctx, (*slot)->as.ident.name);
    return DS_GO;
}

static DsWalk meet_pattern(void *ctx, AstPattern **slot, const DsScope *scope) {
    Look *l = ctx;
    const AstPattern *p = *slot;
    if (p->kind == PAT_IDENT) meet(l, p->as.ident.name);
    if (p->kind == PAT_EXPR) {                                               /* `let x as T` is an expression in the tree */
        const DsVisitor v = {.ctx = l, .expr = meet_in_pattern};
        (void)ds_walk_expr(&v, &(*slot)->as.expr_pat.expr, scope);
    }
    return DS_GO;
}

static DsWalk meet_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    Look *l = ctx;
    const AstExpr *e = *slot;
    (void)scope;
    if (e->kind == EXPR_IDENT && e->loc.offset == l->use->loc.offset && !l->around) {    /* builders copy what they rewrite */
        l->around = ONE_NEW_N(l->cx->scratch, Around, l->stack.count + 1u);
        if (l->stack.count) memcpy(l->around, l->stack.items, l->stack.count * sizeof *l->around);
        l->depth = l->stack.count;
    }
    if (e->kind != EXPR_CLOSURE) return DS_GO;
    for (uint32_t i = 0; i < e->as.closure.capture_count; i++) meet(l, e->as.closure.captures[i].name.name);
    for (uint32_t i = 0; i < e->as.closure.param_count; i++) {
        meet(l, e->as.closure.params[i].first_name.name);
        meet(l, e->as.closure.params[i].second_name.name);
    }
    enter(l, e, true);
    return DS_GO;
}

static void leave_decl(void *ctx, AstDecl **slot, const DsScope *scope) { (void)slot, (void)scope; ((Look *)ctx)->stack.count--; }
static void leave_stmt(void *ctx, AstStmt **slot, const DsScope *scope) { (void)slot, (void)scope; ((Look *)ctx)->stack.count--; }
static void leave_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    if ((*slot)->kind == EXPR_CLOSURE) ((Look *)ctx)->stack.count--;
}

void ck_unfound(OneCx *cx, const AstExpr *use, const Dcl *owner, bool in_closure) {
    const StrView name = use->as.ident.name;
    const DclFile *file = dcl_file_of(cx, cx->file);
    const Dcl *outermost = owner;
    if (!file || !name.len || name.ptr[0] == '$' || name.ptr[0] == '_' || !ck_stands_at(cx, use->loc, name)) return;
    for (const Dcl *d = owner; d && d->kind != DCL_MODULE; d = d->parent)
        if (dcl_rec(d)->local && d->parent) outermost = d->parent;
    if (outermost->kind == DCL_ACCESSOR) outermost = outermost->parent;
    AstDecl *around = (AstDecl *)(uintptr_t)outermost->ast;
    if (!around || !dcl_nowhere(cx, name, owner, file)) return;
    Look l = {.cx = cx, .use = use, .name = name};
    const DsVisitor v = {.ctx = &l, .decl = meet_decl, .stmt = meet_stmt, .expr = meet_expr, .pattern = meet_pattern,
                         .leave_decl = leave_decl, .leave_stmt = leave_stmt, .leave_expr = leave_expr};
    (void)ds_walk_decl(&v, &around, NULL);
    if (!l.around) return;
    if (l.later && l.inside) return;
    if (l.later && !in_closure)
        (void)ck_error(cx, use->loc, "use_local_before_declaration", "use of local variable '%.*s' before its declaration", (int)name.len, name.ptr);
    else if (!l.declared)
        (void)ck_error(cx, use->loc, "cannot_find_in_scope", "cannot find '%.*s' in scope", (int)name.len, name.ptr);
}
