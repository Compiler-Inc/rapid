/* Shared parts of the desugaring passes: context, node builders, copies, walks, attribute arguments, and the facts
 * that the source files themselves supply. The contract is in desugar.h. */

#include "desugar.h"
#include "lexer.h"
#include "parser.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Context ---- */

static const DsFacts k_no_facts;

void ds_init(DsCtx *c, Arena *arena, const DsFacts *facts) {
    memset(c, 0, sizeof(*c));
    c->arena = arena;
    c->facts = facts ? facts : &k_no_facts;
    c->swift_major = 6;
}

/* Room for one more element of `size` bytes: the old block stays in the arena. */
static void *grown(Arena *a, void *items, uint32_t count, uint32_t *cap, size_t size, size_t align) {
    if (count < *cap) return items;
    uint32_t bigger = *cap ? *cap * 2 : 8;
    void *fresh = arena_alloc_zero(a, size * bigger, align);
    if (count > 0) memcpy(fresh, items, size * count);
    *cap = bigger;
    return fresh;
}

#define GROW(arena, items, count, cap, T) ((T *)grown((arena), (items), (count), &(cap), sizeof(T), _Alignof(T)))

bool ds_refuse(DsCtx *c, const char *pass, SrcLoc loc, const char *why) {
    c->refusals = GROW(c->arena, c->refusals, c->refusal_count, c->refusal_cap, DsRefusal);
    DsRefusal *r = &c->refusals[c->refusal_count++];
    r->loc = loc;
    r->pass = pass;
    r->why = arena_copy_cstr(c->arena, why ? why : "");
    return false;
}

StrView ds_fresh(DsCtx *c, const char *stem) {
    size_t size = strlen(stem) + 16;
    char *name = (char *)arena_alloc(c->arena, size, 1);
    int len = snprintf(name, size, "$__%s%" PRIu32, stem, c->next_id++);
    return sv_make(name, (uint32_t)len);
}

void ds_push(DsCtx *c, DsVec *v, void *item) {
    v->items = GROW(c->arena, v->items, v->count, v->cap, void *);
    v->items[v->count++] = item;
}

/* ---- Node builders ---- */

AstIdent ds_id(StrView name, SrcLoc loc) {
    AstIdent id = { .name = name, .loc = loc };
    return id;
}

AstExpr *ds_expr(DsCtx *c, AstExprKind kind, SrcLoc loc) {
    AstExpr *e = ARENA_ALLOC(c->arena, AstExpr);
    e->kind = kind;
    e->loc = loc;
    return e;
}

AstExpr *ds_ident(DsCtx *c, StrView name, SrcLoc loc) {
    AstExpr *e = ds_expr(c, EXPR_IDENT, loc);
    e->as.ident = ds_id(name, loc);
    return e;
}

AstExpr *ds_self(DsCtx *c, SrcLoc loc) {
    return ds_expr(c, EXPR_SELF, loc);
}

AstExpr *ds_member_sv(DsCtx *c, AstExpr *base, StrView member, SrcLoc loc) {
    AstExpr *e = ds_expr(c, EXPR_MEMBER, loc);
    e->as.member.base = base;
    e->as.member.member = ds_id(member, loc);
    return e;
}

AstExpr *ds_member(DsCtx *c, AstExpr *base, const char *member, SrcLoc loc) {
    return ds_member_sv(c, base, sv_from_cstr(member), loc);
}

/* A name is given the shape that the parser gives it in an expression, `A<B>.C` as a member of a specialized name. */
AstExpr *ds_type_expr(DsCtx *c, AstType *type, SrcLoc loc) {
    const AstType *base = type->kind == TYPE_NAMED ? type->as.named.base : NULL;
    if (type->kind != TYPE_NAMED || (base && base->kind != TYPE_NAMED)) {
        AstExpr *e = ds_expr(c, EXPR_TYPE, loc);
        e->as.type_expr.type = type;
        return e;
    }
    AstExpr *e;
    if (base) {
        e = ds_expr(c, EXPR_MEMBER, loc);
        e->as.member.base = ds_type_expr(c, type->as.named.base, loc);
        e->as.member.member = type->as.named.name;
    } else {
        e = ds_expr(c, EXPR_IDENT, loc);
        e->as.ident = type->as.named.name;
        if (type->as.named.is_module) e->as.ident.is_module = true;
    }
    if (type->as.named.generic_arg_count == 0) return e;
    AstExpr *s = ds_expr(c, EXPR_SPECIALIZE, loc);
    s->as.specialize.base = e;
    s->as.specialize.type_args = type->as.named.generic_args;
    s->as.specialize.type_arg_count = type->as.named.generic_arg_count;
    return s;
}

AstExpr *ds_int(DsCtx *c, uint64_t value, SrcLoc loc) {
    char text[24];
    int len = snprintf(text, sizeof(text), "%" PRIu64, value);
    AstExpr *e = ds_expr(c, EXPR_INT, loc);
    e->as.lit = arena_copy_sv(c->arena, sv_make(text, (uint32_t)len));
    return e;
}

AstExpr *ds_nil(DsCtx *c, SrcLoc loc) {
    return ds_expr(c, EXPR_NIL, loc);
}

AstExpr *ds_call(DsCtx *c, AstExpr *callee, const char *const *labels, AstExpr *const *args, uint32_t count,
                 SrcLoc loc) {
    AstExpr *e = ds_expr(c, EXPR_CALL, loc);
    e->as.call.callee = callee;
    e->as.call.arg_count = count;
    if (count == 0) return e;
    e->as.call.args = ARENA_ALLOC_N(c->arena, AstCallArg, count);
    for (uint32_t i = 0; i < count; i++) {
        e->as.call.args[i].label = sv_from_cstr(labels ? labels[i] : NULL);
        e->as.call.args[i].value = args[i];
        e->as.call.args[i].loc = args[i] ? args[i]->loc : loc;
    }
    return e;
}

AstExpr *ds_call1(DsCtx *c, AstExpr *callee, const char *label, AstExpr *arg, SrcLoc loc) {
    return ds_call(c, callee, &label, &arg, 1, loc);
}

AstExpr *ds_assign(DsCtx *c, AstExpr *lhs, AstExpr *rhs, SrcLoc loc) {
    AstExpr *e = ds_expr(c, EXPR_ASSIGN, loc);
    e->as.op_expr.op = sv_from_cstr("=");
    e->as.op_expr.lhs = lhs;
    e->as.op_expr.rhs = rhs;
    return e;
}

AstExpr *ds_closure(DsCtx *c, AstStmt **body, uint32_t count, SrcLoc loc) {
    AstExpr *e = ds_expr(c, EXPR_CLOSURE, loc);
    e->as.closure.body = body;
    e->as.closure.body_count = count;
    return e;
}

static AstType *new_type(Arena *a, AstTypeKind kind, SrcLoc loc) {
    AstType *t = ARENA_ALLOC(a, AstType);
    t->kind = kind;
    t->loc = loc;
    return t;
}

AstType *ds_named_type(DsCtx *c, StrView name, AstType **args, uint32_t arg_count, SrcLoc loc) {
    AstType *t = new_type(c->arena, TYPE_NAMED, loc);
    t->as.named.name = ds_id(name, loc);
    t->as.named.generic_args = args;
    t->as.named.generic_arg_count = arg_count;
    return t;
}

AstType *ds_unary_type(DsCtx *c, AstTypeKind kind, AstType *inner, SrcLoc loc) {
    AstType *t = new_type(c->arena, kind, loc);
    if (kind == TYPE_METATYPE) t->as.metatype.base = inner;
    else if (kind == TYPE_ATTRIBUTED) t->as.attributed.inner = inner;
    else t->as.unary.inner = inner;
    return t;
}

AstPattern *ds_name_pattern(DsCtx *c, StrView name, SrcLoc loc) {
    AstPattern *p = ARENA_ALLOC(c->arena, AstPattern);
    p->kind = PAT_IDENT;
    p->loc = loc;
    p->as.ident = ds_id(name, loc);
    return p;
}

AstDecl *ds_var(DsCtx *c, bool is_var, StrView name, AstType *type, AstExpr *init, SrcLoc loc) {
    AstDecl *d = ARENA_ALLOC(c->arena, AstDecl);
    d->kind = is_var ? DECL_VAR : DECL_LET;
    d->loc = loc;
    d->as.var_decl.bindings = ARENA_ALLOC(c->arena, AstPatternBinding);
    d->as.var_decl.binding_count = 1;
    d->as.var_decl.bindings[0].pattern = ds_name_pattern(c, name, loc);
    d->as.var_decl.bindings[0].type = type;
    d->as.var_decl.bindings[0].init = init;
    return d;
}

AstStmt *ds_stmt(DsCtx *c, AstStmtKind kind, SrcLoc loc) {
    AstStmt *s = ARENA_ALLOC(c->arena, AstStmt);
    s->kind = kind;
    s->loc = loc;
    return s;
}

AstStmt *ds_expr_stmt(DsCtx *c, AstExpr *e) {
    AstStmt *s = ds_stmt(c, STMT_EXPR, e->loc);
    s->as.expr = e;
    return s;
}

AstStmt *ds_decl_stmt(DsCtx *c, AstDecl *d) {
    AstStmt *s = ds_stmt(c, STMT_DECL, d->loc);
    s->as.decl = d;
    return s;
}

AstStmt *ds_return(DsCtx *c, AstExpr *e, SrcLoc loc) {
    AstStmt *s = ds_stmt(c, STMT_RETURN, loc);
    s->as.expr = e;
    return s;
}

AstAccessor ds_init_accessor(DsCtx *c, StrView storage, StrView param, AstStmt **body, uint32_t count, SrcLoc loc) {
    static const char head[] = "(initializes: ";
    uint32_t before = (uint32_t)sizeof(head) - 1, size = before + storage.len + 1;
    char *args = (char *)arena_alloc(c->arena, size + 1, 1);
    memcpy(args, head, before);
    memcpy(args + before, storage.ptr, storage.len);
    memcpy(args + size - 1, ")", 2);
    AstAttr *restriction = ARENA_ALLOC(c->arena, AstAttr);
    *restriction = (AstAttr){ .name = sv_from_cstr("@storageRestrictions"), .has_args = true, .loc = loc };
    restriction->raw_args = sv_make(args, size);
    AstAccessor a = { .kind = sv_from_cstr("init"), .param_name = ds_id(param, loc), .body = body, .body_count = count };
    a.has_body = true;
    a.attrs = (AstAttrList){ restriction, 1 };
    return a;
}

/* ---- Copies ----
 *
 * A copy starts as the bytes of the original, and each child is then replaced by its own copy, in place. Everything
 * that is not a child (names, flags, `fold_error`) is therefore kept without being listed here. */

/* The end of a `chain` that is being copied: both places that refer to it must get the same new node. */
typedef struct ChainEnd {
    struct ChainEnd *outer;
    const AstExpr *from;
    AstExpr *to;
} ChainEnd;

typedef struct Copier {
    Arena *arena;
    ChainEnd *chain;
    AstPatternBinding *storage;     /* a copied one whose lazy variable (storage_of) comes next */
    /* Set for text that was parsed on its own: how to find its places in the file it comes from. */
    bool relocate;
    uint32_t skip;          /* bytes in front of the text, all on its first line */
    SrcLoc origin;          /* where the text starts */
} Copier;

static void copy_loc(const Copier *k, SrcLoc *loc) {
    if (!k->relocate || loc->line == 0) return;
    uint32_t col = loc->col > k->skip ? loc->col - k->skip - 1 : 0; /* from 0 */
    if (loc->line == 1) loc->col = k->origin.col + col;
    loc->line += k->origin.line - 1;
    loc->offset = k->origin.offset + (loc->offset > k->skip ? loc->offset - k->skip : 0);
}

static void copy_ident(const Copier *k, AstIdent *id) {
    copy_loc(k, &id->loc);
}

static void *copy_bytes(const Copier *k, const void *from, size_t size, size_t align) {
    void *to = arena_alloc(k->arena, size, align);
    memcpy(to, from, size);
    return to;
}

#define COPY_ONE(k, from, T) ((T *)copy_bytes((k), (from), sizeof(T), _Alignof(T)))

/* Replaces the array in `field` by a copy of its bytes. */
#define COPY_ARRAY(k, field, count, T) \
    do { \
        if ((count) > 0) (field) = (T *)copy_bytes((k), (field), sizeof(T) * (size_t)(count), _Alignof(T)); \
    } while (0)

static AstExpr *copy_expr(Copier *k, const AstExpr *e);
static AstStmt *copy_stmt(Copier *k, const AstStmt *s);
static AstDecl *copy_decl(Copier *k, const AstDecl *d);
static AstType *copy_type(Copier *k, const AstType *t);
static AstPattern *copy_pattern(Copier *k, const AstPattern *p);

static void copy_attrs(Copier *k, AstAttrList *list) {
    COPY_ARRAY(k, list->items, list->count, AstAttr);
    for (uint32_t i = 0; i < list->count; i++) copy_loc(k, &list->items[i].loc);
}

static void copy_types(Copier *k, AstType ***items, uint32_t count) {
    COPY_ARRAY(k, *items, count, AstType *);
    for (uint32_t i = 0; i < count; i++) (*items)[i] = copy_type(k, (*items)[i]);
}

static void copy_exprs(Copier *k, AstExpr ***items, uint32_t count) {
    COPY_ARRAY(k, *items, count, AstExpr *);
    for (uint32_t i = 0; i < count; i++) (*items)[i] = copy_expr(k, (*items)[i]);
}

static void copy_stmts(Copier *k, AstStmt ***items, uint32_t count) {
    COPY_ARRAY(k, *items, count, AstStmt *);
    for (uint32_t i = 0; i < count; i++) (*items)[i] = copy_stmt(k, (*items)[i]);
}

static void copy_decls(Copier *k, AstDecl ***items, uint32_t count) {
    COPY_ARRAY(k, *items, count, AstDecl *);
    for (uint32_t i = 0; i < count; i++) (*items)[i] = copy_decl(k, (*items)[i]);
}

static void copy_patterns(Copier *k, AstPattern ***items, uint32_t count) {
    COPY_ARRAY(k, *items, count, AstPattern *);
    for (uint32_t i = 0; i < count; i++) (*items)[i] = copy_pattern(k, (*items)[i]);
}

static void copy_args(Copier *k, AstCallArg **args, uint32_t count) {
    COPY_ARRAY(k, *args, count, AstCallArg);
    for (uint32_t i = 0; i < count; i++) {
        copy_loc(k, &(*args)[i].loc);
        (*args)[i].value = copy_expr(k, (*args)[i].value);
    }
}

static void copy_trailers(Copier *k, AstTrailingClosure **trailers, uint32_t count) {
    COPY_ARRAY(k, *trailers, count, AstTrailingClosure);
    for (uint32_t i = 0; i < count; i++) (*trailers)[i].closure = copy_expr(k, (*trailers)[i].closure);
}

static void copy_where(Copier *k, AstWhereClause *w) {
    COPY_ARRAY(k, w->reqs, w->req_count, AstGenericReq);
    for (uint32_t i = 0; i < w->req_count; i++) {
        w->reqs[i].lhs = copy_type(k, w->reqs[i].lhs);
        w->reqs[i].rhs = copy_type(k, w->reqs[i].rhs);
    }
}

static void copy_generics(Copier *k, AstGenericClause *g) {
    COPY_ARRAY(k, g->params, g->param_count, AstGenericParam);
    for (uint32_t i = 0; i < g->param_count; i++) {
        AstGenericParam *p = &g->params[i];
        copy_ident(k, &p->name);
        p->constraint = copy_type(k, p->constraint);
        copy_attrs(k, &p->attrs);
    }
    copy_where(k, &g->where);
}

static void copy_params(Copier *k, AstParam **params, uint32_t count) {
    COPY_ARRAY(k, *params, count, AstParam);
    for (uint32_t i = 0; i < count; i++) {
        AstParam *p = &(*params)[i];
        copy_attrs(k, &p->attrs);
        copy_ident(k, &p->name);
        p->type = copy_type(k, p->type);
        p->default_val = copy_expr(k, p->default_val);
    }
}

static void copy_accessors(Copier *k, AstAccessor **accessors, uint32_t count) {
    COPY_ARRAY(k, *accessors, count, AstAccessor);
    for (uint32_t i = 0; i < count; i++) {
        AstAccessor *a = &(*accessors)[i];
        copy_ident(k, &a->param_name);
        copy_attrs(k, &a->attrs);
        a->throws_type = copy_type(k, a->throws_type);
        copy_stmts(k, &a->body, a->body_count);
        copy_loc(k, &a->body_end);
    }
}

static void copy_conditions(Copier *k, AstCondition **conds, uint32_t count) {
    COPY_ARRAY(k, *conds, count, AstCondition);
    for (uint32_t i = 0; i < count; i++) {
        AstCondition *cond = &(*conds)[i];
        copy_loc(k, &cond->loc);
        cond->pattern = copy_pattern(k, cond->pattern);
        cond->type = copy_type(k, cond->type);
        cond->expr = copy_expr(k, cond->expr);
    }
}

static void copy_clauses(Copier *k, AstIfConfigClause **clauses, uint32_t count);

/* The expression that a `#warning` among cases also holds as its statement; NULL if they are no longer the same. */
static AstExpr *directive_of(const AstSwitchCase *sc) {
    return sc->stmt_count == 1 && sc->stmts[0]->kind == STMT_EXPR ? sc->stmts[0]->as.expr : NULL;
}

static void copy_cases(Copier *k, AstSwitchCase **cases, uint32_t count) {
    COPY_ARRAY(k, *cases, count, AstSwitchCase);
    for (uint32_t i = 0; i < count; i++) {
        AstSwitchCase *sc = &(*cases)[i];
        bool shared = sc->directive && directive_of(sc) == sc->directive;
        copy_loc(k, &sc->loc);
        copy_patterns(k, &sc->patterns, sc->pattern_count);
        copy_exprs(k, &sc->where_clauses, sc->pattern_count);
        copy_stmts(k, &sc->stmts, sc->stmt_count);
        copy_clauses(k, &sc->if_config, sc->if_config_count);
        sc->directive = shared ? directive_of(sc) : copy_expr(k, sc->directive);
    }
}

static void copy_chain(Copier *k, AstIfConfigClause *cl) {
    ChainEnd end = { k->chain, cl->chain_base, NULL };
    k->chain = &end;
    cl->chain = copy_expr(k, cl->chain);
    k->chain = end.outer;
    if (cl->chain_base) cl->chain_base = end.to ? end.to : copy_expr(k, cl->chain_base);
}

static void copy_clauses(Copier *k, AstIfConfigClause **clauses, uint32_t count) {
    COPY_ARRAY(k, *clauses, count, AstIfConfigClause);
    for (uint32_t i = 0; i < count; i++) {
        AstIfConfigClause *cl = &(*clauses)[i];
        copy_loc(k, &cl->loc);
        cl->condition = copy_expr(k, cl->condition);
        copy_decls(k, &cl->decls, cl->decl_count);
        copy_stmts(k, &cl->stmts, cl->stmt_count);
        copy_cases(k, &cl->cases, cl->case_count);
        copy_chain(k, cl);
    }
}

static AstType *copy_type(Copier *k, const AstType *t) {
    if (!t) return NULL;
    AstType *n = COPY_ONE(k, t, AstType);
    copy_loc(k, &n->loc);
    switch (n->kind) {
        case TYPE_ERROR: case TYPE_SELF: case TYPE_ANY: break;
        case TYPE_NAMED:
            n->as.named.base = copy_type(k, n->as.named.base);
            copy_ident(k, &n->as.named.name);
            copy_types(k, &n->as.named.generic_args, n->as.named.generic_arg_count);
            break;
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: case TYPE_OPAQUE: case TYPE_EXISTENTIAL:
        case TYPE_SUPPRESSED: case TYPE_PACK_EXPANSION: case TYPE_PACK_ELEMENT:
            n->as.unary.inner = copy_type(k, n->as.unary.inner);
            break;
        case TYPE_DICT:
            n->as.dict.key = copy_type(k, n->as.dict.key);
            n->as.dict.value = copy_type(k, n->as.dict.value);
            break;
        case TYPE_INLINE_ARRAY:
            n->as.inline_array.count_expr = copy_expr(k, n->as.inline_array.count_expr);
            n->as.inline_array.elem_type = copy_type(k, n->as.inline_array.elem_type);
            break;
        case TYPE_TUPLE:
            COPY_ARRAY(k, n->as.tuple.elems, n->as.tuple.elem_count, AstTupleTypeElem);
            for (uint32_t i = 0; i < n->as.tuple.elem_count; i++) {
                n->as.tuple.elems[i].type = copy_type(k, n->as.tuple.elems[i].type);
            }
            break;
        case TYPE_FUNC:
            copy_types(k, &n->as.func.params, n->as.func.param_count);
            n->as.func.throws_type = copy_type(k, n->as.func.throws_type);
            n->as.func.ret_type = copy_type(k, n->as.func.ret_type);
            break;
        case TYPE_COMPOSITION: copy_types(k, &n->as.comp.types, n->as.comp.type_count); break;
        case TYPE_ATTRIBUTED:
            copy_attrs(k, &n->as.attributed.attrs);
            n->as.attributed.inner = copy_type(k, n->as.attributed.inner);
            break;
        case TYPE_METATYPE: n->as.metatype.base = copy_type(k, n->as.metatype.base); break;
    }
    return n;
}

static AstPattern *copy_pattern(Copier *k, const AstPattern *p) {
    if (!p) return NULL;
    AstPattern *n = COPY_ONE(k, p, AstPattern);
    copy_loc(k, &n->loc);
    switch (n->kind) {
        case PAT_ERROR: case PAT_WILDCARD: break;
        case PAT_IDENT: copy_ident(k, &n->as.ident); break;
        case PAT_VALUE_BINDING: n->as.binding.inner = copy_pattern(k, n->as.binding.inner); break;
        case PAT_TUPLE:
            COPY_ARRAY(k, n->as.tuple.elems, n->as.tuple.elem_count, AstTuplePatElem);
            for (uint32_t i = 0; i < n->as.tuple.elem_count; i++) {
                n->as.tuple.elems[i].pat = copy_pattern(k, n->as.tuple.elems[i].pat);
            }
            break;
        case PAT_ENUM_CASE:
            n->as.enum_case.type = copy_type(k, n->as.enum_case.type);
            copy_ident(k, &n->as.enum_case.case_name);
            n->as.enum_case.sub_pat = copy_pattern(k, n->as.enum_case.sub_pat);
            break;
        case PAT_OPTIONAL: n->as.optional.inner = copy_pattern(k, n->as.optional.inner); break;
        case PAT_IS:
            n->as.is_pat.sub = copy_pattern(k, n->as.is_pat.sub);
            n->as.is_pat.type = copy_type(k, n->as.is_pat.type);
            break;
        case PAT_EXPR: n->as.expr_pat.expr = copy_expr(k, n->as.expr_pat.expr); break;
    }
    return n;
}

/* The first child in source order that is written on the left of the rest. Such children form chains that may be very
 * long (`a + b + c ...`, `a.b.c ...`), so nothing here is recursive along them. */
static AstExpr **left_child(AstExpr *e) {
    switch (e->kind) {
        case EXPR_MEMBER: return &e->as.member.base;
        case EXPR_OPTIONAL_CHAIN: case EXPR_FORCE_UNWRAP: case EXPR_AWAIT: case EXPR_UNSAFE: case EXPR_CONSUME:
        case EXPR_COPY: case EXPR_EACH: case EXPR_REPEAT: case EXPR_INOUT: return &e->as.unary.inner;
        case EXPR_CALL: case EXPR_SUBSCRIPT: return &e->as.call.callee;
        case EXPR_SPECIALIZE: return &e->as.specialize.base;
        case EXPR_PREFIX: case EXPR_POSTFIX: case EXPR_BINARY: case EXPR_ASSIGN: return &e->as.op_expr.lhs;
        case EXPR_TERNARY: return &e->as.ternary.cond;
        case EXPR_CAST: return &e->as.cast.expr;
        case EXPR_TRY: return &e->as.try_expr.expr;
        case EXPR_IF_CONFIG: return &e->as.if_config.base;
        default: return NULL;
    }
}

static void copy_closure(Copier *k, AstExpr *n) {
    COPY_ARRAY(k, n->as.closure.captures, n->as.closure.capture_count, AstCaptureItem);
    for (uint32_t i = 0; i < n->as.closure.capture_count; i++) {
        copy_ident(k, &n->as.closure.captures[i].name);
        n->as.closure.captures[i].init = copy_expr(k, n->as.closure.captures[i].init);
    }
    COPY_ARRAY(k, n->as.closure.params, n->as.closure.param_count, AstClosureParam);
    for (uint32_t i = 0; i < n->as.closure.param_count; i++) {
        AstClosureParam *p = &n->as.closure.params[i];
        copy_attrs(k, &p->attrs);
        copy_ident(k, &p->first_name);
        copy_ident(k, &p->second_name);
        p->type = copy_type(k, p->type);
    }
    n->as.closure.throws_type = copy_type(k, n->as.closure.throws_type);
    n->as.closure.ret_type = copy_type(k, n->as.closure.ret_type);
    copy_stmts(k, &n->as.closure.body, n->as.closure.body_count);
    copy_loc(k, &n->as.closure.body_end);
    copy_loc(k, &n->as.closure.params_at);
    copy_attrs(k, &n->as.closure.attrs);
}

static void copy_keypath(Copier *k, AstExpr *n) {
    n->as.keypath.root_type = copy_type(k, n->as.keypath.root_type);
    COPY_ARRAY(k, n->as.keypath.comps, n->as.keypath.comp_count, AstKeyPathComp);
    for (uint32_t i = 0; i < n->as.keypath.comp_count; i++) {
        AstKeyPathComp *comp = &n->as.keypath.comps[i];
        copy_loc(k, &comp->loc);
        copy_ident(k, &comp->name);
        copy_args(k, &comp->args, comp->arg_count);
        copy_types(k, &comp->type_args, comp->type_arg_count);
    }
}

/* All children but the left one. */
static void copy_expr_children(Copier *k, AstExpr *n) {
    switch (n->kind) {
        case EXPR_ERROR: case EXPR_INT: case EXPR_FLOAT: case EXPR_STRING: case EXPR_REGEX: case EXPR_BOOL:
        case EXPR_NIL: case EXPR_SELF: case EXPR_SUPER: case EXPR_WILDCARD: case EXPR_OPTIONAL_CHAIN:
        case EXPR_FORCE_UNWRAP: case EXPR_AWAIT: case EXPR_UNSAFE: case EXPR_CONSUME: case EXPR_COPY:
        case EXPR_EACH: case EXPR_REPEAT: case EXPR_INOUT: case EXPR_TRY:
            break;
        case EXPR_IDENT: case EXPR_IMPLICIT_MEMBER: copy_ident(k, &n->as.ident); break;
        case EXPR_STRING_INTERP: copy_exprs(k, &n->as.interp.parts, n->as.interp.part_count); break;
        case EXPR_MEMBER: copy_ident(k, &n->as.member.member); break;
        case EXPR_CALL: case EXPR_SUBSCRIPT:
            copy_args(k, &n->as.call.args, n->as.call.arg_count);
            copy_trailers(k, &n->as.call.trailers, n->as.call.trailer_count);
            break;
        case EXPR_SPECIALIZE: copy_types(k, &n->as.specialize.type_args, n->as.specialize.type_arg_count); break;
        case EXPR_PREFIX: case EXPR_POSTFIX: case EXPR_BINARY: case EXPR_ASSIGN:
            n->as.op_expr.rhs = copy_expr(k, n->as.op_expr.rhs);
            break;
        case EXPR_TERNARY:
            n->as.ternary.then_expr = copy_expr(k, n->as.ternary.then_expr);
            n->as.ternary.else_expr = copy_expr(k, n->as.ternary.else_expr);
            break;
        case EXPR_CAST: n->as.cast.type = copy_type(k, n->as.cast.type); break;
        case EXPR_CLOSURE: copy_closure(k, n); break;
        case EXPR_TUPLE: copy_args(k, &n->as.tuple.elems, n->as.tuple.elem_count); break;
        case EXPR_ARRAY: copy_exprs(k, &n->as.array.elems, n->as.array.elem_count); break;
        case EXPR_DICT:
            COPY_ARRAY(k, n->as.dict.elems, n->as.dict.elem_count, AstDictElem);
            for (uint32_t i = 0; i < n->as.dict.elem_count; i++) {
                n->as.dict.elems[i].key = copy_expr(k, n->as.dict.elems[i].key);
                n->as.dict.elems[i].value = copy_expr(k, n->as.dict.elems[i].value);
            }
            break;
        case EXPR_KEYPATH: copy_keypath(k, n); break;
        case EXPR_POUND_EXPR:
            n->as.pound.expansion = copy_expr(k, n->as.pound.expansion);
            copy_types(k, &n->as.pound.generic_args, n->as.pound.generic_arg_count);
            copy_args(k, &n->as.pound.args, n->as.pound.arg_count);
            copy_trailers(k, &n->as.pound.trailers, n->as.pound.trailer_count);
            break;
        case EXPR_IF: case EXPR_SWITCH: case EXPR_DO:
            n->as.stmt_expr.stmt = copy_stmt(k, n->as.stmt_expr.stmt);
            break;
        case EXPR_IF_CONFIG: copy_clauses(k, &n->as.if_config.clauses, n->as.if_config.clause_count); break;
        case EXPR_TYPE: n->as.type_expr.type = copy_type(k, n->as.type_expr.type); break;
    }
}

static AstExpr *copy_expr(Copier *k, const AstExpr *e) {
    AstExpr *first = NULL, **link = &first;
    while (e) {
        AstExpr *n = COPY_ONE(k, e, AstExpr);
        *link = n;
        for (ChainEnd *end = k->chain; end; end = end->outer) {
            if (end->from == e) end->to = n;
        }
        copy_loc(k, &n->loc);
        copy_expr_children(k, n);
        link = left_child(n);
        e = link ? *link : NULL;
    }
    return first;
}

static void copy_do(Copier *k, AstStmt *n) {
    n->as.do_stmt.throws_type = copy_type(k, n->as.do_stmt.throws_type);
    copy_stmts(k, &n->as.do_stmt.body, n->as.do_stmt.body_count);
    COPY_ARRAY(k, n->as.do_stmt.catches, n->as.do_stmt.catch_count, AstCatchClause);
    for (uint32_t i = 0; i < n->as.do_stmt.catch_count; i++) {
        AstCatchClause *cc = &n->as.do_stmt.catches[i];
        copy_loc(k, &cc->loc);
        copy_patterns(k, &cc->patterns, cc->pattern_count);
        copy_exprs(k, &cc->where_clauses, cc->pattern_count);
        copy_stmts(k, &cc->body, cc->body_count);
    }
}

static AstStmt *copy_stmt(Copier *k, const AstStmt *s) {
    if (!s) return NULL;
    AstStmt *n = COPY_ONE(k, s, AstStmt);
    copy_loc(k, &n->loc);
    switch (n->kind) {
        case STMT_ERROR: case STMT_FALLTHROUGH: break;
        case STMT_DECL: n->as.decl = copy_decl(k, n->as.decl); break;
        case STMT_EXPR: case STMT_RETURN: case STMT_THROW: n->as.expr = copy_expr(k, n->as.expr); break;
        case STMT_BREAK: case STMT_CONTINUE: copy_ident(k, &n->as.label); break;
        case STMT_DEFER: copy_stmts(k, &n->as.block.body, n->as.block.body_count); break;
        case STMT_IF: case STMT_GUARD:
            copy_conditions(k, &n->as.if_stmt.conds, n->as.if_stmt.cond_count);
            copy_stmts(k, &n->as.if_stmt.then_body, n->as.if_stmt.then_count);
            n->as.if_stmt.else_if = copy_stmt(k, n->as.if_stmt.else_if);
            copy_stmts(k, &n->as.if_stmt.else_body, n->as.if_stmt.else_count);
            break;
        case STMT_SWITCH:
            n->as.switch_stmt.subject = copy_expr(k, n->as.switch_stmt.subject);
            copy_cases(k, &n->as.switch_stmt.cases, n->as.switch_stmt.case_count);
            break;
        case STMT_FOR_IN:
            n->as.for_in.pattern = copy_pattern(k, n->as.for_in.pattern);
            n->as.for_in.type = copy_type(k, n->as.for_in.type);
            n->as.for_in.sequence = copy_expr(k, n->as.for_in.sequence);
            n->as.for_in.where_expr = copy_expr(k, n->as.for_in.where_expr);
            copy_stmts(k, &n->as.for_in.body, n->as.for_in.body_count);
            break;
        case STMT_WHILE:
            copy_conditions(k, &n->as.while_stmt.conds, n->as.while_stmt.cond_count);
            copy_stmts(k, &n->as.while_stmt.body, n->as.while_stmt.body_count);
            break;
        case STMT_REPEAT_WHILE:
            copy_stmts(k, &n->as.repeat_while.body, n->as.repeat_while.body_count);
            n->as.repeat_while.cond = copy_expr(k, n->as.repeat_while.cond);
            break;
        case STMT_DO: copy_do(k, n); break;
        case STMT_LABELED:
            copy_ident(k, &n->as.labeled.label);
            n->as.labeled.stmt = copy_stmt(k, n->as.labeled.stmt);
            break;
        case STMT_IF_CONFIG: copy_clauses(k, &n->as.if_config.clauses, n->as.if_config.clause_count); break;
    }
    return n;
}

static void copy_enum_case(Copier *k, AstDecl *n) {
    COPY_ARRAY(k, n->as.enum_case.elems, n->as.enum_case.elem_count, AstEnumCaseElem);
    for (uint32_t i = 0; i < n->as.enum_case.elem_count; i++) {
        AstEnumCaseElem *el = &n->as.enum_case.elems[i];
        copy_ident(k, &el->name);
        copy_params(k, &el->assoc_params, el->assoc_count);
        el->raw_value = copy_expr(k, el->raw_value);
    }
}

static void copy_func(Copier *k, AstDecl *n) {
    copy_ident(k, &n->as.func_decl.name);
    copy_generics(k, &n->as.func_decl.generics);
    copy_params(k, &n->as.func_decl.params, n->as.func_decl.param_count);
    copy_generics(k, &n->as.func_decl.ret_generics);
    n->as.func_decl.ret_type = copy_type(k, n->as.func_decl.ret_type);
    n->as.func_decl.throws_type = copy_type(k, n->as.func_decl.throws_type);
    copy_where(k, &n->as.func_decl.where_clause);
    copy_stmts(k, &n->as.func_decl.body, n->as.func_decl.body_count);
    copy_loc(k, &n->as.func_decl.body_end);
    copy_accessors(k, &n->as.func_decl.accessors, n->as.func_decl.accessor_count);
}

static void copy_var(Copier *k, AstDecl *n) {
    COPY_ARRAY(k, n->as.var_decl.bindings, n->as.var_decl.binding_count, AstPatternBinding);
    for (uint32_t i = 0; i < n->as.var_decl.binding_count; i++) {
        AstPatternBinding *b = &n->as.var_decl.bindings[i];
        b->pattern = copy_pattern(k, b->pattern);
        b->type = copy_type(k, b->type);
        b->init = copy_expr(k, b->init);
        copy_accessors(k, &b->accessors, b->accessor_count);
        if (b->storage_of) k->storage = b;
    }
}

static AstDecl *copy_decl(Copier *k, const AstDecl *d) {
    if (!d) return NULL;
    AstDecl *n = COPY_ONE(k, d, AstDecl);
    if (k->storage && k->storage->storage_of == d) k->storage->storage_of = n;
    copy_loc(k, &n->loc);
    copy_attrs(k, &n->attrs);
    switch (n->kind) {
        case DECL_ERROR: case DECL_IMPORT: break;
        case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM: case DECL_PROTOCOL: case DECL_EXTENSION:
            copy_ident(k, &n->as.type_decl.name);
            copy_generics(k, &n->as.type_decl.generics);
            copy_types(k, &n->as.type_decl.inherits, n->as.type_decl.inherit_count);
            copy_where(k, &n->as.type_decl.where_clause);
            copy_decls(k, &n->as.type_decl.members, n->as.type_decl.member_count);
            n->as.type_decl.ext_type = copy_type(k, n->as.type_decl.ext_type);
            break;
        case DECL_ENUM_CASE: copy_enum_case(k, n); break;
        case DECL_FUNC: case DECL_INIT: case DECL_DEINIT: case DECL_SUBSCRIPT: copy_func(k, n); break;
        case DECL_VAR: case DECL_LET: copy_var(k, n); break;
        case DECL_TYPEALIAS: case DECL_ASSOCIATEDTYPE:
            copy_ident(k, &n->as.alias_decl.name);
            copy_generics(k, &n->as.alias_decl.generics);
            copy_types(k, &n->as.alias_decl.inherits, n->as.alias_decl.inherit_count);
            copy_where(k, &n->as.alias_decl.where_clause);
            n->as.alias_decl.aliased_type = copy_type(k, n->as.alias_decl.aliased_type);
            break;
        case DECL_PRECEDENCEGROUP:
            copy_ident(k, &n->as.precedence_decl.name);
            COPY_ARRAY(k, n->as.precedence_decl.higher_than, n->as.precedence_decl.higher_count, StrView);
            COPY_ARRAY(k, n->as.precedence_decl.lower_than, n->as.precedence_decl.lower_count, StrView);
            break;
        case DECL_OPERATOR: copy_ident(k, &n->as.operator_decl.precedence_group); break;
        case DECL_MACRO:
            copy_ident(k, &n->as.macro_decl.name);
            copy_generics(k, &n->as.macro_decl.generics);
            copy_params(k, &n->as.macro_decl.params, n->as.macro_decl.param_count);
            n->as.macro_decl.ret_type = copy_type(k, n->as.macro_decl.ret_type);
            n->as.macro_decl.init = copy_expr(k, n->as.macro_decl.init);
            copy_where(k, &n->as.macro_decl.where_clause);
            n->as.macro_decl.more_attrs = copy_decl(k, n->as.macro_decl.more_attrs);
            break;
        case DECL_POUND_EXPR: n->as.pound_decl.expr = copy_expr(k, n->as.pound_decl.expr); break;
        case DECL_IF_CONFIG: copy_clauses(k, &n->as.if_config.clauses, n->as.if_config.clause_count); break;
        case DECL_STMT: n->as.stmt_decl.stmt = copy_stmt(k, n->as.stmt_decl.stmt); break;
    }
    return n;
}

AstExpr *ds_clone_expr(DsCtx *c, const AstExpr *e) { return copy_expr(&(Copier){ .arena = c->arena }, e); }
AstStmt *ds_clone_stmt(DsCtx *c, const AstStmt *s) { return copy_stmt(&(Copier){ .arena = c->arena }, s); }
AstDecl *ds_clone_decl(DsCtx *c, const AstDecl *d) { return copy_decl(&(Copier){ .arena = c->arena }, d); }
AstType *ds_clone_type(DsCtx *c, const AstType *t) { return copy_type(&(Copier){ .arena = c->arena }, t); }
AstPattern *ds_clone_pattern(DsCtx *c, const AstPattern *p) { return copy_pattern(&(Copier){ .arena = c->arena }, p); }

/* ---- Walks ----
 *
 * Each function returns false when a callback has stopped the walk. Counts and arrays are read again from the node on
 * every round, because a callback may have replaced the node or its lists. */

static bool walk_type(const DsVisitor *v, AstType **slot, const DsScope *scope);
static bool walk_pattern(const DsVisitor *v, AstPattern **slot, const DsScope *scope);

#define WALK(call) \
    do { \
        if (!(call)) return false; \
    } while (0)

static bool walk_types(const DsVisitor *v, AstType **items, uint32_t count, const DsScope *scope) {
    for (uint32_t i = 0; i < count; i++) WALK(walk_type(v, &items[i], scope));
    return true;
}

static bool walk_stmts(const DsVisitor *v, AstStmt **items, uint32_t count, const DsScope *scope) {
    for (uint32_t i = 0; i < count; i++) WALK(ds_walk_stmt(v, &items[i], scope));
    return true;
}

static bool walk_decls(const DsVisitor *v, AstDecl **items, uint32_t count, const DsScope *scope) {
    for (uint32_t i = 0; i < count; i++) WALK(ds_walk_decl(v, &items[i], scope));
    return true;
}

static bool walk_args(const DsVisitor *v, AstCallArg *args, uint32_t count, const DsScope *scope) {
    for (uint32_t i = 0; i < count; i++) WALK(ds_walk_expr(v, &args[i].value, scope));
    return true;
}

static bool walk_trailers(const DsVisitor *v, AstTrailingClosure *items, uint32_t count, const DsScope *scope) {
    for (uint32_t i = 0; i < count; i++) WALK(ds_walk_expr(v, &items[i].closure, scope));
    return true;
}

static bool walk_where(const DsVisitor *v, AstWhereClause *w, const DsScope *scope) {
    for (uint32_t i = 0; i < w->req_count; i++) {
        WALK(walk_type(v, &w->reqs[i].lhs, scope));
        WALK(walk_type(v, &w->reqs[i].rhs, scope));
    }
    return true;
}

static bool walk_generics(const DsVisitor *v, AstGenericClause *g, const DsScope *scope) {
    for (uint32_t i = 0; i < g->param_count; i++) WALK(walk_type(v, &g->params[i].constraint, scope));
    return walk_where(v, &g->where, scope);
}

static bool walk_params(const DsVisitor *v, AstParam *params, uint32_t count, const DsScope *scope) {
    for (uint32_t i = 0; i < count; i++) {
        WALK(walk_type(v, &params[i].type, scope));
        WALK(ds_walk_expr(v, &params[i].default_val, scope));
    }
    return true;
}

static bool walk_accessors(const DsVisitor *v, AstDecl *owner, AstAccessor *accessors, uint32_t count,
                           const DsScope *scope) {
    for (uint32_t i = 0; i < count; i++) {
        AstAccessor *a = &accessors[i];
        DsScope inner = { .parent = scope, .decl = owner, .accessor = a };
        WALK(walk_type(v, &a->throws_type, &inner));
        WALK(walk_stmts(v, a->body, a->body_count, &inner));
    }
    return true;
}

static bool walk_conditions(const DsVisitor *v, AstCondition *conds, uint32_t count, const DsScope *scope) {
    for (uint32_t i = 0; i < count; i++) {
        WALK(walk_pattern(v, &conds[i].pattern, scope));
        WALK(walk_type(v, &conds[i].type, scope));
        WALK(ds_walk_expr(v, &conds[i].expr, scope));
    }
    return true;
}

static bool walk_guarded_patterns(const DsVisitor *v, AstPattern **patterns, AstExpr **wheres, uint32_t count,
                                  const DsScope *scope) {
    for (uint32_t i = 0; i < count; i++) {
        WALK(walk_pattern(v, &patterns[i], scope));
        WALK(ds_walk_expr(v, &wheres[i], scope));
    }
    return true;
}

static bool walk_clauses(const DsVisitor *v, AstIfConfigClause *clauses, uint32_t count, const DsScope *scope);

static bool walk_cases(const DsVisitor *v, AstSwitchCase *cases, uint32_t count, const DsScope *scope) {
    for (uint32_t i = 0; i < count; i++) {
        AstSwitchCase *sc = &cases[i];
        bool shared = sc->directive && directive_of(sc) == sc->directive;
        WALK(walk_guarded_patterns(v, sc->patterns, sc->where_clauses, sc->pattern_count, scope));
        bool go = walk_stmts(v, sc->stmts, sc->stmt_count, scope);
        if (shared) sc->directive = directive_of(sc); /* a callback may have replaced it */
        WALK(go);
        if (!shared) WALK(ds_walk_expr(v, &sc->directive, scope));
        WALK(walk_clauses(v, sc->if_config, sc->if_config_count, scope));
    }
    return true;
}

static bool walk_clauses(const DsVisitor *v, AstIfConfigClause *clauses, uint32_t count, const DsScope *scope) {
    for (uint32_t i = 0; i < count; i++) {
        AstIfConfigClause *cl = &clauses[i];
        WALK(ds_walk_expr(v, &cl->condition, scope));
        WALK(walk_decls(v, cl->decls, cl->decl_count, scope));
        WALK(walk_stmts(v, cl->stmts, cl->stmt_count, scope));
        WALK(walk_cases(v, cl->cases, cl->case_count, scope));
        WALK(ds_walk_expr(v, &cl->chain, scope));
    }
    return true;
}

static bool walk_type(const DsVisitor *v, AstType **slot, const DsScope *scope) {
    if (!*slot) return true;
    DsWalk step = v->type ? v->type(v->ctx, slot, scope) : DS_GO;
    if (step != DS_GO || !*slot) return step != DS_STOP;
    AstType *t = *slot;
    switch (t->kind) {
        case TYPE_ERROR: case TYPE_SELF: case TYPE_ANY: return true;
        case TYPE_NAMED:
            WALK(walk_type(v, &t->as.named.base, scope));
            return walk_types(v, t->as.named.generic_args, t->as.named.generic_arg_count, scope);
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: case TYPE_OPAQUE: case TYPE_EXISTENTIAL:
        case TYPE_SUPPRESSED: case TYPE_PACK_EXPANSION: case TYPE_PACK_ELEMENT:
            return walk_type(v, &t->as.unary.inner, scope);
        case TYPE_DICT:
            WALK(walk_type(v, &t->as.dict.key, scope));
            return walk_type(v, &t->as.dict.value, scope);
        case TYPE_INLINE_ARRAY:
            WALK(ds_walk_expr(v, &t->as.inline_array.count_expr, scope));
            return walk_type(v, &t->as.inline_array.elem_type, scope);
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) {
                WALK(walk_type(v, &t->as.tuple.elems[i].type, scope));
            }
            return true;
        case TYPE_FUNC:
            WALK(walk_types(v, t->as.func.params, t->as.func.param_count, scope));
            WALK(walk_type(v, &t->as.func.throws_type, scope));
            return walk_type(v, &t->as.func.ret_type, scope);
        case TYPE_COMPOSITION: return walk_types(v, t->as.comp.types, t->as.comp.type_count, scope);
        case TYPE_ATTRIBUTED: return walk_type(v, &t->as.attributed.inner, scope);
        case TYPE_METATYPE: return walk_type(v, &t->as.metatype.base, scope);
    }
    return true;
}

static bool walk_pattern(const DsVisitor *v, AstPattern **slot, const DsScope *scope) {
    if (!*slot) return true;
    DsWalk step = v->pattern ? v->pattern(v->ctx, slot, scope) : DS_GO;
    if (step != DS_GO || !*slot) return step != DS_STOP;
    AstPattern *p = *slot;
    switch (p->kind) {
        case PAT_ERROR: case PAT_WILDCARD: case PAT_IDENT: return true;
        case PAT_VALUE_BINDING: return walk_pattern(v, &p->as.binding.inner, scope);
        case PAT_TUPLE:
            for (uint32_t i = 0; i < p->as.tuple.elem_count; i++) {
                WALK(walk_pattern(v, &p->as.tuple.elems[i].pat, scope));
            }
            return true;
        case PAT_ENUM_CASE:
            WALK(walk_type(v, &p->as.enum_case.type, scope));
            return walk_pattern(v, &p->as.enum_case.sub_pat, scope);
        case PAT_OPTIONAL: return walk_pattern(v, &p->as.optional.inner, scope);
        case PAT_IS:
            WALK(walk_pattern(v, &p->as.is_pat.sub, scope));
            return walk_type(v, &p->as.is_pat.type, scope);
        case PAT_EXPR: return ds_walk_expr(v, &p->as.expr_pat.expr, scope);
    }
    return true;
}

static bool walk_closure(const DsVisitor *v, AstExpr *e, const DsScope *outer) {
    /* What a capture list evaluates belongs to the code around the closure. */
    for (uint32_t i = 0; i < e->as.closure.capture_count; i++) {
        WALK(ds_walk_expr(v, &e->as.closure.captures[i].init, outer));
    }
    DsScope scope = { .parent = outer, .closure = e };
    for (uint32_t i = 0; i < e->as.closure.param_count; i++) {
        WALK(walk_type(v, &e->as.closure.params[i].type, &scope));
    }
    WALK(walk_type(v, &e->as.closure.throws_type, &scope));
    WALK(walk_type(v, &e->as.closure.ret_type, &scope));
    return walk_stmts(v, e->as.closure.body, e->as.closure.body_count, &scope);
}

/* All children but the left one. */
static bool walk_expr_children(const DsVisitor *v, AstExpr *e, const DsScope *scope) {
    switch (e->kind) {
        case EXPR_ERROR: case EXPR_INT: case EXPR_FLOAT: case EXPR_STRING: case EXPR_REGEX: case EXPR_BOOL:
        case EXPR_NIL: case EXPR_IDENT: case EXPR_IMPLICIT_MEMBER: case EXPR_SELF: case EXPR_SUPER:
        case EXPR_WILDCARD: case EXPR_MEMBER: case EXPR_OPTIONAL_CHAIN: case EXPR_FORCE_UNWRAP: case EXPR_AWAIT:
        case EXPR_UNSAFE: case EXPR_CONSUME: case EXPR_COPY: case EXPR_EACH: case EXPR_REPEAT: case EXPR_INOUT:
        case EXPR_TRY:
            return true;
        case EXPR_STRING_INTERP:
            for (uint32_t i = 0; i < e->as.interp.part_count; i++) {
                WALK(ds_walk_expr(v, &e->as.interp.parts[i], scope));
            }
            return true;
        case EXPR_CALL: case EXPR_SUBSCRIPT:
            WALK(walk_args(v, e->as.call.args, e->as.call.arg_count, scope));
            return walk_trailers(v, e->as.call.trailers, e->as.call.trailer_count, scope);
        case EXPR_SPECIALIZE:
            return walk_types(v, e->as.specialize.type_args, e->as.specialize.type_arg_count, scope);
        case EXPR_PREFIX: case EXPR_POSTFIX: case EXPR_BINARY: case EXPR_ASSIGN:
            return ds_walk_expr(v, &e->as.op_expr.rhs, scope);
        case EXPR_TERNARY:
            WALK(ds_walk_expr(v, &e->as.ternary.then_expr, scope));
            return ds_walk_expr(v, &e->as.ternary.else_expr, scope);
        case EXPR_CAST: return walk_type(v, &e->as.cast.type, scope);
        case EXPR_CLOSURE: return walk_closure(v, e, scope);
        case EXPR_TUPLE: return walk_args(v, e->as.tuple.elems, e->as.tuple.elem_count, scope);
        case EXPR_ARRAY:
            for (uint32_t i = 0; i < e->as.array.elem_count; i++) {
                WALK(ds_walk_expr(v, &e->as.array.elems[i], scope));
            }
            return true;
        case EXPR_DICT:
            for (uint32_t i = 0; i < e->as.dict.elem_count; i++) {
                WALK(ds_walk_expr(v, &e->as.dict.elems[i].key, scope));
                WALK(ds_walk_expr(v, &e->as.dict.elems[i].value, scope));
            }
            return true;
        case EXPR_KEYPATH:
            WALK(walk_type(v, &e->as.keypath.root_type, scope));
            for (uint32_t i = 0; i < e->as.keypath.comp_count; i++) {
                AstKeyPathComp *comp = &e->as.keypath.comps[i];
                WALK(walk_args(v, comp->args, comp->arg_count, scope));
                WALK(walk_types(v, comp->type_args, comp->type_arg_count, scope));
            }
            return true;
        case EXPR_POUND_EXPR:
            WALK(walk_types(v, e->as.pound.generic_args, e->as.pound.generic_arg_count, scope));
            WALK(walk_args(v, e->as.pound.args, e->as.pound.arg_count, scope));
            WALK(walk_trailers(v, e->as.pound.trailers, e->as.pound.trailer_count, scope));
            return !e->as.pound.expansion || ds_walk_expr(v, &e->as.pound.expansion, scope);
        case EXPR_IF: case EXPR_SWITCH: case EXPR_DO: return ds_walk_stmt(v, &e->as.stmt_expr.stmt, scope);
        case EXPR_IF_CONFIG:
            return walk_clauses(v, e->as.if_config.clauses, e->as.if_config.clause_count, scope);
        case EXPR_TYPE: return walk_type(v, &e->as.type_expr.type, scope);
    }
    return true;
}

/* The slots of one expression and of its left children, outermost first. */
typedef struct Spine {
    AstExpr **near[16];
    AstExpr ***slots;
    uint32_t count, cap;
} Spine;

static void spine_push(Spine *s, AstExpr **slot) {
    if (s->count == s->cap) {
        AstExpr ***bigger = (AstExpr ***)malloc(sizeof(AstExpr **) * s->cap * 2);
        if (!bigger) abort();
        memcpy(bigger, s->slots, sizeof(AstExpr **) * s->count);
        if (s->slots != s->near) free(s->slots);
        s->slots = bigger;
        s->cap *= 2;
    }
    s->slots[s->count++] = slot;
}

bool ds_walk_expr(const DsVisitor *v, AstExpr **slot, const DsScope *scope) {
    if (!*slot) return true;
    Spine spine = { .cap = 16 };
    spine.slots = spine.near;
    bool go = true;
    while (slot && *slot) { /* down: each node before its children */
        DsWalk step = v->expr ? v->expr(v->ctx, slot, scope) : DS_GO;
        go = step != DS_STOP;
        if (step != DS_GO || !*slot) break;
        spine_push(&spine, slot);
        slot = left_child(*slot);
    }
    while (go && spine.count > 0) { /* and up again: the left child of each is done */
        slot = spine.slots[--spine.count];
        go = walk_expr_children(v, *slot, scope);
        if (go && v->leave_expr) v->leave_expr(v->ctx, slot, scope);
    }
    if (spine.slots != spine.near) free(spine.slots);
    return go;
}

static bool walk_do(const DsVisitor *v, AstStmt *s, const DsScope *scope) {
    WALK(walk_type(v, &s->as.do_stmt.throws_type, scope));
    WALK(walk_stmts(v, s->as.do_stmt.body, s->as.do_stmt.body_count, scope));
    for (uint32_t i = 0; i < s->as.do_stmt.catch_count; i++) {
        AstCatchClause *cc = &s->as.do_stmt.catches[i];
        WALK(walk_guarded_patterns(v, cc->patterns, cc->where_clauses, cc->pattern_count, scope));
        WALK(walk_stmts(v, cc->body, cc->body_count, scope));
    }
    return true;
}

static bool walk_stmt_children(const DsVisitor *v, AstStmt *s, const DsScope *scope) {
    switch (s->kind) {
        case STMT_ERROR: case STMT_BREAK: case STMT_CONTINUE: case STMT_FALLTHROUGH: return true;
        case STMT_DECL: return ds_walk_decl(v, &s->as.decl, scope);
        case STMT_EXPR: case STMT_RETURN: case STMT_THROW: return ds_walk_expr(v, &s->as.expr, scope);
        case STMT_DEFER: return walk_stmts(v, s->as.block.body, s->as.block.body_count, scope);
        case STMT_IF: case STMT_GUARD:
            WALK(walk_conditions(v, s->as.if_stmt.conds, s->as.if_stmt.cond_count, scope));
            WALK(walk_stmts(v, s->as.if_stmt.then_body, s->as.if_stmt.then_count, scope));
            WALK(ds_walk_stmt(v, &s->as.if_stmt.else_if, scope));
            return walk_stmts(v, s->as.if_stmt.else_body, s->as.if_stmt.else_count, scope);
        case STMT_SWITCH:
            WALK(ds_walk_expr(v, &s->as.switch_stmt.subject, scope));
            return walk_cases(v, s->as.switch_stmt.cases, s->as.switch_stmt.case_count, scope);
        case STMT_FOR_IN:
            WALK(walk_pattern(v, &s->as.for_in.pattern, scope));
            WALK(walk_type(v, &s->as.for_in.type, scope));
            WALK(ds_walk_expr(v, &s->as.for_in.sequence, scope));
            WALK(ds_walk_expr(v, &s->as.for_in.where_expr, scope));
            return walk_stmts(v, s->as.for_in.body, s->as.for_in.body_count, scope);
        case STMT_WHILE:
            WALK(walk_conditions(v, s->as.while_stmt.conds, s->as.while_stmt.cond_count, scope));
            return walk_stmts(v, s->as.while_stmt.body, s->as.while_stmt.body_count, scope);
        case STMT_REPEAT_WHILE:
            WALK(walk_stmts(v, s->as.repeat_while.body, s->as.repeat_while.body_count, scope));
            return ds_walk_expr(v, &s->as.repeat_while.cond, scope);
        case STMT_DO: return walk_do(v, s, scope);
        case STMT_LABELED: return ds_walk_stmt(v, &s->as.labeled.stmt, scope);
        case STMT_IF_CONFIG:
            return walk_clauses(v, s->as.if_config.clauses, s->as.if_config.clause_count, scope);
    }
    return true;
}

bool ds_walk_stmt(const DsVisitor *v, AstStmt **slot, const DsScope *scope) {
    if (!*slot) return true;
    DsWalk step = v->stmt ? v->stmt(v->ctx, slot, scope) : DS_GO;
    if (step != DS_GO || !*slot) return step != DS_STOP;
    WALK(walk_stmt_children(v, *slot, scope));
    if (v->leave_stmt) v->leave_stmt(v->ctx, slot, scope);
    return true;
}

static bool walk_func(const DsVisitor *v, AstDecl *d, const DsScope *outer) {
    DsScope scope = { .parent = outer, .decl = d };
    WALK(walk_generics(v, &d->as.func_decl.generics, &scope));
    WALK(walk_params(v, d->as.func_decl.params, d->as.func_decl.param_count, &scope));
    WALK(walk_type(v, &d->as.func_decl.throws_type, &scope));
    WALK(walk_generics(v, &d->as.func_decl.ret_generics, &scope));
    WALK(walk_type(v, &d->as.func_decl.ret_type, &scope));
    WALK(walk_where(v, &d->as.func_decl.where_clause, &scope));
    WALK(walk_stmts(v, d->as.func_decl.body, d->as.func_decl.body_count, &scope));
    return walk_accessors(v, d, d->as.func_decl.accessors, d->as.func_decl.accessor_count, &scope);
}

static bool walk_type_decl(const DsVisitor *v, AstDecl *d, const DsScope *outer) {
    DsScope scope = { .parent = outer, .decl = d };
    WALK(walk_type(v, &d->as.type_decl.ext_type, &scope));
    WALK(walk_generics(v, &d->as.type_decl.generics, &scope));
    WALK(walk_types(v, d->as.type_decl.inherits, d->as.type_decl.inherit_count, &scope));
    WALK(walk_where(v, &d->as.type_decl.where_clause, &scope));
    return walk_decls(v, d->as.type_decl.members, d->as.type_decl.member_count, &scope);
}

static bool walk_var(const DsVisitor *v, AstDecl *d, const DsScope *scope) {
    for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
        AstPatternBinding *b = &d->as.var_decl.bindings[i];
        WALK(walk_pattern(v, &b->pattern, scope));
        WALK(walk_type(v, &b->type, scope));
        WALK(ds_walk_expr(v, &b->init, scope));
        WALK(walk_accessors(v, d, b->accessors, b->accessor_count, scope));
    }
    return true;
}

static bool walk_decl_children(const DsVisitor *v, AstDecl *d, const DsScope *scope) {
    switch (d->kind) {
        case DECL_ERROR: case DECL_IMPORT: case DECL_PRECEDENCEGROUP: case DECL_OPERATOR: return true;
        case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM: case DECL_PROTOCOL: case DECL_EXTENSION:
            return walk_type_decl(v, d, scope);
        case DECL_ENUM_CASE:
            for (uint32_t i = 0; i < d->as.enum_case.elem_count; i++) {
                AstEnumCaseElem *el = &d->as.enum_case.elems[i];
                WALK(walk_params(v, el->assoc_params, el->assoc_count, scope));
                WALK(ds_walk_expr(v, &el->raw_value, scope));
            }
            return true;
        case DECL_FUNC: case DECL_INIT: case DECL_DEINIT: case DECL_SUBSCRIPT: return walk_func(v, d, scope);
        case DECL_VAR: case DECL_LET: return walk_var(v, d, scope);
        case DECL_TYPEALIAS: case DECL_ASSOCIATEDTYPE:
            WALK(walk_generics(v, &d->as.alias_decl.generics, scope));
            WALK(walk_types(v, d->as.alias_decl.inherits, d->as.alias_decl.inherit_count, scope));
            WALK(walk_type(v, &d->as.alias_decl.aliased_type, scope));
            return walk_where(v, &d->as.alias_decl.where_clause, scope);
        case DECL_MACRO:
            WALK(walk_generics(v, &d->as.macro_decl.generics, scope));
            WALK(walk_params(v, d->as.macro_decl.params, d->as.macro_decl.param_count, scope));
            WALK(walk_type(v, &d->as.macro_decl.ret_type, scope));
            WALK(ds_walk_expr(v, &d->as.macro_decl.init, scope));
            return walk_where(v, &d->as.macro_decl.where_clause, scope);
        case DECL_POUND_EXPR: return ds_walk_expr(v, &d->as.pound_decl.expr, scope);
        case DECL_IF_CONFIG:
            return walk_clauses(v, d->as.if_config.clauses, d->as.if_config.clause_count, scope);
        case DECL_STMT: return ds_walk_stmt(v, &d->as.stmt_decl.stmt, scope);
    }
    return true;
}

bool ds_walk_decl(const DsVisitor *v, AstDecl **slot, const DsScope *scope) {
    if (!*slot) return true;
    DsWalk step = v->decl ? v->decl(v->ctx, slot, scope) : DS_GO;
    if (step != DS_GO || !*slot) return step != DS_STOP;
    WALK(walk_decl_children(v, *slot, scope));
    if (v->leave_decl) v->leave_decl(v->ctx, slot, scope);
    return true;
}

bool ds_walk_file(const DsVisitor *v, SourceFile *sf) {
    return walk_decls(v, sf->decls, sf->decl_count, NULL);
}

/* ---- Attributes: the tree has only their text ---- */

static DsWalk stop_at_open_grouping(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)ctx;
    (void)scope;
    return (*slot)->fold_error ? DS_STOP : DS_GO;
}

/* Parses `before` + `text`, which must be one item of a file. The places in the result still refer to that text. */
static AstDecl *parse_one_item(Arena *a, const char *before, StrView text) {
    size_t skip = strlen(before);
    char *src = (char *)arena_alloc(a, skip + text.len + 2, 1);
    memcpy(src, before, skip);
    memcpy(src + skip, text.ptr, text.len);
    memcpy(src + skip + text.len, "\n", 2);
    ParseResult result;
    SourceFile *sf = parse_source_file(a, src, (uint32_t)(skip + text.len + 1), &result);
    if (!sf || !result.ok || sf->decl_count != 1) return NULL;
    /* How an operator that the text does not declare groups with its neighbours is not known here. */
    DsVisitor v = { .expr = stop_at_open_grouping };
    return ds_walk_file(&v, sf) ? sf->decls[0] : NULL;
}

static StrView attr_name(const AstAttr *a) {
    bool at = a->name.len > 0 && a->name.ptr[0] == '@';
    return at ? sv_make(a->name.ptr + 1, a->name.len - 1) : a->name;
}

/* Where the text `len` bytes after the start of `text` is, if the text starts at `loc`. */
static SrcLoc loc_after(SrcLoc loc, StrView text, uint32_t len) {
    for (uint32_t i = 0; i < len; i++) {
        loc.col = text.ptr[i] == '\n' ? 1 : loc.col + 1;
        loc.line += text.ptr[i] == '\n';
    }
    loc.offset += len;
    return loc;
}

AstType *ds_attr_type(DsCtx *c, const AstAttr *attr) {
    static const char k_before[] = "typealias A=";
    StrView name = attr_name(attr);
    AstDecl *d = name.len ? parse_one_item(c->arena, k_before, name) : NULL;
    if (!d || d->kind != DECL_TYPEALIAS || !d->as.alias_decl.aliased_type) return NULL;
    if (d->as.alias_decl.aliased_type->kind != TYPE_NAMED) return NULL;
    Copier k = { .arena = c->arena, .relocate = true, .skip = sizeof(k_before) - 1 };
    k.origin = loc_after(attr->loc, attr->name, attr->name.len - name.len);
    return copy_type(&k, d->as.alias_decl.aliased_type);
}

bool ds_parse_attr_args(DsCtx *c, const AstAttr *attr, AstCallArg **out, uint32_t *count) {
    static const char k_before[] = "f";
    *out = NULL;
    *count = 0;
    if (!attr->has_args) return true;
    AstDecl *d = parse_one_item(c->arena, k_before, attr->raw_args);
    if (!d || d->kind != DECL_STMT || d->as.stmt_decl.stmt->kind != STMT_EXPR) return false;
    AstExpr *call = d->as.stmt_decl.stmt->as.expr;
    if (call->kind != EXPR_CALL || call->as.call.trailer_count > 0 || call->as.call.callee->kind != EXPR_IDENT) {
        return false;
    }
    for (uint32_t i = 0; i < call->as.call.arg_count; i++) {
        if (!call->as.call.args[i].value) return false; /* `(a:b:)` names a declaration */
    }
    Copier k = { .arena = c->arena, .relocate = true, .skip = sizeof(k_before) - 1, .origin = attr->loc };
    /* Text that was put together by a pass has no place of its own. */
    bool adjacent = (uintptr_t)attr->raw_args.ptr == (uintptr_t)attr->name.ptr + attr->name.len;
    if (adjacent) k.origin = loc_after(attr->loc, attr->name, attr->name.len);
    copy_args(&k, &call->as.call.args, call->as.call.arg_count);
    *out = call->as.call.args;
    *count = call->as.call.arg_count;
    return true;
}

/* ==== Facts from the declarations in the files ====
 *
 * One walk builds an index of every named declaration with the scope it is in. Names are then looked up as the language
 * does it: from the innermost scope outwards, through extensions, superclasses, protocols and type aliases. Whatever
 * has more than one meaning, or could come from a module that is not here, is "not known". */

typedef struct Nominal Nominal;

/* A place that names are declared in: a file, a type or an extension of it, a function, a closure, a statement. */
typedef struct Scope {
    struct Scope *up;
    AstDecl *decl;          /* NULL for the module, a closure or a statement */
    Nominal *nominal;       /* of a type or an extension */
    AstStmt *stmt;
    uint32_t file;
    bool is_file;           /* only says where one is: names at the top of a file are in the module's scope */
} Scope;

/* A type that is declared in the files, or one from elsewhere that they extend (`decl` is NULL then). */
struct Nominal {
    StrView name;           /* of one from elsewhere: as the extension spells it */
    AstDecl *decl;
    Scope *own;
    Scope *in;
    DsVec extensions;       /* Scope */
    DsVec conforming;       /* those of them that name a protocol: few, also of a type with thousands of extensions */
    Nominal *next;          /* the next one from elsewhere */
};

typedef enum EntryKind { ENTRY_TYPE, ENTRY_ALIAS, ENTRY_ASSOCIATED, ENTRY_MACRO, ENTRY_FUNC, ENTRY_VALUE } EntryKind;

typedef struct Entry {
    EntryKind kind;
    StrView name;
    AstDecl *decl;
    Scope *in;
    Scope *own;             /* of types and functions */
    AstType *type;          /* of a value, NULL if it is not written */
    AstExpr *init;          /* of a value without a type */
    uint32_t file;
    bool conditional;       /* in a `#if` */
    uint32_t hash;          /* of the name */
    struct Entry *next;     /* first entries of other names in the same bucket of `names` */
    struct Entry *same;     /* the next one with this name, anywhere */
    uint32_t same_count;    /* of the first one: how many there are */
    struct Entry *near;     /* same bucket of `places` */
} Entry;

/* Where a closure is an argument. */
typedef struct ClosureUse {
    AstExpr *closure, *call;
    Scope *scope;
    bool direct;            /* the argument itself, not a part of it */
    struct ClosureUse *next; /* the next one at the same offset of some file */
} ClosureUse;

typedef struct PtrMap {
    const void **keys;
    void **values;
    uint32_t count, cap;
} PtrMap;

typedef struct Index {
    DsFacts facts;
    DsCtx c;                /* for the node builders */
    Scope module;
    Entry **names;          /* by name: one entry of each, the others behind it. A power of two of buckets */
    uint32_t name_count, names_cap;
    Entry **places;         /* by name and scope: common names such as `value` are in thousands of scopes */
    uint32_t entry_count, places_cap;
    Nominal *foreign;
    DsVec extensions;       /* Scope, until their types are known */
    PtrMap attr_scopes;     /* text of an attribute's name -> Scope */
    PtrMap scopes;          /* type or extension -> Scope */
    PtrMap closures;        /* closure -> ClosureUse */
    PtrMap uses;            /* offset + 1 -> ClosureUse */
    PtrMap inits;           /* initial value without a written type -> Scope */
    bool other_modules;     /* some file imports more than the standard library */
    /* while indexing */
    Scope *at;
    uint32_t file;
    uint32_t conditions;
} Index;

static bool sv_in(StrView s, const char *const *list) {
    for (; *list; list++) {
        if (sv_eq_cstr(s, *list)) return true;
    }
    return false;
}

static uint32_t ptr_slot(const PtrMap *m, const void *key) {
    uint64_t h = (uint64_t)(uintptr_t)key * 0x9E3779B97F4A7C15u;
    uint32_t i = (uint32_t)(h >> 32) & (m->cap - 1);
    while (m->keys[i] && m->keys[i] != key) i = (i + 1) & (m->cap - 1);
    return i;
}

static void *ptr_get(const PtrMap *m, const void *key) {
    if (m->cap == 0 || !key) return NULL;
    uint32_t i = ptr_slot(m, key);
    return m->keys[i] ? m->values[i] : NULL;
}

static void ptr_put(Arena *a, PtrMap *m, const void *key, void *value) {
    if ((m->count + 1) * 2 > m->cap) {
        PtrMap bigger = { .cap = m->cap ? m->cap * 2 : 64 };
        bigger.keys = ARENA_ALLOC_N(a, const void *, bigger.cap);
        bigger.values = ARENA_ALLOC_N(a, void *, bigger.cap);
        for (uint32_t i = 0; i < m->cap; i++) {
            if (m->keys[i]) ptr_put(a, &bigger, m->keys[i], m->values[i]);
        }
        *m = bigger;
    }
    uint32_t i = ptr_slot(m, key);
    if (!m->keys[i]) m->count++;
    m->keys[i] = key;
    m->values[i] = value;
}

/* ---- Building the index ---- */

static uint32_t place_hash(uint32_t name_hash, const Scope *in) {
    const uint64_t h = ((uint64_t)(uintptr_t)in ^ name_hash) * 0x9E3779B97F4A7C15u;
    return (uint32_t)(h >> 32);
}

static void grow_names(Index *x) {
    const uint32_t bigger = x->names_cap ? x->names_cap * 2 : 256;
    Entry **fresh = ARENA_ALLOC_N(x->c.arena, Entry *, bigger);
    for (uint32_t i = 0; i < x->names_cap; i++) {
        for (Entry *e = x->names[i], *next; e; e = next) {
            next = e->next;
            e->next = fresh[e->hash & (bigger - 1)];
            fresh[e->hash & (bigger - 1)] = e;
        }
    }
    x->names = fresh;
    x->names_cap = bigger;
}

static void grow_places(Index *x) {
    const uint32_t bigger = x->places_cap ? x->places_cap * 2 : 256;
    Entry **fresh = ARENA_ALLOC_N(x->c.arena, Entry *, bigger);
    for (uint32_t i = 0; i < x->places_cap; i++) {
        for (Entry *e = x->places[i], *next; e; e = next) {
            const uint32_t b = place_hash(e->hash, e->in) & (bigger - 1);
            next = e->near;
            e->near = fresh[b];
            fresh[b] = e;
        }
    }
    x->places = fresh;
    x->places_cap = bigger;
}

/* The scope that a declaration at the current place adds its name to. */
static Scope *home(Index *x) {
    return x->at->is_file ? &x->module : x->at;
}

static bool has_name(const Entry *e, StrView name, uint32_t hash) {
    return e->hash == hash && sv_eq(e->name, name);
}

/* An entry of that name; the others are behind it, in `same`. */
static Entry *first_named(const Index *x, StrView name) {
    const uint32_t hash = sv_hash(name);
    Entry *e = x->names_cap ? x->names[hash & (x->names_cap - 1)] : NULL;
    while (e && !has_name(e, name, hash)) e = e->next;
    return e;
}

/* The entries of that name in one scope: the first, and the one after `e`. */
static Entry *first_in(const Index *x, StrView name, const Scope *in) {
    const uint32_t hash = sv_hash(name);
    Entry *e = x->places_cap ? x->places[place_hash(hash, in) & (x->places_cap - 1)] : NULL;
    while (e && !(e->in == in && has_name(e, name, hash))) e = e->near;
    return e;
}

static Entry *next_in(const Entry *e) {
    Entry *n = e->near;
    while (n && !(n->in == e->in && has_name(n, e->name, e->hash))) n = n->near;
    return n;
}

static Entry *add_entry(Index *x, EntryKind kind, StrView name, AstDecl *decl) {
    if (x->name_count >= x->names_cap) grow_names(x);
    if (x->entry_count >= x->places_cap) grow_places(x);
    Entry *e = ARENA_ALLOC(x->c.arena, Entry), *first = first_named(x, name);
    *e = (Entry){ .kind = kind, .name = name, .decl = decl, .in = home(x), .file = x->file, .hash = sv_hash(name) };
    e->conditional = x->conditions > 0;
    if (first) {
        e->same = first->same;
        first->same = e;
        first->same_count++;
    } else {
        Entry **bucket = &x->names[e->hash & (x->names_cap - 1)];
        e->next = *bucket;
        e->same_count = 1;
        *bucket = e;
        x->name_count++;
    }
    Entry **place = &x->places[place_hash(e->hash, e->in) & (x->places_cap - 1)];
    e->near = *place;
    *place = e;
    x->entry_count++;
    return e;
}

static Scope *enter_scope(Index *x, AstDecl *decl, AstStmt *stmt) {
    Scope *s = ARENA_ALLOC(x->c.arena, Scope);
    *s = (Scope){ .up = x->at, .decl = decl, .stmt = stmt, .file = x->file };
    x->at = s;
    return s;
}

static void note_attrs(Index *x, const AstAttrList *attrs, Scope *scope) {
    for (uint32_t i = 0; i < attrs->count; i++) ptr_put(x->c.arena, &x->attr_scopes, attrs->items[i].name.ptr, scope);
}

static void note_params(Index *x, AstParam *params, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        note_attrs(x, &params[i].attrs, x->at);
        if (params[i].name.name.len == 0) continue;
        Entry *e = add_entry(x, ENTRY_VALUE, params[i].name.name, NULL);
        e->type = params[i].is_variadic ? NULL : params[i].type;
    }
}

static void note_generics(Index *x, const AstGenericClause *g) {
    for (uint32_t i = 0; i < g->param_count; i++) note_attrs(x, &g->params[i].attrs, x->at);
}

static void note_accessors(Index *x, const AstAccessor *accessors, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) note_attrs(x, &accessors[i].attrs, x->at);
}

static const AstIdent *binding_name(const AstPatternBinding *b) {
    return b->pattern && b->pattern->kind == PAT_IDENT ? &b->pattern->as.ident : NULL;
}

static bool is_type_decl(const AstDecl *d) {
    return d->kind >= DECL_STRUCT && d->kind <= DECL_EXTENSION;
}

static void note_type_decl(Index *x, AstDecl *d) {
    Entry *e = d->kind == DECL_EXTENSION ? NULL : add_entry(x, ENTRY_TYPE, d->as.type_decl.name.name, d);
    Scope *outer = x->at, *own = enter_scope(x, d, NULL);
    note_generics(x, &d->as.type_decl.generics);
    ptr_put(x->c.arena, &x->scopes, d, own);
    if (!e) {
        ds_push(&x->c, &x->extensions, own);
        return;
    }
    Nominal *n = ARENA_ALLOC(x->c.arena, Nominal);
    *n = (Nominal){ .name = e->name, .decl = d, .own = own, .in = outer };
    e->own = own;
    own->nominal = n;
}

static void note_func(Index *x, AstDecl *d) {
    static const char *const k_names[] = { "init", "deinit", "subscript" };
    StrView name = d->kind == DECL_FUNC ? d->as.func_decl.name.name : sv_from_cstr(k_names[d->kind - DECL_INIT]);
    Entry *e = add_entry(x, ENTRY_FUNC, name, d);
    e->own = enter_scope(x, d, NULL);
    note_generics(x, &d->as.func_decl.generics);
    note_params(x, d->as.func_decl.params, d->as.func_decl.param_count);
    note_accessors(x, d->as.func_decl.accessors, d->as.func_decl.accessor_count);
}

static void note_var(Index *x, AstDecl *d) {
    for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
        AstPatternBinding *b = &d->as.var_decl.bindings[i];
        const AstIdent *name = binding_name(b);
        if (name) {
            Entry *e = add_entry(x, ENTRY_VALUE, name->name, d);
            e->type = b->type;
            e->init = b->type ? NULL : b->init;
        }
        if (name && b->init && !b->type) ptr_put(x->c.arena, &x->inits, b->init, x->at);
        note_accessors(x, b->accessors, b->accessor_count);
    }
}

static void note_import(Index *x, const AstDecl *d) {
    static const char *const k_language[] = { "Swift", "_Concurrency", "_StringProcessing", "Synchronization",
                                              "Darwin", "Glibc", "Musl", NULL };
    if (!sv_in(d->as.import_decl.path, k_language)) x->other_modules = true;
}

static DsWalk index_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)scope;
    Index *x = (Index *)ctx;
    AstDecl *d = *slot;
    note_attrs(x, &d->attrs, x->at);
    switch (d->kind) {
        case DECL_IMPORT: note_import(x, d); break;
        case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM: case DECL_PROTOCOL: case DECL_EXTENSION:
            note_type_decl(x, d);
            break;
        case DECL_FUNC: case DECL_INIT: case DECL_DEINIT: case DECL_SUBSCRIPT: note_func(x, d); break;
        case DECL_VAR: case DECL_LET: note_var(x, d); break;
        case DECL_ENUM_CASE:
            for (uint32_t i = 0; i < d->as.enum_case.elem_count; i++) {
                add_entry(x, ENTRY_VALUE, d->as.enum_case.elems[i].name.name, d);
            }
            break;
        case DECL_TYPEALIAS: add_entry(x, ENTRY_ALIAS, d->as.alias_decl.name.name, d); break;
        case DECL_ASSOCIATEDTYPE: add_entry(x, ENTRY_ASSOCIATED, d->as.alias_decl.name.name, d); break;
        case DECL_MACRO:
            if (d->as.macro_decl.name.name.len > 0) add_entry(x, ENTRY_MACRO, d->as.macro_decl.name.name, d);
            break;
        case DECL_IF_CONFIG: x->conditions++; break;
        default: break;
    }
    return DS_GO;
}

static void leave_index_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)scope;
    Index *x = (Index *)ctx;
    if (is_type_decl(*slot) || ((*slot)->kind >= DECL_FUNC && (*slot)->kind <= DECL_SUBSCRIPT)) x->at = x->at->up;
    if ((*slot)->kind == DECL_IF_CONFIG) x->conditions--;
}

/* Statements that names in them do not leave. */
static bool has_block(const AstStmt *s) {
    return s->kind == STMT_IF || s->kind == STMT_DEFER || (s->kind >= STMT_SWITCH && s->kind <= STMT_DO);
}

static DsWalk index_stmt(void *ctx, AstStmt **slot, const DsScope *scope) {
    (void)scope;
    Index *x = (Index *)ctx;
    if (has_block(*slot)) enter_scope(x, NULL, *slot);
    if ((*slot)->kind == STMT_IF_CONFIG) x->conditions++;
    return DS_GO;
}

static void leave_index_stmt(void *ctx, AstStmt **slot, const DsScope *scope) {
    (void)scope;
    Index *x = (Index *)ctx;
    if (has_block(*slot)) x->at = x->at->up;
    if ((*slot)->kind == STMT_IF_CONFIG) x->conditions--;
}

static const void *offset_key(const AstExpr *closure) {
    return (const void *)((uintptr_t)closure->loc.offset + 1);
}

static void note_use(Index *x, ClosureUse *use) {
    use->next = (ClosureUse *)ptr_get(&x->uses, offset_key(use->closure));
    ptr_put(x->c.arena, &x->uses, offset_key(use->closure), use);
    ptr_put(x->c.arena, &x->closures, use->closure, use);
}

static void note_closure_arg(Index *x, AstExpr *arg, AstExpr *call) {
    bool direct = true;
    while (arg && arg->kind == EXPR_TUPLE && arg->as.tuple.elem_count == 1) {
        arg = arg->as.tuple.elems[0].value;
        direct = false;
    }
    if (!arg) return;
    if (arg->kind == EXPR_TERNARY) {
        note_closure_arg(x, arg->as.ternary.then_expr, call);
        note_closure_arg(x, arg->as.ternary.else_expr, call);
        direct = false;
        return;
    }
    if (arg->kind != EXPR_CLOSURE) return;
    ClosureUse *use = ARENA_ALLOC(x->c.arena, ClosureUse);
    *use = (ClosureUse){ .closure = arg, .call = call, .scope = x->at, .direct = direct };
    note_use(x, use);
}

static void note_closure(Index *x, AstExpr *e) {
    if (!ptr_get(&x->closures, e)) { /* no argument: an outer node would have noted it */
        ClosureUse *use = ARENA_ALLOC(x->c.arena, ClosureUse);
        *use = (ClosureUse){ .closure = e, .scope = x->at };
        note_use(x, use);
    }
    enter_scope(x, NULL, NULL);
    note_attrs(x, &e->as.closure.attrs, x->at);
    for (uint32_t i = 0; i < e->as.closure.capture_count; i++) {
        const AstCaptureItem *item = &e->as.closure.captures[i];
        if (item->init) add_entry(x, ENTRY_VALUE, item->name.name, NULL);
    }
    for (uint32_t i = 0; i < e->as.closure.param_count; i++) {
        const AstClosureParam *p = &e->as.closure.params[i];
        note_attrs(x, &p->attrs, x->at);
        const AstIdent *name = p->second_name.name.len ? &p->second_name : &p->first_name;
        if (name->name.len) add_entry(x, ENTRY_VALUE, name->name, NULL)->type = p->is_variadic ? NULL : p->type;
    }
}

static DsWalk index_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    Index *x = (Index *)ctx;
    AstExpr *e = *slot;
    if (e->kind == EXPR_CALL || e->kind == EXPR_SUBSCRIPT) {
        for (uint32_t i = 0; i < e->as.call.arg_count; i++) note_closure_arg(x, e->as.call.args[i].value, e);
        for (uint32_t i = 0; i < e->as.call.trailer_count; i++) note_closure_arg(x, e->as.call.trailers[i].closure, e);
    } else if (e->kind == EXPR_POUND_EXPR) {
        for (uint32_t i = 0; i < e->as.pound.arg_count; i++) note_closure_arg(x, e->as.pound.args[i].value, e);
        for (uint32_t i = 0; i < e->as.pound.trailer_count; i++) note_closure_arg(x, e->as.pound.trailers[i].closure, e);
    } else if (e->kind == EXPR_CLOSURE) {
        note_closure(x, e);
    }
    return DS_GO;
}

static void leave_index_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    if ((*slot)->kind == EXPR_CLOSURE) ((Index *)ctx)->at = ((Index *)ctx)->at->up;
}

static DsWalk index_type(void *ctx, AstType **slot, const DsScope *scope) {
    (void)scope;
    if ((*slot)->kind == TYPE_ATTRIBUTED) note_attrs((Index *)ctx, &(*slot)->as.attributed.attrs, ((Index *)ctx)->at);
    return DS_GO;
}

static DsWalk index_pattern(void *ctx, AstPattern **slot, const DsScope *scope) {
    (void)scope;
    Index *x = (Index *)ctx;
    if ((*slot)->kind != PAT_IDENT) return DS_GO;
    /* Variables of declarations have been noted already, with their types. */
    for (const Entry *e = first_in(x, (*slot)->as.ident.name, home(x)); e; e = next_in(e)) {
        if (e->name.ptr == (*slot)->as.ident.name.ptr) return DS_GO;
    }
    add_entry(x, ENTRY_VALUE, (*slot)->as.ident.name, NULL);
    return DS_GO;
}

/* ---- Looking up names ---- */

typedef enum Lookup { LOOKUP_NONE = 0, LOOKUP_ONE, LOOKUP_UNCLEAR } Lookup;

typedef struct Found {
    Lookup state;           /* NONE: not declared in the files */
    Entry *entry;           /* behind all aliases */
    Nominal *nominal;       /* if the entry is a type */
    const AstType *type;    /* what names the entry; behind an alias, with the arguments that it fixes */
    Scope *at;              /* where `type` is to be read */
    bool aliased;
} Found;

typedef struct Chain {      /* the types whose members are being collected, against cycles */
    const struct Chain *up;
    const Nominal *nominal;
} Chain;

#define MAX_ALIASES 32      /* a longer chain is taken for a cycle, and refused */

static Found find_type(Index *x, Scope *at, const AstType *t, int depth);

static bool is_private_elsewhere(const Entry *e, const Scope *at) {
    return e->decl && (e->decl->mods & (MOD_PRIVATE | MOD_FILEPRIVATE)) && e->file != at->file;
}

/* Entries named `name` in the type itself and its extensions. */
static void own_members(Index *x, const Nominal *n, StrView name, DsVec *out) {
    Entry *first = first_named(x, name);
    if (!first) return;
    if (first->same_count <= n->extensions.count + 1) {
        for (Entry *e = first; e; e = e->same) {
            if (e->in->nominal == n) ds_push(&x->c, out, e);
        }
        return;
    }
    for (Entry *e = n->own ? first_in(x, name, n->own) : NULL; e; e = next_in(e)) ds_push(&x->c, out, e);
    for (uint32_t i = 0; i < n->extensions.count; i++) {
        const Scope *ext = (const Scope *)n->extensions.items[i];
        for (Entry *e = first_in(x, name, ext); e; e = next_in(e)) ds_push(&x->c, out, e);
    }
}

/* Protocols of the language and its library that add no members that matter here: no types, builders or functions that
 * take a closure. */
static bool is_harmless_protocol(const AstType *t) {
    static const char *const k_names[] = {
        "Sendable", "Equatable", "Hashable", "Comparable", "AnyObject", "Copyable", "Escapable", "BitwiseCopyable",
        "Error", "CustomStringConvertible", "CustomDebugStringConvertible", "Identifiable", "Codable", "Encodable",
        "Decodable", "CaseIterable", "RawRepresentable", "Actor", "CodingKey", "class", "ExpressibleByStringLiteral",
        "ExpressibleByIntegerLiteral", "ExpressibleByFloatLiteral", "ExpressibleByBooleanLiteral",
        "ExpressibleByArrayLiteral", "ExpressibleByDictionaryLiteral", "ExpressibleByNilLiteral",
        "ExpressibleByStringInterpolation", NULL
    };
    static const char *const k_raw_types[] = { "Int", "UInt", "Int8", "UInt8", "Int16", "UInt16", "Int32", "UInt32",
                                               "Int64", "UInt64", "Double", "Float", "String", "Character", NULL };
    while (t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
    if (t->kind == TYPE_SUPPRESSED) return true;
    if (t->kind == TYPE_COMPOSITION) {
        for (uint32_t i = 0; i < t->as.comp.type_count; i++) {
            if (!is_harmless_protocol(t->as.comp.types[i])) return false;
        }
        return true;
    }
    if (t->kind != TYPE_NAMED || t->as.named.generic_arg_count > 0) return false;
    const AstType *base = t->as.named.base;
    if (base && (base->kind != TYPE_NAMED || !sv_eq_cstr(base->as.named.name.name, "Swift"))) return false;
    return sv_in(t->as.named.name.name, k_names) || sv_in(t->as.named.name.name, k_raw_types);
}

/* The types that `t`, in the inheritance clause at `at`, stands for. False if one of them is not declared here and may
 * have members that matter. */
static bool supertypes_of(Index *x, Scope *at, const AstType *t, DsVec *out, int depth) {
    while (t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
    bool known = true;
    if (t->kind == TYPE_COMPOSITION) {
        for (uint32_t i = 0; i < t->as.comp.type_count; i++) {
            known &= supertypes_of(x, at, t->as.comp.types[i], out, depth);
        }
        return known;
    }
    Found f = t->kind == TYPE_NAMED ? find_type(x, at, t, depth + 1) : (Found){ .state = LOOKUP_NONE };
    if (f.nominal) {
        ds_push(&x->c, out, f.nominal);
        return true;
    }
    if (f.state == LOOKUP_NONE && f.aliased && f.type && depth < MAX_ALIASES) {
        return supertypes_of(x, f.at, f.type, out, depth + 1); /* an alias of a composition, or of a type elsewhere */
    }
    return f.state == LOOKUP_NONE && is_harmless_protocol(t);
}

/* The types that `n` inherits from or conforms to directly. */
static bool direct_supertypes(Index *x, const Nominal *n, DsVec *out, int depth) {
    bool known = n->decl != NULL;
    if (n->decl) {
        for (uint32_t i = 0; i < n->decl->as.type_decl.inherit_count; i++) {
            known &= supertypes_of(x, n->in, n->decl->as.type_decl.inherits[i], out, depth);
        }
    }
    for (uint32_t i = 0; i < n->conforming.count; i++) {
        Scope *ext = (Scope *)n->conforming.items[i];
        for (uint32_t j = 0; j < ext->decl->as.type_decl.inherit_count; j++) {
            known &= supertypes_of(x, ext->up, ext->decl->as.type_decl.inherits[j], out, depth);
        }
    }
    return known;
}

static bool in_chain(const Chain *chain, const Nominal *n) {
    for (; chain; chain = chain->up) {
        if (chain->nominal == n) return true;
    }
    return false;
}

/* All supertypes of `n`, itself first. False if some are not known. */
static bool add_all_types(Index *x, Nominal *n, const Chain *up, DsVec *out, int depth) {
    if (in_chain(up, n) || depth > MAX_ALIASES) return depth <= MAX_ALIASES;
    for (uint32_t i = 0; i < out->count; i++) {
        if (out->items[i] == n) return true;
    }
    ds_push(&x->c, out, n);
    Chain here = { up, n };
    DsVec direct = {0};
    bool known = direct_supertypes(x, n, &direct, depth);
    for (uint32_t i = 0; i < direct.count; i++) {
        known &= add_all_types(x, (Nominal *)direct.items[i], &here, out, depth + 1);
    }
    return known;
}

static bool same_full_name(const AstDecl *a, const AstDecl *b);

/* A requirement is met by the function of that name in the type itself, and calls go there. So do they if a method is
 * overridden. */
static bool is_hidden(const Entry *e, const DsVec *nearer) {
    bool is_requirement = e->in->decl && e->in->decl->kind == DECL_PROTOCOL;
    for (uint32_t i = 0; i < nearer->count; i++) {
        const Entry *n = (const Entry *)nearer->items[i];
        if (e->kind != ENTRY_FUNC || n->kind != ENTRY_FUNC || e->decl->kind == DECL_INIT) continue;
        if (n->in == e->in || !same_full_name(e->decl, n->decl)) continue;
        if (is_requirement || (n->decl->mods & MOD_OVERRIDE)) return true;
    }
    return false;
}

/* Entries named `name` in `n` and in what it inherits from. False if there may be more elsewhere. */
static bool all_members(Index *x, Nominal *n, StrView name, DsVec *out, int depth) {
    own_members(x, n, name, out);
    DsVec types = {0};
    bool known = add_all_types(x, n, NULL, &types, depth);
    for (uint32_t i = 1; i < types.count; i++) {
        DsVec inherited = {0};
        own_members(x, (Nominal *)types.items[i], name, &inherited);
        for (uint32_t j = 0; j < inherited.count; j++) {
            if (!is_hidden((Entry *)inherited.items[j], out)) ds_push(&x->c, out, inherited.items[j]);
        }
    }
    return known;
}

static bool is_type_entry(const Entry *e) {
    return e->kind == ENTRY_TYPE || e->kind == ENTRY_ALIAS || e->kind == ENTRY_ASSOCIATED || e->kind == ENTRY_MACRO;
}

/* The one type among `entries`; UNCLEAR if there are more. */
static Lookup only_type(const DsVec *entries, const Scope *at, Entry **out) {
    *out = NULL;
    for (uint32_t i = 0; i < entries->count; i++) {
        Entry *e = (Entry *)entries->items[i];
        if (!is_type_entry(e) || is_private_elsewhere(e, at)) continue;
        if (*out) return LOOKUP_UNCLEAR;
        *out = e;
    }
    return *out ? LOOKUP_ONE : LOOKUP_NONE;
}

static const AstGenericClause *generics_of(const AstDecl *d) {
    if (is_type_decl(d)) return &d->as.type_decl.generics;
    if (d->kind >= DECL_FUNC && d->kind <= DECL_SUBSCRIPT) return &d->as.func_decl.generics;
    return NULL;
}

static bool declares_generic(const AstDecl *d, StrView name) {
    const AstGenericClause *g = d && d->kind != DECL_PROTOCOL ? generics_of(d) : NULL;
    for (uint32_t i = 0; g && i < g->param_count; i++) {
        if (sv_eq(g->params[i].name.name, name)) return true;
    }
    return false;
}

/* A type by its simple name. */
static Lookup find_type_name(Index *x, Scope *at, StrView name, Entry **out, int depth) {
    if (!first_named(x, name)) {
        for (Scope *s = at; s; s = s->up) {
            const AstDecl *type = s->nominal ? s->nominal->decl : NULL;
            if (declares_generic(s->decl, name) || declares_generic(type, name)) return LOOKUP_UNCLEAR;
        }
        return LOOKUP_NONE;
    }
    for (Scope *s = at; s; s = s->up) {
        const AstDecl *type = s->nominal ? s->nominal->decl : NULL;
        if (declares_generic(s->decl, name) || declares_generic(type, name)) return LOOKUP_UNCLEAR;
        DsVec entries = {0};
        if (s->nominal) {
            own_members(x, s->nominal, name, &entries);
            if (entries.count == 0) all_members(x, s->nominal, name, &entries, depth + 1);
        } else {
            for (Entry *e = first_in(x, name, s); e; e = next_in(e)) ds_push(&x->c, &entries, e);
        }
        Lookup state = only_type(&entries, at, out);
        /* The branches of one statement share a scope here. */
        if (state == LOOKUP_ONE && s->stmt) return LOOKUP_UNCLEAR;
        if (state != LOOKUP_NONE) return state;
    }
    return LOOKUP_NONE;
}

static Found follow(Index *x, Scope *at, const AstType *t, Entry *e, int depth) {
    Found f = { .state = LOOKUP_ONE, .entry = e, .type = t, .at = at };
    if (e->kind == ENTRY_TYPE) f.nominal = e->own->nominal;
    if (e->kind == ENTRY_ASSOCIATED) f.state = LOOKUP_UNCLEAR;
    if (e->kind != ENTRY_ALIAS) return f;
    const AstType *target = e->decl->as.alias_decl.aliased_type;
    bool is_generic = e->decl->as.alias_decl.generics.param_count > 0;
    if (!target || is_generic || t->as.named.generic_arg_count > 0 || depth >= MAX_ALIASES) {
        return (Found){ .state = LOOKUP_UNCLEAR };
    }
    if (target->kind == TYPE_NAMED) f = find_type(x, e->in, target, depth + 1);
    else f.state = LOOKUP_NONE;
    if (!f.aliased) {
        f.type = target;
        f.at = e->in;
    }
    f.aliased = true;
    return f;
}

static Found find_type(Index *x, Scope *at, const AstType *t, int depth) {
    Found none = { .state = LOOKUP_NONE, .type = t, .at = at }, unclear = { .state = LOOKUP_UNCLEAR };
    if (depth > MAX_ALIASES) return unclear;
    if (t->kind == TYPE_SELF) {
        for (Scope *s = at; s; s = s->up) {
            if (!s->nominal) continue;
            bool exact = s->nominal->decl && s->nominal->decl->kind != DECL_PROTOCOL;
            return exact ? (Found){ LOOKUP_ONE, NULL, s->nominal, t, at, false } : unclear;
        }
        return unclear;
    }
    if (t->kind != TYPE_NAMED) return none;
    Entry *e = NULL;
    StrView name = t->as.named.name.name;
    if (!t->as.named.base) {
        Lookup state = find_type_name(x, at, name, &e, depth);
        if (state == LOOKUP_ONE) return follow(x, at, t, e, depth);
        return state == LOOKUP_NONE ? none : unclear;
    }
    Found base = find_type(x, at, t->as.named.base, depth + 1);
    if (!base.nominal) {
        /* Not declared here: a type of another module, or a module. It may be this one, whose name is not known. */
        const AstType *b = t->as.named.base;
        bool in_library = b->kind == TYPE_NAMED && !b->as.named.base && sv_eq_cstr(b->as.named.name.name, "Swift");
        return base.state == LOOKUP_NONE && (in_library || !first_named(x, name)) ? none : unclear;
    }
    DsVec entries = {0};
    bool known = all_members(x, base.nominal, name, &entries, depth + 1);
    Lookup state = only_type(&entries, at, &e);
    if (state == LOOKUP_ONE) return follow(x, at, t, e, depth);
    return state == LOOKUP_NONE && !known ? none : unclear;
}

/* The type that an extension extends, made up if it is not declared here. */
static void bind_extension(Index *x, Scope *ext) {
    AstType *t = ext->decl->as.type_decl.ext_type;
    Found f = find_type(x, ext->up, t, 0);
    Nominal *n = f.nominal;
    if (!n && t->kind == TYPE_NAMED) {
        while (f.aliased && f.type && f.type->kind == TYPE_NAMED && f.type != t) t = (AstType *)(uintptr_t)f.type;
        StrView name = t->as.named.name.name;
        for (n = x->foreign; n && !sv_eq(n->name, name); n = n->next) continue;
        if (!n) {
            n = ARENA_ALLOC(x->c.arena, Nominal);
            *n = (Nominal){ .name = name, .in = &x->module, .next = x->foreign };
            x->foreign = n;
        }
    }
    if (!n) return;
    ds_push(&x->c, &n->extensions, ext);
    if (ext->decl->as.type_decl.inherit_count > 0) ds_push(&x->c, &n->conforming, ext);
    ext->nominal = n;
}

/* ---- Attributes that the language itself defines ---- */

/* Without those of libraries: whether such a one is a wrapper, a builder or a macro is for others to say. */
static bool is_language_attr(StrView name) {
    static const char *const k_names[] = {
        "available", "backDeployed", "discardableResult", "dynamicCallable", "dynamicMemberLookup", "escaping",
        "autoclosure", "convention", "frozen", "unknown", "inlinable", "inline", "usableFromInline",
        "warn_unqualified_access", "testable", "propertyWrapper", "resultBuilder", "globalActor", "main",
        "UIApplicationMain", "NSApplicationMain", "objc", "objcMembers", "nonobjc", "NSManaged", "NSCopying",
        "IBAction", "IBOutlet", "IBDesignable", "IBInspectable", "GKInspectable", "IBSegueAction", "Sendable",
        "preconcurrency", "nonisolated", "MainActor", "derivative", "differentiable", "transpose", "noDerivative",
        "noescape", "rethrows", "exclusivity", "section", "used", "export", "unsafe", "lifetime", "abi",
        "concurrent", "isolated", "safe", "specialized", "c", "nonexhaustive", "reasync", "storageRestrictions",
        "requires_stored_property_inits", "LLDBDebuggerFunction", "implementation", "sensitive", "const",
        "constInitialized", "diagnose", "warn", "retroactive", "unchecked", "attached", "freestanding",
        "_exported", "_implementationOnly", "_transparent", "_inlineable", "_specialize", "_cdecl", "_silgen_name",
        "_spi", "_originallyDefinedIn", "_disfavoredOverload", "_implicitSelfCapture", "_inheritActorContext",
        "_unavailableFromAsync", "_alwaysEmitIntoClient", "_optimize", "_effects", "_semantics", "_alignment",
        "_fixed_layout", "_frozen", "_marker", "_objcRuntimeName", "_dynamicReplacement", "_typeEraser",
        "_nonSendable", "_preInverseGenerics", "_expose", "_extern", "_rawLayout", "_moveOnly", "_spi_available",
        "_alwaysEmitConformanceMetadata", "_addressableSelf", "_addressableForDependencies",
        "_allowFeatureSuppression", "_assemblyVision", "_backDeploy", "_borrowed", "_compilerInitialized", "_const",
        "_documentation", "_eagerMove", "_noEagerMove", "_hasInitialValue", "_hasStorage",
        "_hasMissingDesignatedInitializers", "_inheritsConvenienceInitializers", "_implements", "_lexicalLifetimes",
        "_lifetime", "_noAllocation", "_noExistentials", "_noImplicitCopy", "_noLocks", "_noMetadata",
        "_noObjCBridging", "_noRuntime", "_nonoverride", "_objcImplementation", "_objc_non_lazy_realization",
        "_opaqueReturnTypeOf", "_predatesConcurrency", "_projectedValueProperty", "_section", "_used",
        "_show_in_interface", "_specializeExtension", "_staticExclusiveOnly", "_swift_native_objc_runtime_base",
        "_unsafeInheritExecutor", "_unsafeNonescapableResult", "_unsafeSelfDependentResult", "_unsafeMainActor",
        "_unsafeSendable", "_weakLinked", "_nonEphemeral", "_local", NULL
    };
    static const char *const k_modules[] = { "Swift.", "Swift::", "_Concurrency.", "_Concurrency::", NULL };
    for (int i = 0; k_modules[i]; i++) {
        if (!sv_starts_with_cstr(name, k_modules[i])) continue;
        uint32_t skip = (uint32_t)strlen(k_modules[i]);
        return sv_eq_cstr(sv_make(name.ptr + skip, name.len - skip), "MainActor");
    }
    return sv_in(name, k_names);
}

static bool has_attr(const AstDecl *d, const char *name) {
    for (uint32_t i = 0; i < d->attrs.count; i++) {
        if (sv_eq_cstr(attr_name(&d->attrs.items[i]), name)) return true;
    }
    return false;
}

static bool has_custom_attr(const AstAttrList *attrs) {
    for (uint32_t i = 0; i < attrs->count; i++) {
        if (!is_language_attr(attr_name(&attrs->items[i]))) return true;
    }
    return false;
}

/* What the name of an attribute refers to. Attributes that no file had when it was indexed are read at the top level. */
static Found find_attr(Index *x, const AstAttr *attr, AstType **spelled) {
    Scope *at = (Scope *)ptr_get(&x->attr_scopes, attr->name.ptr);
    *spelled = ds_attr_type(&x->c, attr);
    if (!*spelled) return (Found){ .state = LOOKUP_UNCLEAR };
    return find_type(x, at ? at : &x->module, *spelled, 0);
}

static const char *attr_role(const Found *f) {
    if (!f->nominal || !f->nominal->decl) return NULL;
    if (has_attr(f->nominal->decl, "resultBuilder")) return "resultBuilder";
    if (has_attr(f->nominal->decl, "propertyWrapper")) return "propertyWrapper";
    if (has_attr(f->nominal->decl, "globalActor")) return "globalActor";
    return NULL;
}

static bool has_role(const Found *f, const char *role) {
    const char *is = attr_role(f);
    return is && strcmp(is, role) == 0;
}

static bool fact_plain_attr(void *ctx, const AstAttr *attr) {
    AstType *spelled;
    Found f = find_attr((Index *)ctx, attr, &spelled);
    if (f.state == LOOKUP_ONE) return has_role(&f, "globalActor");
    if (!spelled || f.state == LOOKUP_NONE) {
        if (is_language_attr(attr_name(attr))) return true;
        return f.aliased && f.type && f.type->kind == TYPE_NAMED && !f.type->as.named.base &&
               sv_eq_cstr(f.type->as.named.name.name, "MainActor");
    }
    return false;
}

static bool fact_global_actor(void *ctx, const AstAttr *attr) {
    AstType *spelled;
    Found f = find_attr((Index *)ctx, attr, &spelled);
    if (f.state == LOOKUP_ONE) return has_role(&f, "globalActor");
    if (spelled && f.state != LOOKUP_NONE) return false;
    if (sv_eq_cstr(attr_name(attr), "MainActor")) return true;
    return f.aliased && f.type && f.type->kind == TYPE_NAMED && !f.type->as.named.base &&
           sv_eq_cstr(f.type->as.named.name.name, "MainActor");
}

/* ---- Members ---- */

typedef struct Member {
    AstDecl *decl;
    Scope *in;
    bool conditional;       /* in a `#if` */
    bool constrained;       /* in an extension that only some uses of the type have */
} Member;

static bool is_constrained(Index *x, const Scope *in) {
    if (!in->decl || in->decl->kind != DECL_EXTENSION) return false;
    if (in->decl->as.type_decl.where_clause.req_count > 0) return true;
    const AstType *t = find_type(x, in->up, in->decl->as.type_decl.ext_type, 0).type;
    return t && t->kind == TYPE_NAMED && t->as.named.generic_arg_count > 0;
}

static void add_members(Index *x, AstDecl **decls, uint32_t count, Scope *in, bool conditional, DsVec *out) {
    bool constrained = is_constrained(x, in);
    for (uint32_t i = 0; i < count; i++) {
        if (decls[i]->kind == DECL_IF_CONFIG) {
            for (uint32_t j = 0; j < decls[i]->as.if_config.clause_count; j++) {
                const AstIfConfigClause *cl = &decls[i]->as.if_config.clauses[j];
                add_members(x, cl->decls, cl->decl_count, in, true, out);
            }
            continue;
        }
        Member *m = ARENA_ALLOC(x->c.arena, Member);
        *m = (Member){ decls[i], in, conditional, constrained };
        ds_push(&x->c, out, m);
    }
}

/* Everything declared in the type itself and in its extensions, in this order. */
static DsVec members_of(Index *x, const Nominal *n) {
    DsVec out = {0};
    if (n->decl) add_members(x, n->decl->as.type_decl.members, n->decl->as.type_decl.member_count, n->own, false, &out);
    for (uint32_t i = 0; i < n->extensions.count; i++) {
        Scope *ext = (Scope *)n->extensions.items[i];
        add_members(x, ext->decl->as.type_decl.members, ext->decl->as.type_decl.member_count, ext, false, &out);
    }
    return out;
}

static bool is_static(const AstDecl *d) {
    return (d->mods & (MOD_STATIC | MOD_CLASS)) != 0;
}

static StrView param_label(const AstParam *p) {
    StrView label = p->label.len ? p->label : p->name.name;
    return sv_eq_cstr(label, "_") ? sv_empty() : label;
}

/* A parameter of a subscript has a label only if two names are written. With one, both views are of the same text. */
static StrView subscript_label(const AstParam *p) {
    return p->label.ptr == p->name.name.ptr ? sv_empty() : param_label(p);
}

static bool is_variadic(const AstParam *p) {
    return p->is_variadic || (p->type && p->type->kind == TYPE_PACK_EXPANSION);
}

static bool first_labels(const AstDecl *f, const char *a, const char *b) {
    uint32_t count = f->as.func_decl.param_count;
    if (count < (b ? 2u : 1u)) return false;
    return sv_eq_cstr(param_label(&f->as.func_decl.params[0]), a) &&
           (!b || sv_eq_cstr(param_label(&f->as.func_decl.params[1]), b));
}

/* ---- Result builders ---- */

typedef struct BuilderParts {
    bool partial_first, partial_next, either_first, either_second, optional, if_only;
    bool unclear;
} BuilderParts;

static void note_block(DsBuilder *b, const AstDecl *f) {
    bool all_optional = true;
    b->has |= DS_RB_BLOCK;
    for (uint32_t i = 0; i < f->as.func_decl.param_count; i++) {
        const AstParam *p = &f->as.func_decl.params[i];
        if (is_variadic(p)) b->block_arity_max = UINT32_MAX;
        all_optional &= is_variadic(p) || p->default_val != NULL;
    }
    if (f->as.func_decl.param_count > b->block_arity_max) b->block_arity_max = f->as.func_decl.param_count;
    b->block_arity_zero |= all_optional;
}

static void note_build_func(DsBuilder *b, BuilderParts *parts, const AstDecl *f) {
    StrView name = f->as.func_decl.name.name;
    if (sv_eq_cstr(name, "buildBlock")) note_block(b, f);
    if (sv_eq_cstr(name, "buildExpression")) b->has |= DS_RB_EXPRESSION;
    if (sv_eq_cstr(name, "buildArray")) b->has |= DS_RB_ARRAY;
    if (sv_eq_cstr(name, "buildFinalResult")) b->has |= DS_RB_FINAL;
    if (sv_eq_cstr(name, "buildLimitedAvailability")) b->has |= DS_RB_LIMITED;
    if (sv_eq_cstr(name, "buildOptional")) parts->optional = true;
    if (sv_eq_cstr(name, "buildIf")) parts->if_only = true;
    if (sv_eq_cstr(name, "buildEither")) {
        parts->either_first |= first_labels(f, "first", NULL);
        parts->either_second |= first_labels(f, "second", NULL);
    }
    if (sv_eq_cstr(name, "buildPartialBlock")) {
        parts->partial_first |= first_labels(f, "first", NULL);
        parts->partial_next |= first_labels(f, "accumulated", "next");
        /* Whether it is used then depends on where the code may run. */
        parts->unclear |= has_attr(f, "available");
    }
}

static void note_build_member(DsBuilder *b, BuilderParts *parts, const Member *m) {
    const AstDecl *d = m->decl;
    if (!is_static(d)) return;
    if (d->kind == DECL_VAR || d->kind == DECL_LET) {
        for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
            const AstIdent *name = binding_name(&d->as.var_decl.bindings[i]);
            parts->unclear |= name && sv_starts_with_cstr(name->name, "build");
        }
    }
    if (d->kind != DECL_FUNC || !sv_starts_with_cstr(d->as.func_decl.name.name, "build")) return;
    parts->unclear |= m->conditional || m->constrained;
    note_build_func(b, parts, d);
}

/* NULL if the declarations do not say for certain what the builder can do. */
static DsBuilder *builder_facts(Index *x, Nominal *n, AstType *spelled) {
    DsBuilder *b = ARENA_ALLOC(x->c.arena, DsBuilder);
    BuilderParts parts = {0};
    DsVec types = {0};
    parts.unclear = !add_all_types(x, n, NULL, &types, 0);
    for (uint32_t i = 0; i < types.count; i++) {
        DsVec members = members_of(x, (Nominal *)types.items[i]);
        for (uint32_t j = 0; j < members.count; j++) note_build_member(b, &parts, (Member *)members.items[j]);
    }
    if (parts.unclear) return NULL;
    if (parts.partial_first && parts.partial_next) b->has |= DS_RB_PARTIAL;
    if (parts.either_first && parts.either_second) b->has |= DS_RB_EITHER;
    if (parts.optional || parts.if_only) b->has |= DS_RB_OPTIONAL;
    b->optional_name = parts.optional || !parts.if_only ? "buildOptional" : "buildIf";
    b->type = spelled;
    b->decl = n->decl;
    return b;
}

static const DsBuilder *fact_builder(void *ctx, const AstAttr *attr) {
    AstType *spelled;
    Found f = find_attr((Index *)ctx, attr, &spelled);
    return has_role(&f, "resultBuilder") ? builder_facts((Index *)ctx, f.nominal, spelled) : NULL;
}

/* ---- Property wrappers ---- */

typedef struct ValueFacts {
    bool found, unclear;
    bool has_setter, getter_mutating, setter_nonmutating;
    uint64_t mods;
    AstType *type;
} ValueFacts;

static bool is_reader(StrView kind) {
    static const char *const k_kinds[] = { "get", "_read", "read", "unsafeAddress", "borrow", "yielding_borrow", NULL };
    return sv_in(kind, k_kinds);
}

static bool is_writer(StrView kind) {
    static const char *const k_kinds[] = { "set", "_modify", "modify", "unsafeMutableAddress", "mutate", NULL };
    return sv_in(kind, k_kinds);
}

static bool is_computed(const AstPatternBinding *b) {
    for (uint32_t i = 0; i < b->accessor_count; i++) {
        if (is_reader(b->accessors[i].kind)) return true;
    }
    return b->has_accessor_block && b->accessor_count == 0;
}

static AstType *type_of_init(Index *x, Scope *at, const AstExpr *init, Scope **where, int depth);

static void note_value(Index *x, ValueFacts *v, const Member *m, AstPatternBinding *b) {
    const AstDecl *d = m->decl;
    if (v->found || m->conditional || m->constrained || has_custom_attr(&d->attrs)) v->unclear = true;
    v->found = true;
    v->mods = d->mods;
    v->type = b->type;
    if (!b->type && b->init) {
        Scope *where = NULL;
        v->type = type_of_init(x, m->in, b->init, &where, 0);
    }
    bool computed = is_computed(b), has_writer = false;
    if (!computed) v->getter_mutating = (d->mods & MOD_LAZY) != 0;
    for (uint32_t i = 0; computed && i < b->accessor_count; i++) {
        const AstAccessor *a = &b->accessors[i];
        if (is_reader(a->kind)) v->getter_mutating |= (a->mods & MOD_MUTATING) != 0;
        if (is_writer(a->kind) && !has_writer) {
            has_writer = true;
            v->setter_nonmutating = (a->mods & MOD_NONMUTATING) != 0;
        }
    }
    v->has_setter = computed ? has_writer : d->kind == DECL_VAR;
}

static bool scope_within(const Scope *s, const Nominal *n) {
    for (; s; s = s->up) {
        if (s->nominal == n) return true;
    }
    return false;
}

/* A setter that the place of use cannot call is no setter there. */
static bool setter_reaches(const ValueFacts *v, const Nominal *n, const Scope *use) {
    if (v->mods & MOD_PRIVATE_SET) return use->file == n->own->file && scope_within(use, n);
    if (v->mods & MOD_FILEPRIV_SET) return use->file == n->own->file;
    return true;
}

/* `wrappedValue` or `projectedValue`. Measured on the reference compiler: only one in the type itself counts, one in an
 * extension is a property like any other. */
static ValueFacts value_facts(Index *x, const DsVec *members, const char *name) {
    ValueFacts v = {0};
    for (uint32_t i = 0; i < members->count; i++) {
        const Member *m = (const Member *)members->items[i];
        if ((m->decl->kind != DECL_VAR && m->decl->kind != DECL_LET) || is_static(m->decl)) continue;
        if (m->in->decl && m->in->decl->kind == DECL_EXTENSION) continue;
        for (uint32_t j = 0; j < m->decl->as.var_decl.binding_count; j++) {
            AstPatternBinding *b = &m->decl->as.var_decl.bindings[j];
            const AstIdent *id = binding_name(b);
            if (id && sv_eq_cstr(id->name, name)) note_value(x, &v, m, b);
        }
    }
    return v;
}

static bool has_type_attr(const AstType *t, const char *name) {
    while (t && t->kind == TYPE_ATTRIBUTED) {
        for (uint32_t i = 0; i < t->as.attributed.attrs.count; i++) {
            if (sv_eq_cstr(attr_name(&t->as.attributed.attrs.items[i]), name)) return true;
        }
        t = t->as.attributed.inner;
    }
    return false;
}

static bool is_autoclosure(const AstParam *p) { return has_type_attr(p->type, "autoclosure"); }

/* The parameter that `W(label: v)` fills, if everything else has a default; without a label, whether `W()` works. */
static bool accepts_only(const AstParam *params, uint32_t count, const char *label, const AstParam **out) {
    *out = NULL;
    for (uint32_t i = 0; i < count; i++) {
        if (label && !*out && sv_eq_cstr(param_label(&params[i]), label)) *out = &params[i];
        else if (!params[i].default_val) return false;
    }
    return !label || *out;
}

/* Some initializer can be called with `wrappedValue:` and maybe more arguments, which an attribute may supply. */
static const AstParam *labeled_param(const AstParam *params, uint32_t count, const char *label) {
    for (uint32_t i = 0; i < count; i++) {
        if (sv_eq_cstr(param_label(&params[i]), label)) return &params[i];
        if (!params[i].default_val) return NULL;
    }
    return NULL;
}

/* The parameters of the initializer that a struct gets for its stored properties. False if they are not clear. */
static bool memberwise_params(Index *x, const Nominal *n, AstParam **out, uint32_t *count) {
    DsVec params = {0};
    DsVec members = {0};
    add_members(x, n->decl->as.type_decl.members, n->decl->as.type_decl.member_count, n->own, false, &members);
    for (uint32_t i = 0; i < members.count; i++) {
        const Member *m = (const Member *)members.items[i];
        const AstDecl *d = m->decl;
        if (d->kind == DECL_POUND_EXPR) return false;
        if ((d->kind != DECL_VAR && d->kind != DECL_LET) || is_static(d)) continue;
        for (uint32_t j = 0; j < d->as.var_decl.binding_count; j++) {
            const AstPatternBinding *b = &d->as.var_decl.bindings[j];
            if (is_computed(b)) continue;
            const AstIdent *name = binding_name(b);
            if (!name || m->conditional) return false;
            if (d->kind == DECL_LET && b->init) continue;
            AstParam *p = ARENA_ALLOC(x->c.arena, AstParam);
            p->attrs = d->attrs;
            p->name = *name;
            p->type = b->type;
            p->default_val = b->init;
            bool is_optional = b->type && (b->type->kind == TYPE_OPTIONAL || b->type->kind == TYPE_IUO);
            bool starts_nil = (is_optional && d->kind == DECL_VAR) || (d->mods & MOD_LAZY);
            if (!p->default_val && starts_nil) p->default_val = ds_nil(&x->c, d->loc);
            ds_push(&x->c, &params, p);
        }
    }
    *count = params.count;
    *out = params.count ? ARENA_ALLOC_N(x->c.arena, AstParam, params.count) : NULL;
    for (uint32_t i = 0; i < params.count; i++) (*out)[i] = *(AstParam *)params.items[i];
    return true;
}

static bool has_own_init(const DsVec *members, const Nominal *n, bool *conditional) {
    bool found = false;
    for (uint32_t i = 0; i < members->count; i++) {
        const Member *m = (const Member *)members->items[i];
        if (m->decl->kind != DECL_INIT || m->in != n->own) continue;
        found = true;
        *conditional |= m->conditional;
    }
    return found;
}

typedef struct InitFacts {
    bool wrapped, wrapped_only, plain_wrapped, autoclosure_wrapped, escaping_wrapped, takes_wrapped, empty, projected, unclear;
} InitFacts;

static void note_init(InitFacts *f, const AstParam *params, uint32_t count) {
    const AstParam *p = labeled_param(params, count, "wrappedValue"), *unused;
    if (p) {
        f->wrapped = true;
        f->wrapped_only |= accepts_only(params, count, "wrappedValue", &unused);
        const bool escaping = is_autoclosure(p) && has_type_attr(p->type, "escaping");
        f->unclear |= f->autoclosure_wrapped && is_autoclosure(p) && escaping != f->escaping_wrapped;
        f->escaping_wrapped |= escaping;
        if (is_autoclosure(p)) f->autoclosure_wrapped = true;
        else f->plain_wrapped = true;
    }
    f->projected |= labeled_param(params, count, "projectedValue") != NULL;
    f->empty |= accepts_only(params, count, NULL, &unused);
}

/* With the initializers that a type gets if it declares none. */
static InitFacts with_default_inits(Index *x, const Nominal *n, bool own, InitFacts f) {
    AstDeclKind kind = n->decl->kind;
    if (own || kind == DECL_ENUM) return f;
    AstParam *params = NULL;
    uint32_t count = 0;
    f.unclear |= !memberwise_params(x, n, &params, &count);
    if (kind == DECL_STRUCT) {
        for (uint32_t i = 0; i < count; i++) f.unclear |= has_custom_attr(&params[i].attrs);
        note_init(&f, params, count);
        return f;
    }
    /* A class gets `init()` if all has a value, and may inherit others. */
    f.unclear |= n->decl->as.type_decl.inherit_count > 0;
    const AstParam *unused;
    f.empty |= accepts_only(params, count, NULL, &unused);
    return f;
}

/* Only the initializers in the type itself, without type parameters of their own, make a first value that nobody wrote or
 * a parameter of the memberwise init. Any other one is found when its call is written. */
static InitFacts init_facts(Index *x, const Nominal *n, const DsVec *members) {
    InitFacts f = {0};
    bool own = has_own_init(members, n, &f.unclear);
    for (uint32_t i = 0; i < members->count; i++) {
        const Member *m = (const Member *)members->items[i];
        if (m->decl->kind != DECL_INIT || m->decl->as.func_decl.failable.len > 0) continue;
        const AstParam *params = m->decl->as.func_decl.params;
        const uint32_t count = m->decl->as.func_decl.param_count;
        if (m->in == n->own && !m->decl->as.func_decl.generics.param_count) note_init(&f, params, count);
        else f.takes_wrapped |= labeled_param(params, count, "wrappedValue") != NULL;
        f.unclear |= m->conditional;
    }
    return with_default_inits(x, n, own, f);
}

static bool has_static_subscript(const DsVec *members, const char *second, bool *unclear) {
    bool found = false;
    for (uint32_t i = 0; i < members->count; i++) {
        const Member *m = (const Member *)members->items[i];
        const AstDecl *d = m->decl;
        if (d->kind != DECL_SUBSCRIPT || !is_static(d) || d->as.func_decl.param_count != 3) continue;
        const AstParam *p = d->as.func_decl.params;
        if (!sv_eq_cstr(subscript_label(&p[0]), "_enclosingInstance") ||
            !sv_eq_cstr(subscript_label(&p[1]), second) || !sv_eq_cstr(subscript_label(&p[2]), "storage")) {
            continue;
        }
        found = true;
        *unclear |= m->conditional || m->constrained;
    }
    return found;
}

/* The arguments that `named`, a reference to `n`, gives to generic parameters. Those of the type itself are left alone
 * if the attribute wrote them: whoever reads the facts sees them in `type`. */
typedef struct Bindings {
    StrView *names;
    AstType **types;
    uint32_t count, cap;
} Bindings;

static bool bind_generics(Index *x, const AstType *named, const Nominal *n, bool with_own, Bindings *b) {
    for (bool own = true; named && named->kind == TYPE_NAMED && n && n->decl; own = false) {
        const AstGenericClause *g = &n->decl->as.type_decl.generics;
        uint32_t count = named->as.named.generic_arg_count;
        if (count > 0 && (!own || with_own)) {
            if (count != g->param_count) return false;
            uint32_t cap = b->cap;
            for (uint32_t i = 0; i < count; i++) {
                if (g->params[i].is_pack) return false;
                b->names = GROW(x->c.arena, b->names, b->count, b->cap, StrView);
                b->types = GROW(x->c.arena, b->types, b->count, cap, AstType *);
                b->names[b->count] = g->params[i].name.name;
                b->types[b->count++] = named->as.named.generic_args[i];
                cap = b->cap;
            }
        }
        named = named->as.named.base;
        n = n->in->nominal;
    }
    return true;
}

typedef struct Substitution {
    DsCtx *c;
    const Bindings *b;
} Substitution;

static DsWalk substitute(void *ctx, AstType **slot, const DsScope *scope) {
    (void)scope;
    const Substitution *s = (const Substitution *)ctx;
    AstType *t = *slot;
    if (t->kind != TYPE_NAMED || t->as.named.base || t->as.named.generic_arg_count > 0) return DS_GO;
    for (uint32_t i = 0; i < s->b->count; i++) {
        if (!sv_eq(s->b->names[i], t->as.named.name.name)) continue;
        *slot = ds_clone_type(s->c, s->b->types[i]);
        return DS_SKIP;
    }
    return DS_GO;
}

static AstType *with_bindings(Index *x, const AstType *t, const Bindings *b) {
    AstType *copy = ds_clone_type(&x->c, t);
    if (!copy || b->count == 0) return copy;
    Substitution s = { &x->c, b };
    DsVisitor v = { .ctx = &s, .type = substitute };
    walk_type(&v, &copy, NULL);
    return copy;
}

static const DsWrapper *fact_wrapper(void *ctx, const AstAttr *attr) {
    Index *x = (Index *)ctx;
    AstType *spelled;
    Found f = find_attr(x, attr, &spelled);
    if (!has_role(&f, "propertyWrapper")) return NULL;
    const Nominal *n = f.nominal;
    Scope *use = (Scope *)ptr_get(&x->attr_scopes, attr->name.ptr);
    DsVec members = members_of(x, n);
    ValueFacts wrapped = value_facts(x, &members, "wrappedValue");
    ValueFacts projected = value_facts(x, &members, "projectedValue");
    InitFacts inits = init_facts(x, n, &members);
    bool unclear = wrapped.unclear || projected.unclear || inits.unclear || !wrapped.found;
    unclear |= inits.plain_wrapped && inits.autoclosure_wrapped;
    Bindings bindings = {0};
    unclear |= !bind_generics(x, f.type, n, f.aliased, &bindings);
    DsWrapper *w = ARENA_ALLOC(x->c.arena, DsWrapper);
    w->has_enclosing_self = has_static_subscript(&members, "wrapped", &unclear);
    w->has_enclosing_self_projected = has_static_subscript(&members, "projected", &unclear);
    if (unclear) return NULL;
    bool is_fixed = f.aliased && f.type->as.named.generic_arg_count > 0;
    w->type = spelled;
    w->decl = n->decl;
    w->is_class = n->decl->kind == DECL_CLASS || n->decl->kind == DECL_ACTOR;
    w->has_setter = wrapped.has_setter && setter_reaches(&wrapped, n, use ? use : &x->module);
    w->getter_mutating = wrapped.getter_mutating && !w->is_class;
    w->setter_nonmutating = w->has_setter && (wrapped.setter_nonmutating || w->is_class);
    w->has_projected = projected.found;
    w->projected_has_setter = projected.has_setter && setter_reaches(&projected, n, use ? use : &x->module);
    w->projected_getter_mutating = projected.getter_mutating && !w->is_class;
    w->projected_setter_nonmutating = w->projected_has_setter && (projected.setter_nonmutating || w->is_class);
    w->has_init_wrapped = inits.wrapped;
    w->has_init_wrapped_only = inits.wrapped_only;
    w->takes_wrapped = inits.takes_wrapped;
    w->init_wrapped_autoclosure = inits.autoclosure_wrapped;
    w->init_wrapped_escapes = inits.escaping_wrapped;
    w->has_init_empty = inits.empty;
    w->has_init_projected = inits.projected;
    w->generic_param_count = is_fixed ? 0 : n->decl->as.type_decl.generics.param_count;
    w->wrapped_type = with_bindings(x, wrapped.type, &bindings);
    w->projected_type = with_bindings(x, projected.type, &bindings);
    return w;
}

/* ---- Types of simple expressions ---- */

/* True if `t` means the same in both places. */
static bool same_meaning(Index *x, const AstType *t, Scope *a, Scope *b) {
    if (!t || a == b) return true;
    switch (t->kind) {
        case TYPE_NAMED: {
            for (uint32_t i = 0; i < t->as.named.generic_arg_count; i++) {
                if (!same_meaning(x, t->as.named.generic_args[i], a, b)) return false;
            }
            Found f = find_type(x, a, t, 0), g = find_type(x, b, t, 0);
            return f.state != LOOKUP_UNCLEAR && f.state == g.state && f.entry == g.entry && f.nominal == g.nominal;
        }
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: case TYPE_EXISTENTIAL:
            return same_meaning(x, t->as.unary.inner, a, b);
        case TYPE_DICT: return same_meaning(x, t->as.dict.key, a, b) && same_meaning(x, t->as.dict.value, a, b);
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) {
                if (!same_meaning(x, t->as.tuple.elems[i].type, a, b)) return false;
            }
            return true;
        case TYPE_FUNC:
            for (uint32_t i = 0; i < t->as.func.param_count; i++) {
                if (!same_meaning(x, t->as.func.params[i], a, b)) return false;
            }
            return same_meaning(x, t->as.func.throws_type, a, b) && same_meaning(x, t->as.func.ret_type, a, b);
        case TYPE_ANY: return true;
        default: return false;
    }
}

/* The type that an expression names, if it has the form of one. */
AstType *ds_type_from_expr(DsCtx *c, const AstExpr *e) {
    AstType *t = NULL, *inner;
    switch (e->kind) {
        case EXPR_IDENT:
            if (sv_eq_cstr(e->as.ident.name, "Self") && !e->as.ident.backticked) {
                return new_type(c->arena, TYPE_SELF, e->loc);
            }
            return ds_named_type(c, e->as.ident.name, NULL, 0, e->loc);
        case EXPR_MEMBER:
            inner = ds_type_from_expr(c, e->as.member.base);
            if (!inner) return NULL;
            t = ds_named_type(c, e->as.member.member.name, NULL, 0, e->loc);
            t->as.named.base = inner;
            return t;
        case EXPR_SPECIALIZE:
            t = ds_type_from_expr(c, e->as.specialize.base);
            if (!t || t->kind != TYPE_NAMED) return NULL;
            t->as.named.generic_args = e->as.specialize.type_args;
            t->as.named.generic_arg_count = e->as.specialize.type_arg_count;
            return t;
        case EXPR_ARRAY:
            inner = e->as.array.elem_count == 1 ? ds_type_from_expr(c, e->as.array.elems[0]) : NULL;
            return inner ? ds_unary_type(c, TYPE_ARRAY, inner, e->loc) : NULL;
        case EXPR_DICT: {
            if (e->as.dict.elem_count != 1) return NULL;
            AstType *key = ds_type_from_expr(c, e->as.dict.elems[0].key);
            AstType *value = ds_type_from_expr(c, e->as.dict.elems[0].value);
            if (!key || !value) return NULL;
            t = ds_unary_type(c, TYPE_DICT, NULL, e->loc);
            t->as.dict.key = key;
            t->as.dict.value = value;
            return t;
        }
        case EXPR_TYPE: return e->as.type_expr.type;
        default: return NULL;
    }
}

/* A value (or enum case, or function) by its simple name; the innermost ones that have it. */
static bool find_values(Index *x, Scope *at, StrView name, DsVec *out, Scope **found_at) {
    bool known = true;
    if (!first_named(x, name)) return true;
    for (Scope *s = at; s; s = s->up) {
        DsVec entries = {0};
        if (s->nominal) {
            known &= all_members(x, s->nominal, name, &entries, 0);
        } else {
            for (Entry *e = first_in(x, name, s); e; e = next_in(e)) ds_push(&x->c, &entries, e);
        }
        for (uint32_t i = 0; i < entries.count; i++) {
            if (!is_private_elsewhere((Entry *)entries.items[i], at)) ds_push(&x->c, out, entries.items[i]);
        }
        if (out->count == 0) continue;
        *found_at = s;
        return known;
    }
    return known;
}

typedef struct Typed {
    AstType *type;
    Scope *at;
} Typed;

static Typed type_of(Index *x, Scope *at, const AstExpr *e, bool standalone, int depth);

/* What the members in `base.name` belong to: the type of a value, or a type by its name. */
static Nominal *nominal_of(Index *x, Scope *at, const AstExpr *base, int depth) {
    Typed t = type_of(x, at, base, false, depth);
    if (!t.type) t = (Typed){ ds_type_from_expr(&x->c, base), at };
    bool named = t.type && (t.type->kind == TYPE_NAMED || t.type->kind == TYPE_SELF);
    return named ? find_type(x, t.at, t.type, 0).nominal : NULL;
}

static bool is_untouched_literal_type(const Index *x, const char *type, const char *alias) {
    return !first_named(x, sv_from_cstr(type)) && !first_named(x, sv_from_cstr(alias));
}

/* What a literal is where nothing else says it. */
static AstType *literal_type(Index *x, const AstExpr *e) {
    static const struct { AstExprKind kind; const char *type, *alias; } k_literals[] = {
        { EXPR_INT, "Int", "IntegerLiteralType" }, { EXPR_FLOAT, "Double", "FloatLiteralType" },
        { EXPR_STRING, "String", "StringLiteralType" }, { EXPR_STRING_INTERP, "String", "StringLiteralType" },
        { EXPR_BOOL, "Bool", "BooleanLiteralType" },
    };
    for (size_t i = 0; i < sizeof(k_literals) / sizeof(k_literals[0]); i++) {
        if (e->kind != k_literals[i].kind) continue;
        if (!is_untouched_literal_type(x, k_literals[i].type, k_literals[i].alias)) return NULL;
        return ds_named_type(&x->c, sv_from_cstr(k_literals[i].type), NULL, 0, e->loc);
    }
    if (e->kind == EXPR_PREFIX && sv_eq_cstr(e->as.op_expr.op, "-") && !first_named(x, e->as.op_expr.op)) {
        const AstExpr *rhs = e->as.op_expr.rhs;
        return rhs && (rhs->kind == EXPR_INT || rhs->kind == EXPR_FLOAT) ? literal_type(x, rhs) : NULL;
    }
    if (e->kind != EXPR_ARRAY || e->as.array.elem_count == 0) return NULL;
    for (uint32_t i = 1; i < e->as.array.elem_count; i++) {
        if (e->as.array.elems[i]->kind != e->as.array.elems[0]->kind) return NULL;
    }
    AstType *elem = literal_type(x, e->as.array.elems[0]);
    return elem ? ds_unary_type(&x->c, TYPE_ARRAY, elem, e->loc) : NULL;
}

/* True if no initializer of `n` can give nil. */
static bool never_fails(Index *x, Nominal *n) {
    DsVec inits = {0};
    bool known = all_members(x, n, sv_from_cstr("init"), &inits, 0);
    for (uint32_t i = 0; i < inits.count; i++) {
        known &= ((Entry *)inits.items[i])->decl->as.func_decl.failable.len == 0;
    }
    return known;
}

static bool is_empty_collection(Index *x, const AstExpr *call, const AstType *t) {
    static const char *const k_names[] = { "Set", "Array", "Dictionary", "ContiguousArray", NULL };
    if (call->as.call.arg_count > 0 || call->as.call.trailer_count > 0) return false;
    if (t->kind == TYPE_ARRAY || t->kind == TYPE_DICT) return true;
    return t->kind == TYPE_NAMED && !t->as.named.base && t->as.named.generic_arg_count > 0 &&
           sv_in(t->as.named.name.name, k_names) && !first_named(x, t->as.named.name.name);
}

/* `T.a`, or `T.a(1)` with `called`, where `found` is the case of an enum of the module. */
static Typed type_of_case(Index *x, Scope *at, const AstExpr *base, const Entry *found, bool called) {
    const AstDecl *d = found->decl;
    AstType *t = ds_type_from_expr(&x->c, base);
    Found f = t && t->kind == TYPE_NAMED ? find_type(x, at, t, 0) : (Found){0};
    if (!f.nominal || !f.nominal->decl || f.type->kind != TYPE_NAMED) return (Typed){0};
    if (f.type->as.named.generic_arg_count != f.nominal->decl->as.type_decl.generics.param_count) return (Typed){0};
    for (uint32_t i = 0; i < d->as.enum_case.elem_count; i++) {
        const AstEnumCaseElem *e = &d->as.enum_case.elems[i];
        if (e->has_assoc_params == called && sv_eq(e->name.name, found->name)) return (Typed){ t, at };
    }
    return (Typed){0};
}

static bool is_case(const DsVec *found) {
    const Entry *only = found->count == 1 ? (const Entry *)found->items[0] : NULL;
    return only && only->kind == ENTRY_VALUE && !only->conditional && only->decl && only->decl->kind == DECL_ENUM_CASE;
}

static Typed type_of_call(Index *x, Scope *at, const AstExpr *e, int depth) {
    Typed none = {0};
    const AstExpr *callee = e->as.call.callee;
    AstType *t = ds_type_from_expr(&x->c, callee);
    if (t && is_empty_collection(x, e, t)) return (Typed){ t, at };
    Found f = t && t->kind == TYPE_NAMED ? find_type(x, at, t, 0) : (Found){0};
    if (f.nominal && f.nominal->decl) {
        const AstDecl *d = f.nominal->decl;
        bool complete = f.type->kind == TYPE_NAMED &&
                        f.type->as.named.generic_arg_count == d->as.type_decl.generics.param_count;
        return complete && d->kind != DECL_PROTOCOL && never_fails(x, f.nominal) ? (Typed){ t, at } : none;
    }
    DsVec found = {0};
    Scope *found_at = NULL;
    if (callee->kind == EXPR_IDENT) {
        if (!find_values(x, at, callee->as.ident.name, &found, &found_at)) return none;
    } else if (callee->kind == EXPR_MEMBER) {
        Nominal *b = nominal_of(x, at, callee->as.member.base, depth + 1);
        if (!b || !all_members(x, b, callee->as.member.member.name, &found, 0)) return none;
        if (is_case(&found)) return type_of_case(x, at, callee->as.member.base, (const Entry *)found.items[0], true);
    }
    const Entry *only = found.count == 1 ? (const Entry *)found.items[0] : NULL;
    if (!only || only->kind != ENTRY_FUNC || only->conditional || only->decl->kind != DECL_FUNC) return none;
    if (only->decl->as.func_decl.generics.param_count > 0) return none;
    return (Typed){ only->decl->as.func_decl.ret_type, only->own };
}

static Typed type_of_value(Index *x, const DsVec *found, int depth) {
    const Entry *only = found->count == 1 ? (const Entry *)found->items[0] : NULL;
    if (!only || only->kind != ENTRY_VALUE || only->conditional) return (Typed){0};
    if (only->init) return type_of(x, only->in, only->init, true, depth + 1);
    return (Typed){ only->type, only->in };
}

static Typed self_type(Index *x, Scope *at, SrcLoc loc) {
    for (Scope *s = at; s; s = s->up) {
        if (s->decl && s->nominal) return (Typed){ new_type(x->c.arena, TYPE_SELF, loc), at };
    }
    return (Typed){0};
}

/* `standalone`: nothing around the expression has a say in its type. A NULL type: not known. */
static Typed type_of(Index *x, Scope *at, const AstExpr *e, bool standalone, int depth) {
    Typed none = {0}, t;
    if (!e || depth > MAX_ALIASES || e->fold_error) return none;
    AstType *literal = standalone ? literal_type(x, e) : NULL;
    if (literal) return (Typed){ literal, at };
    DsVec found = {0};
    Scope *found_at = NULL;
    switch (e->kind) {
        case EXPR_SELF: return self_type(x, at, e->loc);
        case EXPR_IDENT:
            if (!find_values(x, at, e->as.ident.name, &found, &found_at)) return none;
            t = type_of_value(x, &found, depth);
            break;
        case EXPR_MEMBER: {
            Nominal *b = nominal_of(x, at, e->as.member.base, depth + 1);
            if (!b || !all_members(x, b, e->as.member.member.name, &found, 0)) return none;
            t = is_case(&found) ? type_of_case(x, at, e->as.member.base, (const Entry *)found.items[0], false)
                                : type_of_value(x, &found, depth);
            break;
        }
        case EXPR_CALL: t = type_of_call(x, at, e, depth); break;
        case EXPR_TUPLE:
            if (e->as.tuple.elem_count != 1 || e->as.tuple.elems[0].label.len > 0) return none;
            return type_of(x, at, e->as.tuple.elems[0].value, standalone, depth + 1);
        case EXPR_TRY:
            return e->as.try_expr.qualifier.len ? none : type_of(x, at, e->as.try_expr.expr, standalone, depth + 1);
        case EXPR_AWAIT: return type_of(x, at, e->as.unary.inner, standalone, depth + 1);
        case EXPR_CAST:
            if (sv_eq_cstr(e->as.cast.op, "is")) return none;
            t = (Typed){ e->as.cast.type, at };
            if (sv_eq_cstr(e->as.cast.op, "as?")) t.type = ds_unary_type(&x->c, TYPE_OPTIONAL, t.type, e->loc);
            break;
        default: return none;
    }
    if (t.type && t.type->kind == TYPE_ATTRIBUTED && t.type->as.attributed.inner->kind != TYPE_FUNC) {
        t.type = t.type->as.attributed.inner; /* `inout T`: a value of type T */
    }
    if (t.type && t.type->kind == TYPE_IUO) {
        t.type = ds_unary_type(&x->c, TYPE_OPTIONAL, t.type->as.unary.inner, e->loc);
    }
    if (t.type && t.type->kind == TYPE_OPAQUE) return none;
    return t;
}

static AstType *type_of_init(Index *x, Scope *at, const AstExpr *init, Scope **where, int depth) {
    Typed t = type_of(x, at, init, true, depth);
    *where = t.at;
    return t.type;
}

static AstType *fact_expr_type(void *ctx, const AstExpr *e) {
    Index *x = (Index *)ctx;
    Scope *at = (Scope *)ptr_get(&x->inits, e), *where = NULL;
    AstType *t = at ? type_of_init(x, at, e, &where, 0) : NULL;
    return t && same_meaning(x, t, where, at) ? ds_clone_type(&x->c, t) : NULL;
}

/* ---- Builders that apply without being written at the use ---- */

typedef struct BuilderRef {
    enum { REF_NONE = 0, REF_BUILDER, REF_UNKNOWN } state;
    Nominal *nominal;
    const AstType *spelled;
    Scope *at;
} BuilderRef;

/* The builder among the attributes of a parameter, a property or a requirement. */
static BuilderRef builder_among(Index *x, const AstAttrList *attrs, Scope *at) {
    BuilderRef ref = {0};
    for (uint32_t i = 0; i < attrs->count; i++) {
        const AstAttr *a = &attrs->items[i];
        AstType *spelled;
        Found f = find_attr(x, a, &spelled);
        if (has_role(&f, "resultBuilder")) return (BuilderRef){ REF_BUILDER, f.nominal, spelled, at };
        bool other = has_role(&f, "propertyWrapper") || fact_plain_attr(x, a);
        if (!other) ref.state = REF_UNKNOWN;
    }
    return ref;
}

static bool same_ref(Index *x, const BuilderRef *a, const BuilderRef *b) {
    if (a->state != b->state || a->state == REF_UNKNOWN) return false;
    if (a->state == REF_NONE) return true;
    bool has_args = a->spelled->as.named.generic_arg_count > 0 || b->spelled->as.named.generic_arg_count > 0;
    return a->nominal == b->nominal && (!has_args || (a->spelled == b->spelled && same_meaning(x, a->spelled, a->at, b->at)));
}

/* The builder's type as code at `use` can write it, or NULL. */
static AstType *spell_builder(Index *x, const BuilderRef *ref, Scope *use) {
    if (same_meaning(x, ref->spelled, ref->at, use)) return ds_clone_type(&x->c, ref->spelled);
    if (ref->spelled->as.named.generic_arg_count > 0) return NULL;
    AstType *type = NULL, **link = &type;
    for (const Nominal *n = ref->nominal; n; n = n->in->nominal) {
        bool in_place = n->in->nominal || n->in->is_file || n->in == &x->module;
        if (!in_place || (n->decl && n->decl->as.type_decl.generics.param_count > 0)) return NULL;
        *link = ds_named_type(&x->c, n->name, NULL, 0, ref->spelled->loc);
        link = &(*link)->as.named.base;
    }
    Found f = find_type(x, use, type, 0);
    return f.nominal == ref->nominal ? type : NULL;
}

static const DsBuilder *use_builder(Index *x, const BuilderRef *ref, Scope *use, bool *known) {
    *known = ref->state != REF_UNKNOWN;
    if (ref->state != REF_BUILDER) return NULL;
    AstType *type = spell_builder(x, ref, use);
    const DsBuilder *b = type ? builder_facts(x, ref->nominal, type) : NULL;
    *known = b != NULL;
    return b;
}

/* Something that can be called, by its parameters. */
typedef struct Candidate {
    const AstParam *params;
    uint32_t count;
    Scope *at;
    bool memberwise, subscript;
    bool without_builders;  /* an initializer that a class inherits is made anew, without such attributes */
} Candidate;

static Candidate *add_candidate(Index *x, DsVec *out, const AstParam *params, uint32_t count, Scope *at) {
    Candidate *c = ARENA_ALLOC(x->c.arena, Candidate);
    *c = (Candidate){ .params = params, .count = count, .at = at };
    ds_push(&x->c, out, c);
    return c;
}

static Candidate *add_function(Index *x, DsVec *out, const Entry *e) {
    Candidate *c = add_candidate(x, out, e->decl->as.func_decl.params, e->decl->as.func_decl.param_count, e->own);
    c->subscript = e->decl->kind == DECL_SUBSCRIPT;
    return c;
}

static StrView candidate_label(const Candidate *c, uint32_t i) {
    return c->subscript ? subscript_label(&c->params[i]) : param_label(&c->params[i]);
}

/* The initializers of a type. False if there may be more. */
static bool add_inits(Index *x, Nominal *n, DsVec *out) {
    DsVec inits = {0};
    bool known = n->decl && all_members(x, n, sv_from_cstr("init"), &inits, 0), own_designated = false;
    for (uint32_t i = 0; i < inits.count; i++) {
        const Entry *e = (const Entry *)inits.items[i];
        bool designated = !(e->decl->mods & MOD_CONVENIENCE);
        bool of_superclass = e->in->nominal != n && e->in->nominal->decl && e->in->nominal->decl->kind == DECL_CLASS;
        known &= !e->conditional;
        own_designated |= designated && !of_superclass; /* found first */
        if (of_superclass && designated && own_designated) continue; /* not inherited */
        add_function(x, out, e)->without_builders = of_superclass && designated;
    }
    if (!n->decl || n->decl->kind != DECL_STRUCT) return known;
    DsVec members = members_of(x, n);
    bool conditional = false;
    if (has_own_init(&members, n, &conditional)) return known;
    AstParam *params = NULL;
    uint32_t count = 0;
    if (!memberwise_params(x, n, &params, &count)) return false;
    add_candidate(x, out, params, count, n->own)->memberwise = true;
    return known;
}

/* Values that can be called like functions. */
static bool add_callable(Index *x, Typed t, DsVec *out) {
    if (!t.type) return false;
    if (t.type->kind == TYPE_FUNC) return true; /* parameters of a function type have no builders */
    if (t.type->kind == TYPE_ATTRIBUTED && t.type->as.attributed.inner->kind == TYPE_FUNC) return true;
    Found f = t.type->kind == TYPE_NAMED || t.type->kind == TYPE_SELF ? find_type(x, t.at, t.type, 0) : (Found){0};
    if (!f.nominal) return false;
    DsVec found = {0};
    bool known = all_members(x, f.nominal, sv_from_cstr("callAsFunction"), &found, 0);
    for (uint32_t i = 0; i < found.count; i++) {
        const Entry *e = (const Entry *)found.items[i];
        if (e->kind != ENTRY_FUNC) continue;
        add_function(x, out, e);
    }
    return known && found.count > 0;
}

/* What calling one of `found` may call. False if that is not clear. */
static bool add_entries(Index *x, const DsVec *found, DsVec *out) {
    bool known = found->count > 0;
    for (uint32_t i = 0; i < found->count; i++) {
        Entry *e = (Entry *)found->items[i];
        known &= !e->conditional;
        if (e->kind == ENTRY_FUNC) {
            add_function(x, out, e);
        } else if (e->kind == ENTRY_VALUE && e->decl && e->decl->kind == DECL_ENUM_CASE) {
            continue; /* payloads have no builders */
        } else if (e->kind == ENTRY_VALUE) {
            DsVec one = {0};
            ds_push(&x->c, &one, e);
            known &= add_callable(x, type_of_value(x, &one, 0), out);
        } else {
            AstType *name = ds_named_type(&x->c, e->name, NULL, 0, (SrcLoc){0});
            Found f = e->kind == ENTRY_MACRO ? (Found){0} : follow(x, e->in, name, e, 0);
            known &= f.nominal && add_inits(x, f.nominal, out);
        }
    }
    return known;
}

/* All that the callee may refer to, or false. */
static bool find_candidates(Index *x, const ClosureUse *use, DsVec *out) {
    const AstExpr *callee = use->call->as.call.callee;
    StrView subscript = sv_from_cstr("subscript");
    DsVec found = {0};
    if (use->call->kind == EXPR_CALL) {
        while (callee->kind == EXPR_SPECIALIZE || callee->kind == EXPR_OPTIONAL_CHAIN ||
               callee->kind == EXPR_FORCE_UNWRAP) {
            callee = callee->kind == EXPR_SPECIALIZE ? callee->as.specialize.base : callee->as.unary.inner;
        }
        if (callee->kind == EXPR_IDENT) {
            Scope *found_at = NULL;
            return find_values(x, use->scope, callee->as.ident.name, &found, &found_at) && add_entries(x, &found, out);
        }
        if (callee->kind != EXPR_MEMBER) return false;
    }
    const AstExpr *base = use->call->kind == EXPR_CALL ? callee->as.member.base : callee;
    StrView name = use->call->kind == EXPR_CALL ? callee->as.member.member.name : subscript;
    Nominal *n = nominal_of(x, use->scope, base, 0);
    if (!n || !n->decl) return false;
    if (sv_eq_cstr(name, "init")) return add_inits(x, n, out);
    return all_members(x, n, name, &found, 0) && add_entries(x, &found, out);
}

typedef enum Closureness { NOT_A_CLOSURE, MAYBE_CLOSURE, IS_CLOSURE } Closureness;

static Closureness takes_closure(Index *x, const AstType *t, Scope *at, int depth) {
    if (!t || depth > MAX_ALIASES) return MAYBE_CLOSURE;
    switch (t->kind) {
        case TYPE_FUNC: return IS_CLOSURE;
        case TYPE_ATTRIBUTED: case TYPE_OPTIONAL: case TYPE_IUO: {
            bool wrapped = t->kind == TYPE_ATTRIBUTED;
            return takes_closure(x, wrapped ? t->as.attributed.inner : t->as.unary.inner, at, depth + 1);
        }
        case TYPE_ARRAY: case TYPE_DICT: case TYPE_TUPLE: case TYPE_METATYPE: return NOT_A_CLOSURE;
        case TYPE_NAMED: {
            Found f = find_type(x, at, t, 0);
            if (f.nominal && f.nominal->decl) return NOT_A_CLOSURE;
            if (f.aliased && f.type) return takes_closure(x, f.type, f.at, depth + 1);
            return f.state == LOOKUP_NONE && is_harmless_protocol(t) ? NOT_A_CLOSURE : MAYBE_CLOSURE;
        }
        default: return MAYBE_CLOSURE;
    }
}

/* The builder of one parameter. A property `@B let content: V` makes a parameter `@B content: () -> V`. */
static BuilderRef param_builder(Index *x, const Candidate *c, uint32_t i) {
    return c->without_builders ? (BuilderRef){0} : builder_among(x, &c->params[i].attrs, c->at);
}

static bool may_be_omitted(const AstParam *p) {
    return p->default_val != NULL || is_variadic(p);
}

/* The parameter of an unlabeled trailing closure, from parameter `next` on; UINT32_MAX if there is none, and `*unclear`
 * if the rules for closures and defaults could choose otherwise with another builder. */
static uint32_t trailing_param(Index *x, const Candidate *c, uint32_t next, bool *unclear) {
    uint32_t chosen = UINT32_MAX;
    BuilderRef ref = {0};
    for (uint32_t i = next; i < c->count; i++) {
        BuilderRef mine = param_builder(x, c, i);
        Closureness k = takes_closure(x, c->params[i].type, c->at, 0);
        if (c->memberwise && mine.state != REF_NONE) k = IS_CLOSURE;
        if (k == NOT_A_CLOSURE) {
            if (chosen == UINT32_MAX && !may_be_omitted(&c->params[i])) return UINT32_MAX;
            continue;
        }
        if (chosen == UINT32_MAX) {
            chosen = i;
            ref = mine;
            if (k == IS_CLOSURE && !may_be_omitted(&c->params[i])) break;
        } else if (!same_ref(x, &ref, &mine)) {
            *unclear = true;
        }
    }
    return chosen;
}

static uint32_t labeled_from(const Candidate *c, uint32_t next, StrView label) {
    for (uint32_t i = next; i < c->count; i++) {
        if (sv_eq(candidate_label(c, i), label)) return i;
        if (!may_be_omitted(&c->params[i])) return UINT32_MAX;
    }
    return UINT32_MAX;
}

/* Which builder the closure gets if `c` is called. False if the arguments do not fit. */
static bool match_call(Index *x, const Candidate *c, const ClosureUse *use, BuilderRef *out, bool *unclear) {
    const AstExpr *call = use->call;
    uint32_t next = 0, mine = UINT32_MAX;
    bool in_variadic = false;
    for (uint32_t i = 0; i < call->as.call.arg_count; i++) {
        const AstCallArg *arg = &call->as.call.args[i];
        if (in_variadic && arg->label.len == 0) {
            if (arg->value == use->closure) mine = next - 1;
            continue;
        }
        uint32_t p = labeled_from(c, next, sv_eq_cstr(arg->label, "_") ? sv_empty() : arg->label);
        if (p == UINT32_MAX) return false;
        if (arg->value == use->closure) mine = p;
        in_variadic = is_variadic(&c->params[p]);
        next = p + 1;
    }
    for (uint32_t i = 0; i < call->as.call.trailer_count; i++) {
        const AstTrailingClosure *t = &call->as.call.trailers[i];
        bool is_mine = t->closure == use->closure, other = false;
        uint32_t p = t->label.len ? labeled_from(c, next, t->label) : trailing_param(x, c, next, &other);
        if (p == UINT32_MAX) return false;
        *unclear |= is_mine && other;
        if (is_mine) mine = p;
        next = p + 1;
    }
    for (uint32_t i = next; i < c->count; i++) {
        if (!may_be_omitted(&c->params[i])) return false;
    }
    if (mine == UINT32_MAX) {
        *unclear = true; /* inside another expression: as good as any */
        return true;
    }
    *out = param_builder(x, c, mine);
    return true;
}

static bool mentions_builder(Index *x, const DsVec *candidates) {
    for (uint32_t i = 0; i < candidates->count; i++) {
        const Candidate *c = (const Candidate *)candidates->items[i];
        for (uint32_t j = 0; j < c->count; j++) {
            if (param_builder(x, c, j).state != REF_NONE) return true;
        }
    }
    return false;
}

/* Whether anything in the files that could be meant by the call has a parameter with a builder. */
static bool name_may_build(Index *x, const AstExpr *call) {
    const AstExpr *callee = call->as.call.callee;
    while (callee && (callee->kind == EXPR_SPECIALIZE || callee->kind == EXPR_OPTIONAL_CHAIN ||
                      callee->kind == EXPR_FORCE_UNWRAP)) {
        callee = callee->kind == EXPR_SPECIALIZE ? callee->as.specialize.base : callee->as.unary.inner;
    }
    StrView names[2] = { sv_from_cstr("callAsFunction"), sv_from_cstr("init") };
    if (call->kind == EXPR_SUBSCRIPT) names[1] = sv_from_cstr("subscript");
    else if (callee->kind == EXPR_IDENT || callee->kind == EXPR_IMPLICIT_MEMBER) names[1] = callee->as.ident.name;
    else if (callee->kind == EXPR_MEMBER) names[1] = callee->as.member.member.name;
    for (int i = 0; i < 2; i++) {
        DsVec found = {0}, candidates = {0};
        for (Entry *e = first_named(x, names[i]); e; e = e->same) {
            bool called_directly = e->kind != ENTRY_VALUE; /* else it is about callAsFunction */
            if (called_directly) ds_push(&x->c, &found, e);
            if (e->kind == ENTRY_MACRO) return true;
        }
        (void)add_entries(x, &found, &candidates);
        if (mentions_builder(x, &candidates)) return true;
        /* An implicit member may be an initializer, `.init { }`, that a struct gets for its properties. */
        if (sv_eq_cstr(names[i], "init")) {
            for (uint32_t b = 0; b < x->places_cap; b++) {
                for (Entry *e = x->places[b]; e; e = e->near) {
                    DsVec inits = {0};
                    if (e->kind != ENTRY_TYPE || !e->own->nominal) continue;
                    (void)add_inits(x, e->own->nominal, &inits);
                    if (mentions_builder(x, &inits)) return true;
                }
            }
        }
    }
    return false;
}

/* A copy of a closure is recognized by its place and what is in it. */
static bool is_copy_of(const AstExpr *a, const AstExpr *b) {
    if (a->loc.offset != b->loc.offset || a->loc.line != b->loc.line || a->loc.col != b->loc.col) return false;
    if (a->as.closure.body_count != b->as.closure.body_count) return false;
    if (a->as.closure.param_count != b->as.closure.param_count) return false;
    if (a->as.closure.capture_count != b->as.closure.capture_count) return false;
    for (uint32_t i = 0; i < a->as.closure.body_count; i++) {
        const AstStmt *s = a->as.closure.body[i], *t = b->as.closure.body[i];
        if (s->kind != t->kind || s->loc.offset != t->loc.offset) return false;
    }
    return true;
}

static const ClosureUse *find_use(Index *x, const AstExpr *closure) {
    const ClosureUse *use = (const ClosureUse *)ptr_get(&x->closures, closure), *found = NULL;
    if (use) return use;
    for (use = (const ClosureUse *)ptr_get(&x->uses, offset_key(closure)); use; use = use->next) {
        if (!is_copy_of(use->closure, closure)) continue;
        if (found) return NULL;
        found = use;
    }
    return found;
}

static const DsBuilder *fact_closure_builder(void *ctx, const AstExpr *closure, bool *known) {
    Index *x = (Index *)ctx;
    const ClosureUse *use = find_use(x, closure);
    *known = use != NULL;
    if (!use || !use->call) return NULL;
    *known = false;
    if (use->call->kind == EXPR_POUND_EXPR) return NULL;
    DsVec candidates = {0};
    if (!find_candidates(x, use, &candidates)) {
        *known = !x->other_modules && !name_may_build(x, use->call);
        return NULL;
    }
    BuilderRef ref = {0};
    bool unclear = false, any = false;
    for (uint32_t i = 0; i < candidates.count; i++) {
        BuilderRef mine = {0};
        if (!match_call(x, (const Candidate *)candidates.items[i], use, &mine, &unclear)) continue;
        unclear |= any && !same_ref(x, &ref, &mine);
        ref = mine;
        any = true;
    }
    if (!mentions_builder(x, &candidates)) {
        *known = true;
        return NULL;
    }
    if (!any || unclear || !use->direct) return NULL;
    return use_builder(x, &ref, use->scope, known);
}

/* ---- Builders from protocol requirements ---- */

static bool types_equal(const AstType *a, const AstType *b) {
    if (!a || !b) return a == b;
    if (a->kind != b->kind) return false;
    switch (a->kind) {
        case TYPE_NAMED:
            if (!sv_eq(a->as.named.name.name, b->as.named.name.name)) return false;
            if (a->as.named.generic_arg_count != b->as.named.generic_arg_count) return false;
            for (uint32_t i = 0; i < a->as.named.generic_arg_count; i++) {
                if (!types_equal(a->as.named.generic_args[i], b->as.named.generic_args[i])) return false;
            }
            return types_equal(a->as.named.base, b->as.named.base);
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: case TYPE_EXISTENTIAL: case TYPE_OPAQUE:
            return types_equal(a->as.unary.inner, b->as.unary.inner);
        case TYPE_DICT:
            return types_equal(a->as.dict.key, b->as.dict.key) && types_equal(a->as.dict.value, b->as.dict.value);
        case TYPE_SELF: case TYPE_ANY: return true;
        default: return false;
    }
}

static DsWalk stop_at_declared_type(void *ctx, AstType **slot, const DsScope *scope) {
    (void)scope;
    Scope **at = (Scope **)ctx; /* the protocol, then the index */
    if ((*slot)->kind == TYPE_SELF || (*slot)->kind == TYPE_OPAQUE) return DS_STOP;
    if ((*slot)->kind != TYPE_NAMED) return DS_GO;
    Found f = find_type((Index *)(void *)at[1], at[0], *slot, 0);
    return f.state == LOOKUP_UNCLEAR ? DS_STOP : DS_GO;
}

/* True if the type of a requirement leaves it to the conforming type what it is. */
static bool is_open_type(Index *x, const AstType *t, Scope *protocol) {
    AstType *copy = ds_clone_type(&x->c, t);
    Scope *ctx[2] = { protocol, (Scope *)(void *)x };
    DsVisitor v = { .ctx = ctx, .type = stop_at_declared_type };
    return copy && !walk_type(&v, &copy, NULL);
}

static const AstType *result_type(const AstDecl *d) {
    return d->kind == DECL_VAR || d->kind == DECL_LET ? d->as.var_decl.bindings[0].type : d->as.func_decl.ret_type;
}

static StrView member_name(const AstDecl *d) {
    if (d->kind == DECL_VAR || d->kind == DECL_LET) {
        const AstIdent *id = d->as.var_decl.binding_count == 1 ? binding_name(&d->as.var_decl.bindings[0]) : NULL;
        return id ? id->name : sv_empty();
    }
    return d->kind == DECL_SUBSCRIPT ? sv_from_cstr("subscript") : d->as.func_decl.name.name;
}

/* The same name, labels and level: what a requirement is matched by before types are compared. */
static bool same_full_name(const AstDecl *a, const AstDecl *b) {
    bool a_var = a->kind == DECL_VAR || a->kind == DECL_LET, b_var = b->kind == DECL_VAR || b->kind == DECL_LET;
    if (a_var != b_var || (!a_var && a->kind != b->kind) || is_static(a) != is_static(b)) return false;
    if (member_name(a).len == 0 || !sv_eq(member_name(a), member_name(b))) return false;
    if (a_var) return true;
    if (a->as.func_decl.param_count != b->as.func_decl.param_count) return false;
    for (uint32_t i = 0; i < a->as.func_decl.param_count; i++) {
        const AstParam *p = &a->as.func_decl.params[i], *q = &b->as.func_decl.params[i];
        bool subscript = a->kind == DECL_SUBSCRIPT;
        if (!sv_eq(subscript ? subscript_label(p) : param_label(p), subscript ? subscript_label(q) : param_label(q))) {
            return false;
        }
    }
    return true;
}

/* Where a type or an extension that the passes hold has been indexed. */
static Scope *scope_of_type(const Index *x, const AstDecl *d) {
    return (Scope *)ptr_get(&x->scopes, d);
}

/* How many members of the type could be the one that satisfies the same requirement. */
static uint32_t count_rivals(Index *x, const Nominal *n, const AstDecl *member) {
    DsVec all = members_of(x, n);
    uint32_t rivals = 0;
    for (uint32_t i = 0; i < all.count; i++) rivals += same_full_name(((Member *)all.items[i])->decl, member);
    return rivals;
}

static const DsBuilder *fact_member_builder(void *ctx, const AstDecl *type_or_ext, const AstDecl *member, bool *known) {
    Index *x = (Index *)ctx;
    *known = true;
    bool may_be_built = member->kind == DECL_FUNC || member->kind == DECL_VAR || member->kind == DECL_SUBSCRIPT;
    if (type_or_ext->kind == DECL_PROTOCOL || !may_be_built) return NULL;
    Scope *at = scope_of_type(x, type_or_ext);
    if (!at) {
        *known = false;
        return NULL;
    }
    DsVec protocols = {0};
    /* Only conformances that this very declaration states count. */
    for (uint32_t i = 0; i < type_or_ext->as.type_decl.inherit_count; i++) {
        DsVec direct = {0};
        *known &= supertypes_of(x, at->up, type_or_ext->as.type_decl.inherits[i], &direct, 0);
        for (uint32_t j = 0; j < direct.count; j++) {
            Nominal *n = (Nominal *)direct.items[j];
            if (n->decl && n->decl->kind == DECL_PROTOCOL) *known &= add_all_types(x, n, NULL, &protocols, 0);
        }
    }
    BuilderRef ref = {0};
    for (uint32_t i = 0; i < protocols.count; i++) {
        const Nominal *p = (const Nominal *)protocols.items[i];
        if (p->decl->kind != DECL_PROTOCOL) continue;
        DsVec requirements = {0};
        add_members(x, p->decl->as.type_decl.members, p->decl->as.type_decl.member_count, p->own, false, &requirements);
        for (uint32_t j = 0; j < requirements.count; j++) {
            const Member *r = (const Member *)requirements.items[j];
            if (!same_full_name(r->decl, member)) continue;
            BuilderRef mine = builder_among(x, &r->decl->attrs, p->own);
            if (mine.state == REF_NONE) continue;
            bool fits = types_equal(result_type(r->decl), result_type(member)) ||
                        is_open_type(x, result_type(r->decl), p->own);
            if (r->conditional || !fits || count_rivals(x, at->nominal, member) != 1) mine.state = REF_UNKNOWN;
            if (ref.state != REF_NONE && !same_ref(x, &ref, &mine)) mine.state = REF_UNKNOWN;
            ref = mine;
            if (ref.state == REF_UNKNOWN) *known = false;
        }
    }
    return *known ? use_builder(x, &ref, at, known) : NULL;
}

/* ---- What a type inherits from ---- */

static AstDeclKind fact_type_kind(void *ctx, const AstDecl *type, const AstType *t) {
    static const char *const k_no_protocols[] = { "Int", "UInt", "Int8", "UInt8", "Int16", "UInt16", "Int32", "UInt32",
                                                  "Int64", "UInt64", "Double", "Float", "String", "Character", NULL };
    Index *x = (Index *)ctx;
    Scope *at = scope_of_type(x, type);
    while (t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
    if (!at || t->kind != TYPE_NAMED) return DECL_ERROR;
    Found f = find_type(x, at->up, t, 0);
    if (f.nominal) return f.nominal->decl ? f.nominal->decl->kind : DECL_ERROR;
    if (f.state != LOOKUP_NONE || f.aliased || !is_harmless_protocol(t)) return DECL_ERROR;
    return sv_in(t->as.named.name.name, k_no_protocols) ? DECL_ERROR : DECL_PROTOCOL;
}

static bool fact_names_outside(void *ctx, const AstDecl *type, const AstType *t) {
    Index *x = (Index *)ctx;
    Scope *at = scope_of_type(x, type);
    while (t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
    if (t->kind == TYPE_COMPOSITION) {
        for (uint32_t i = 0; i < t->as.comp.type_count; i++) {
            if (!fact_names_outside(ctx, type, t->as.comp.types[i])) return false;
        }
        return true;
    }
    if (!at || t->kind != TYPE_NAMED) return false;
    const Found f = find_type(x, at->up, t, 0);
    return f.state == LOOKUP_NONE && !f.nominal && !f.aliased;
}

static bool names_coding(Index *x, Scope *at, const AstType *t, int depth) {
    static const char *const k_names[] = { "Codable", "Encodable", "Decodable", NULL };
    while (t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
    if (t->kind == TYPE_COMPOSITION) {
        for (uint32_t i = 0; i < t->as.comp.type_count; i++) {
            if (names_coding(x, at, t->as.comp.types[i], depth)) return true;
        }
    }
    if (t->kind != TYPE_NAMED || depth > MAX_ALIASES) return false;
    Found f = find_type(x, at, t, 0);
    if (f.state != LOOKUP_NONE) return false;
    if (f.aliased) return f.type && f.type != t && names_coding(x, f.at, f.type, depth + 1);
    return is_harmless_protocol(t) && sv_in(t->as.named.name.name, k_names);
}

static bool clause_names_coding(Index *x, const AstDecl *d, Scope *at) {
    for (uint32_t i = 0; i < d->as.type_decl.inherit_count; i++) {
        if (names_coding(x, at, d->as.type_decl.inherits[i], 0)) return true;
    }
    return false;
}

static bool fact_is_codable(void *ctx, const AstDecl *type, bool *known) {
    Index *x = (Index *)ctx;
    Scope *at = scope_of_type(x, type);
    DsVec types = {0};
    *known = at && at->nominal && add_all_types(x, at->nominal, NULL, &types, 0);
    for (uint32_t i = 0; i < types.count; i++) {
        const Nominal *n = (const Nominal *)types.items[i];
        bool found = n->decl && clause_names_coding(x, n->decl, n->in);
        for (uint32_t j = 0; !found && j < n->extensions.count; j++) {
            const Scope *ext = (const Scope *)n->extensions.items[j];
            found = clause_names_coding(x, ext->decl, ext->up);
        }
        if (found) return *known = true;
    }
    return false;
}

/* ---- All together ---- */

const DsFacts *ds_facts_from_files(Arena *arena, SourceFile *const *files, uint32_t file_count) {
    Index *x = ARENA_ALLOC(arena, Index);
    x->facts = (DsFacts){
        .ctx = x, .builder = fact_builder, .wrapper = fact_wrapper, .plain_attr = fact_plain_attr,
        .global_actor = fact_global_actor, .closure_builder = fact_closure_builder, .member_builder = fact_member_builder, .expr_type = fact_expr_type,
        .type_kind = fact_type_kind, .names_outside = fact_names_outside, .is_codable = fact_is_codable,
    };
    ds_init(&x->c, arena, &x->facts);
    DsVisitor v = {
        .ctx = x, .decl = index_decl, .stmt = index_stmt, .expr = index_expr, .type = index_type,
        .pattern = index_pattern, .leave_decl = leave_index_decl, .leave_stmt = leave_index_stmt,
        .leave_expr = leave_index_expr,
    };
    for (uint32_t i = 0; i < file_count; i++) {
        x->file = i;
        x->at = &x->module;
        enter_scope(x, NULL, NULL)->is_file = true;
        ds_walk_file(&v, files[i]);
    }
    /* `extension A.B` may need the extension of A that declares B, so go on as long as something is found. */
    DsVec *exts = &x->extensions;
    for (bool found = true; found;) {
        found = false;
        for (uint32_t i = 0; i < exts->count; i++) {
            Scope *ext = (Scope *)exts->items[i];
            if (ext->nominal) continue;
            Found f = find_type(x, ext->up, ext->decl->as.type_decl.ext_type, 0);
            if (!f.nominal) continue;
            bind_extension(x, ext);
            found = true;
        }
    }
    for (uint32_t i = 0; i < exts->count; i++) {
        if (!((Scope *)exts->items[i])->nominal) bind_extension(x, (Scope *)exts->items[i]);
    }
    return &x->facts;
}
