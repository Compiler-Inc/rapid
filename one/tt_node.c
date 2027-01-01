/*
 * tt_node.c: making nodes of the typed tree, the tables of their kinds, and one walk over all of them.
 */
#include "tt_priv.h"

#include <pthread.h>

/* ---- Depth ---- */

bool tt_stack_left(void) {
    static _Thread_local uintptr_t limit;
    if (!limit) {
        size_t size = pthread_get_stacksize_np(pthread_self());
        limit = (uintptr_t)pthread_get_stackaddr_np(pthread_self()) - size + size / 4;
    }
    return (uintptr_t)__builtin_frame_address(0) > limit;
}

/* ---- Making ---- */

bool tt_brings_actor(const TtBody *body) {
    if (ty_is(body->type, TY_FUNC) && body->type->as.func.iso == TY_ISO_PARAM) return true;
    return body->decl && !(body->outer && !body->has_self && dcl_is_local_func(body->decl));
}

const Dcl *tt_isolated_param(const TtBody *body) {
    const DclIso iso = body->iso;
    if (iso.kind == DCL_ISO_SELF) {
        while (body && !body->has_self) body = body->outer;
        return body && body->param_count ? body->params[body->param_count - 1] : NULL;
    }
    if (iso.kind != DCL_ISO_PARAM) return NULL;
    while (body && !tt_brings_actor(body)) body = body->outer;
    return body && iso.param < body->param_count ? body->params[iso.param] : NULL;
}

DclIso tt_iso_of_value(OneCx *cx, const Dcl *owner) {
    const DclIso iso = dcl_isolation(cx, owner);
    return iso.kind == DCL_ISO_SELF || iso.kind == DCL_ISO_PARAM ? (DclIso){.kind = DCL_ISO_NONE} : iso;
}

uint32_t tt_actor_capture(const TtBody *body) {
    if (body->iso.kind != DCL_ISO_SELF && body->iso.kind != DCL_ISO_PARAM) return UINT32_MAX;
    for (uint32_t i = 0; i < body->capture_count; i++)
        if (body->captures[i].is_actor) return i;
    const Dcl *actor = tt_isolated_param(body);
    for (uint32_t i = 0; actor && i < body->capture_count; i++)
        if (body->captures[i].var == actor && !body->captures[i].init) return i;
    return UINT32_MAX;
}

const Dcl *tt_actor_inside(const TtBody *body) {
    const uint32_t at = tt_actor_capture(body);
    return at != UINT32_MAX ? body->captures[at].inner : tt_isolated_param(body);
}

TtExpr *tt_expr(OneCx *cx, TtExprKind kind, const Ty *ty, SrcLoc loc) {
    TtExpr *e = ONE_NEW(cx->arena, TtExpr);
    e->kind = kind;
    e->ty = ty;
    e->loc = loc;
    return e;
}

TtStmt *tt_stmt(OneCx *cx, TtStmtKind kind, SrcLoc loc) {
    TtStmt *s = ONE_NEW(cx->arena, TtStmt);
    s->kind = kind;
    s->loc = loc;
    return s;
}

/* From 1, so that a hole nobody set is never a valid one. */
uint32_t tt_new_hole(OneCx *cx) { return ++cx->hole_count; }

/* ---- Kinds ---- */

static const char *const expr_names[TT_E_COUNT] = { "none",
#define TT_EXPR(ID, name, cap) #name,
#include "tt_nodes.def"
};
static const char *const stmt_names[TT_S_COUNT] = { "none",
#define TT_STMT(ID, name, cap) #name,
#include "tt_nodes.def"
};
static const char *const conv_names[TT_C_COUNT] = { "none",
#define TT_CONV(ID, name) #name,
#include "tt_nodes.def"
};
static const uint8_t expr_caps[TT_E_COUNT] = { ONE_CAP_BASE,
#define TT_EXPR(ID, name, cap) ONE_CAP_##cap,
#include "tt_nodes.def"
};
static const uint8_t stmt_caps[TT_S_COUNT] = { ONE_CAP_BASE,
#define TT_STMT(ID, name, cap) ONE_CAP_##cap,
#include "tt_nodes.def"
};
static const char *const pat_names[TT_P_EXPR + 1] = {
    "any", "var", "tuple", "case", "some", "bool", "is", "expr"
};

static bool in_range(int k, int count) { return k >= 0 && k < count; }

const char *tt_expr_name(TtExprKind k) { return in_range((int)k, TT_E_COUNT) ? expr_names[k] : NULL; }
const char *tt_stmt_name(TtStmtKind k) { return in_range((int)k, TT_S_COUNT) ? stmt_names[k] : NULL; }
const char *tt_conv_name(TtConvKind k) { return in_range((int)k, TT_C_COUNT) ? conv_names[k] : NULL; }
const char *tt_pat_name(TtPatKind k) { return in_range((int)k, TT_P_EXPR + 1) ? pat_names[k] : NULL; }
OneCap tt_expr_cap(TtExprKind k) { return in_range((int)k, TT_E_COUNT) ? (OneCap)expr_caps[k] : ONE_CAP_BASE; }
OneCap tt_stmt_cap(TtStmtKind k) { return in_range((int)k, TT_S_COUNT) ? (OneCap)stmt_caps[k] : ONE_CAP_BASE; }

/* No default: a kind added to tt_nodes.def has to be placed here before this file compiles again. */
TtShape tt_expr_shape(TtExprKind k) {
    switch (k) {
    case TT_E_INT: case TT_E_FLOAT: case TT_E_BOOL: case TT_E_STRING: case TT_E_NIL: case TT_E_REGEX:
        return TT_SH_LIT;
    case TT_E_ARRAY: case TT_E_DICT: case TT_E_TUPLE:
        return TT_SH_LIST;
    case TT_E_VAR: case TT_E_FUNC: case TT_E_MEMBER: case TT_E_SELECTOR:
        return TT_SH_REF;
    case TT_E_SUBSCRIPT: case TT_E_CALL: case TT_E_CASE:
        return TT_SH_CALL;
    case TT_E_ELEM: return TT_SH_ELEM;
    case TT_E_LOAD: return TT_SH_LOAD;
    case TT_E_DISCARD: case TT_E_INOUT: case TT_E_OPT_SCOPE: case TT_E_OPT_BIND: case TT_E_FORCE: case TT_E_TRY:
    case TT_E_TRY_OPT: case TT_E_TRY_FORCE: case TT_E_AWAIT: case TT_E_TYPE_OF: case TT_E_CONSUME: case TT_E_COPY:
    case TT_E_PACK_EXPAND: case TT_E_PACK_EACH: case TT_E_NEVER: case TT_E_TYPE_VALUE:
        return TT_SH_UNARY;
    case TT_E_ASSIGN: case TT_E_APPLY_KEYPATH: return TT_SH_BINARY;
    case TT_E_TERNARY: return TT_SH_TERNARY;
    case TT_E_STMT: return TT_SH_STMT;
    case TT_E_CLOSURE: return TT_SH_CLOSURE;
    case TT_E_KEYPATH: return TT_SH_KEYPATH;
    case TT_E_IS: case TT_E_AS_OPT: case TT_E_AS_FORCE: return TT_SH_CAST;
    case TT_E_CONVERT: return TT_SH_CONVERT;
    case TT_E_OPEN: case TT_E_LET: case TT_E_MAKE_ESCAPABLE: return TT_SH_OPEN;
    case TT_E_BUILTIN: return TT_SH_BUILTIN;
    case TT_E_PLACEHOLDER: return TT_SH_HOLE;
    case TT_E_AVAILABLE: return TT_SH_AVAILABLE;
    case TT_E_DEFAULT_ARG: return TT_SH_DEFAULT_ARG;
    case TT_E_TYPE: case TT_E_CURRENT_ISO: case TT_E_IMAGE_HANDLE: case TT_E_NONE: case TT_E_COUNT:
        return TT_SH_NONE;
    }
    return TT_SH_NONE;
}

TtShape tt_stmt_shape(TtStmtKind k) {
    switch (k) {
    case TT_S_EXPR: case TT_S_RETURN: case TT_S_THROW: case TT_S_YIELD_VALUE: case TT_S_YIELD: case TT_S_DISCARD:
        return TT_SH_S_EXPR;
    case TT_S_LET_VAR: case TT_S_ASYNC_LET: return TT_SH_S_LET;
    case TT_S_FUNC: return TT_SH_S_FUNC;
    case TT_S_TYPE: return TT_SH_S_DECL;
    case TT_S_BREAK: case TT_S_CONTINUE: return TT_SH_S_TARGET;
    case TT_S_FALLTHROUGH: return TT_SH_S_FALL;
    case TT_S_DEFER: case TT_S_BLOCK: return TT_SH_S_BLOCK;
    case TT_S_IF: case TT_S_GUARD: return TT_SH_S_IF;
    case TT_S_WHILE: case TT_S_REPEAT: return TT_SH_S_LOOP;
    case TT_S_FOR_IN: return TT_SH_S_FOR;
    case TT_S_SWITCH: return TT_SH_S_SWITCH;
    case TT_S_DO: return TT_SH_S_DO;
    case TT_S_NONE: case TT_S_COUNT: return TT_SH_NONE;
    }
    return TT_SH_NONE;
}

/* ---- Tables ---- */

static uint32_t hash_ptr(const void *p) {
    uint64_t x = (uint64_t)(uintptr_t)p >> 3;
    x *= 0x9E3779B97F4A7C15ull;
    return (uint32_t)(x >> 32);
}

static struct TtMapSlot *map_slot(const TtMap *m, const void *key) {
    uint32_t i = hash_ptr(key) & (m->cap - 1);
    while (m->slots[i].key && m->slots[i].key != key) i = (i + 1) & (m->cap - 1);
    return &m->slots[i];
}

void *tt_map_get(const TtMap *m, const void *key) {
    return m->cap ? map_slot(m, key)->value : NULL;
}

void **tt_map_at(TtMap *m, const void *key) {
    if (m->count * 2 >= m->cap) {
        TtMap old = *m;
        m->cap = old.cap ? old.cap * 2 : 16;
        m->slots = one_alloc(m->arena, sizeof(*m->slots) * m->cap);
        for (uint32_t i = 0; i < old.cap; i++)
            if (old.slots[i].key) *map_slot(m, old.slots[i].key) = old.slots[i];
    }
    struct TtMapSlot *s = map_slot(m, key);
    if (!s->key) {
        s->key = key;
        m->count++;
    }
    return &s->value;
}

static uint32_t hash_text(StrView s) {
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < s.len; i++) h = (h ^ (unsigned char)s.ptr[i]) * 16777619u;
    return h ^ (h >> 15);
}

static struct TtNameSlot *name_slot(const TtNames *m, StrView key) {
    uint32_t i = hash_text(key) & (m->cap - 1);
    while (m->slots[i].key.ptr && !sv_eq(m->slots[i].key, key)) i = (i + 1) & (m->cap - 1);
    return &m->slots[i];
}

void *tt_names_get(const TtNames *m, StrView key) {
    return m->cap ? name_slot(m, key)->value : NULL;
}

void **tt_names_at(TtNames *m, StrView key) {
    if (m->count * 2 >= m->cap) {
        TtNames old = *m;
        m->cap = old.cap ? old.cap * 2 : 16;
        m->slots = one_alloc(m->arena, sizeof(*m->slots) * m->cap);
        for (uint32_t i = 0; i < old.cap; i++)
            if (old.slots[i].key.ptr) *name_slot(m, old.slots[i].key) = old.slots[i];
    }
    struct TtNameSlot *s = name_slot(m, key);
    if (!s->key.ptr) {
        s->key = key.ptr ? key : sv_empty();
        m->count++;
    }
    return &s->value;
}

/* ---- Walking ---- */

static void walk_exprs(const TtVisit *v, TtExpr *const *items, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) tt_walk_expr(v, items[i]);
}

static void walk_stmts(const TtVisit *v, TtStmt *const *items, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) tt_walk_stmt(v, items[i]);
}

static void walk_args(const TtVisit *v, const TtArg *args, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        tt_walk_expr(v, args[i].expr);
        walk_exprs(v, args[i].items, args[i].item_count);
    }
}

static void walk_call(const TtVisit *v, const TtCall *c) {
    tt_walk_expr(v, c->callee.base);
    tt_walk_expr(v, c->value);
    tt_walk_expr(v, c->hop.actor);
    walk_args(v, c->args, c->arg_count);
}

static void walk_convert(const TtVisit *v, const TtExpr *e) {
    tt_walk_expr(v, e->as.convert.expr);
    tt_walk_expr(v, e->as.convert.inner);
    tt_walk_expr(v, e->as.convert.inner2);
    walk_exprs(v, e->as.convert.elems, e->as.convert.elem_count);
}

static void walk_expr_children(const TtVisit *v, const TtExpr *e) {
    switch (tt_expr_shape(e->kind)) {
    case TT_SH_LIT: tt_walk_expr(v, e->as.lit.init.base); break;
    case TT_SH_LIST:
        tt_walk_expr(v, e->as.list.init.base);
        walk_exprs(v, e->as.list.items, e->as.list.count);
        break;
    case TT_SH_REF: tt_walk_expr(v, e->as.ref.base); break;
    case TT_SH_CALL: walk_call(v, &e->as.call); break;
    case TT_SH_ELEM: tt_walk_expr(v, e->as.elem.base); break;
    case TT_SH_LOAD:
        tt_walk_expr(v, e->as.load.hop.actor);
        tt_walk_expr(v, e->as.load.place);
        break;
    case TT_SH_UNARY: tt_walk_expr(v, e->as.unary); break;
    case TT_SH_BINARY:
        tt_walk_expr(v, e->as.binary.lhs);
        tt_walk_expr(v, e->as.binary.rhs);
        break;
    case TT_SH_TERNARY:
        tt_walk_expr(v, e->as.ternary.cond);
        tt_walk_expr(v, e->as.ternary.yes);
        tt_walk_expr(v, e->as.ternary.no);
        break;
    case TT_SH_STMT: tt_walk_stmt(v, e->as.stmt); break;
    case TT_SH_CLOSURE: tt_walk_body(v, e->as.closure); break;
    case TT_SH_KEYPATH:
        if (!e->as.keypath) break;
        for (uint32_t i = 0; i < e->as.keypath->part_count; i++) {
            tt_walk_expr(v, e->as.keypath->parts[i].ref.base);
            walk_args(v, e->as.keypath->parts[i].args, e->as.keypath->parts[i].arg_count);
        }
        break;
    case TT_SH_CAST: tt_walk_expr(v, e->as.cast.expr); break;
    case TT_SH_CONVERT: walk_convert(v, e); break;
    case TT_SH_OPEN:
        tt_walk_expr(v, e->as.open.value);
        tt_walk_expr(v, e->as.open.body);
        break;
    case TT_SH_BUILTIN: walk_exprs(v, e->as.builtin.args, e->as.builtin.arg_count); break;
    default: break;
    }
}

void tt_walk_expr(const TtVisit *v, const TtExpr *e) {
    if (e && tt_stack_left() && (!v->expr || v->expr(v->ctx, e))) walk_expr_children(v, e);
}

void tt_walk_pat(const TtVisit *v, const TtPat *p) {
    if (!p || !tt_stack_left() || (v->pat && !v->pat(v->ctx, p))) return;
    for (uint32_t i = 0; i < p->sub_count; i++) tt_walk_pat(v, p->subs[i]);
    tt_walk_expr(v, p->match);
}

static void walk_conds(const TtVisit *v, const TtCond *conds, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        tt_walk_pat(v, conds[i].pat);
        tt_walk_expr(v, conds[i].expr);
    }
}

static void walk_clauses(const TtVisit *v, const TtClause *clauses, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        const TtClause *c = &clauses[i];
        for (uint32_t j = 0; j < c->pat_count; j++) {
            tt_walk_pat(v, c->pats[j]);
            if (c->wheres) tt_walk_expr(v, c->wheres[j]);
        }
        walk_stmts(v, c->body, c->body_count);
    }
}

static void walk_stmt_children(const TtVisit *v, const TtStmt *s) {
    switch (tt_stmt_shape(s->kind)) {
    case TT_SH_S_EXPR: tt_walk_expr(v, s->as.expr); break;
    case TT_SH_S_LET:
        tt_walk_pat(v, s->as.let_var.pat);
        tt_walk_expr(v, s->as.let_var.init);
        break;
    case TT_SH_S_FUNC: tt_walk_body(v, s->as.func); break;
    case TT_SH_S_BLOCK: walk_stmts(v, s->as.block.items, s->as.block.count); break;
    case TT_SH_S_IF:
        walk_conds(v, s->as.if_.conds, s->as.if_.cond_count);
        walk_stmts(v, s->as.if_.then_items, s->as.if_.then_count);
        walk_stmts(v, s->as.if_.else_items, s->as.if_.else_count);
        break;
    case TT_SH_S_LOOP:
        walk_conds(v, s->as.loop.conds, s->as.loop.cond_count);
        walk_stmts(v, s->as.loop.items, s->as.loop.count);
        break;
    case TT_SH_S_FOR:
        tt_walk_pat(v, s->as.for_in.pat);
        tt_walk_expr(v, s->as.for_in.make_iterator);
        tt_walk_expr(v, s->as.for_in.next);
        tt_walk_expr(v, s->as.for_in.where);
        walk_stmts(v, s->as.for_in.items, s->as.for_in.count);
        break;
    case TT_SH_S_SWITCH:
        tt_walk_expr(v, s->as.switch_.subject);
        walk_clauses(v, s->as.switch_.clauses, s->as.switch_.clause_count);
        break;
    case TT_SH_S_DO:
        walk_stmts(v, s->as.do_.items, s->as.do_.count);
        walk_clauses(v, s->as.do_.catches, s->as.do_.catch_count);
        break;
    default: break;
    }
}

void tt_walk_stmt(const TtVisit *v, const TtStmt *s) {
    if (s && tt_stack_left() && (!v->stmt || v->stmt(v->ctx, s))) walk_stmt_children(v, s);
}

void tt_walk_body(const TtVisit *v, const TtBody *b) {
    if (!b || (v->body && !v->body(v->ctx, b))) return;
    for (uint32_t i = 0; i < b->capture_count; i++) tt_walk_expr(v, b->captures[i].init);
    if (v->start) v->start(v->ctx, b);
    walk_stmts(v, b->stmts, b->stmt_count);
    if (v->leave) v->leave(v->ctx, b);
}

/* ---- What a body has by its declaration ---- */

static void set_decl_params(OneCx *cx, const DclParam *params, uint32_t count, const Dcl *self, TtBodyFacts *out) {
    const Dcl **list = ONE_NEW_N(cx->arena, const Dcl *, count + 1);
    for (uint32_t i = 0; i < count; i++) list[i] = params[i].decl;
    if (self) list[count] = self;
    out->params = list;
    out->param_count = count + (self ? 1 : 0);
    out->has_self = self != NULL;
}

/* `_modify` and `_read` are no functions that anybody calls by type. Their bodies take the index and give nothing back. */
static const Ty *coroutine_type(OneCx *cx, const Dcl *d) {
    const Ty *storage = d->parent ? dcl_type(cx, d->parent) : NULL;
    if (!ty_known(storage)) return ty_unknown(cx);
    TyFunc f = {.result = ty_void(cx), .escaping = true};
    if (d->parent->kind == DCL_SUBSCRIPT) {
        if (storage->kind != TY_FUNC) return ty_unknown(cx);
        f.params = storage->as.func.params;
        f.param_count = storage->as.func.param_count;
    }
    return ty_func(cx, &f);
}

bool tt_body_facts(OneCx *cx, const Dcl *decl, const TtBody *outer, TtBodyFacts *out) {
    memset(out, 0, sizeof *out);
    out->sig = outer ? outer->sig : NULL;
    if (!decl) return true;
    bool known = dcl_sig(cx, decl, &out->sig);
    out->iso = dcl_isolation(cx, decl);
    if (decl->kind == DCL_VAR) return known;    /* an initial value: its type is written out */
    bool coroutine = decl->kind == DCL_ACCESSOR && (decl->acc == DCL_MODIFY || decl->acc == DCL_READ);
    out->type = coroutine ? coroutine_type(cx, decl) : dcl_type(cx, decl);
    const DclParam *params = NULL;
    uint32_t count = 0;
    if (dcl_params(cx, decl, &params, &count)) set_decl_params(cx, params, count, dcl_self_param(cx, decl), out);
    else known = false;
    return known && ty_known(out->type);
}

const Ty *tt_getter_type(OneCx *cx, const Ty *result) {
    TyFunc f = {.result = result, .escaping = true};
    return ty_func(cx, &f);
}

/* Where the debugger and a crash log say that an expression runs. Of `a.b.c(d)` it is `c`. */
SrcLoc tt_place(const AstExpr *e) {
    for (const AstExpr *x = e; x;) {
        switch (x->kind) {
        case EXPR_CALL: x = x->as.call.callee; break;
        case EXPR_SPECIALIZE: x = x->as.specialize.base; break;
        case EXPR_SUBSCRIPT: x = x->as.call.callee; break;
        case EXPR_MEMBER: return x->as.member.member.loc.line ? x->as.member.member.loc : x->loc;
        case EXPR_IMPLICIT_MEMBER: return x->as.ident.loc.line ? x->as.ident.loc : x->loc;
        default: return x->loc.line ? x->loc : e->loc;
        }
    }
    return e->loc;
}
