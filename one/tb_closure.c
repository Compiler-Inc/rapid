/*
 * tb_closure.c: bodies, closures, local functions, and what they capture.
 *
 * A function and everything written inside it share one TbLocals: a node for each body, an entry for each variable and
 * local function. A body captures the variables it names that belong to a body around it. The same goes for what its
 * inner closures capture, and for what a local function captures that it uses, even if that one is built later. So a
 * capture is passed on at once to all users of a node, and the lists are written when the outermost body is closed.
 *
 * A capture escapes if any body on its way escapes. That decides between the box of a variable and its address.
 */
#include "tb.h"
#include "own.h"
#include "tt_priv.h"

#define NO_NODE UINT32_MAX

typedef struct TbLocals TbLocals;

typedef struct Capture {
    uint32_t var;                   /* index in TbLocals.vars */
    bool escapes;
} Capture;

typedef ONE_VEC(uint32_t) Indexes;

typedef struct Node {
    TtBody *body;                   /* NULL: a local function that is not built yet */
    TtBody *callback;               /* capture-free view for conversions to a C function pointer */
    uint32_t next_closure;          /* next number after the closures written in this body */
    TtExpr *expr;                   /* the node of a closure */
    bool escapes;
    bool in_list;                   /* inside a value of a capture list */
    bool wants_self;                /* needs the dynamic type of self */
    bool keeps_actor;               /* captures the actor of the code around it, even if nothing uses it */
    TtExpr *for_caller;             /* a conversion around it: without that actor it runs on the one of its caller and needs none */
    uint32_t actor;                 /* index in vars + 1: the captured actor that the closure runs on; 0: none */
    ONE_VEC(Capture) captures;
    Indexes users;                  /* bodies that capture whatever this one does */
    TtCapture *listed;              /* the capture list in the source */
    uint32_t listed_count;
} Node;

typedef struct Local {
    const Dcl *decl;
    uint32_t owner;                 /* node */
    TbVarKind kind;
    const Ty *type;
    bool is_ref;
    TyRefKind ref;
    bool is_memory;                 /* a variable; false for functions and purely computed ones */
    bool is_used;
    Indexes bodies;                 /* nodes of the function, or of the accessors */
} Local;

/* Pairs of numbers to a number; no key is zero. */
typedef struct Table {
    uint64_t *keys;
    uint32_t *values;
    uint32_t count, cap;
} Table;

typedef struct Step { uint32_t node, var; bool escapes; } Step;

struct TbLocals {
    Arena *arena;
    ONE_VEC(Node) nodes;
    ONE_VEC(Local) vars;
    Table by_decl;                  /* Dcl to index in vars */
    Table with_list;                /* TtBody of a closure with a capture list to its node */
    Table edges;                    /* (node, var) to position in Node.captures, and (node, user) with the top bit */
    ONE_VEC(Step) work;
    uint32_t self;                  /* index in vars, UINT32_MAX: no self */
    uint32_t mark;                  /* refusals before the function */
};

/* ---- Table ---- */

static uint32_t slot_of(const Table *t, uint64_t key) {
    uint64_t h = key * UINT64_C(0x9E3779B97F4A7C15);
    uint32_t i = (uint32_t)(h >> 32) & (t->cap - 1);
    while (t->keys[i] && t->keys[i] != key) i = (i + 1) & (t->cap - 1);
    return i;
}

static uint32_t *table_find(const Table *t, uint64_t key) {
    if (!t->cap) return NULL;
    uint32_t i = slot_of(t, key);
    return t->keys[i] ? &t->values[i] : NULL;
}

static void table_put(Arena *arena, Table *t, uint64_t key, uint32_t value) {
    if (t->count * 2 >= t->cap) {
        Table old = *t;
        t->cap = old.cap ? old.cap * 2 : 16;
        t->keys = ONE_NEW_N(arena, uint64_t, t->cap);
        t->values = ONE_NEW_N(arena, uint32_t, t->cap);
        for (uint32_t i = 0; i < old.cap; i++) {
            if (!old.keys[i]) continue;
            uint32_t at = slot_of(t, old.keys[i]);
            t->keys[at] = old.keys[i];
            t->values[at] = old.values[i];
        }
    }
    uint32_t at = slot_of(t, key);
    if (!t->keys[at]) t->count++;
    t->keys[at] = key;
    t->values[at] = value;
}

static uint64_t decl_key(const Dcl *d) { return (uint64_t)(uintptr_t)d; }
static uint64_t capture_key(uint32_t node, uint32_t var) { return ((uint64_t)(node + 1) << 32) | var; }
static uint64_t user_key(uint32_t node, uint32_t user) { return (UINT64_C(1) << 63) | capture_key(node, user); }

/* ---- Passing captures on ---- */

static void push_step(TbLocals *l, uint32_t node, uint32_t var, bool escapes) {
    *ONE_PUSH(l->arena, &l->work) = (Step){node, var, escapes};
}

/* True if the node did not know this yet. */
static bool note_capture(TbLocals *l, Step s) {
    Node *n = &l->nodes.items[s.node];
    uint32_t *at = table_find(&l->edges, capture_key(s.node, s.var));
    if (at) {
        if (!s.escapes || n->captures.items[*at].escapes) return false;
        n->captures.items[*at].escapes = true;
        return true;
    }
    table_put(l->arena, &l->edges, capture_key(s.node, s.var), n->captures.count);
    *ONE_PUSH(l->arena, &n->captures) = (Capture){s.var, s.escapes};
    return true;
}

static void capture(TbLocals *l, uint32_t node, uint32_t var, bool escapes) {
    push_step(l, node, var, escapes);
    while (l->work.count) {
        Step s = l->work.items[--l->work.count];
        if (l->vars.items[s.var].owner == s.node) continue;
        s.escapes = s.escapes || l->nodes.items[s.node].escapes;
        if (!note_capture(l, s)) continue;
        const Indexes *users = &l->nodes.items[s.node].users;
        for (uint32_t i = 0; i < users->count; i++) push_step(l, users->items[i], s.var, s.escapes);
    }
}

static void want_self(TbLocals *l, uint32_t node) {
    push_step(l, node, 0, false);
    while (l->work.count) {
        Node *n = &l->nodes.items[l->work.items[--l->work.count].node];
        if (n->wants_self) continue;
        n->wants_self = true;
        for (uint32_t i = 0; i < n->users.count; i++) push_step(l, n->users.items[i], 0, false);
    }
}

/* From now on `user` captures whatever `node` does. */
static void add_user(TbLocals *l, uint32_t node, uint32_t user) {
    if (node == user || table_find(&l->edges, user_key(node, user))) return;
    table_put(l->arena, &l->edges, user_key(node, user), 1);
    *ONE_PUSH(l->arena, &l->nodes.items[node].users) = user;
    for (uint32_t i = 0; i < l->nodes.items[node].captures.count; i++) {
        Capture c = l->nodes.items[node].captures.items[i];
        capture(l, user, c.var, c.escapes);
    }
    if (l->nodes.items[node].wants_self) want_self(l, user);
}

static uint32_t new_node(TbLocals *l, uint32_t outer, bool escapes) {
    uint32_t node = l->nodes.count;
    ONE_PUSH(l->arena, &l->nodes)->escapes = escapes;
    if (outer != NO_NODE) add_user(l, node, outer);
    return node;
}

/* ---- Declaring ---- */

static Local *declare(TbFn *f, const Dcl *d, TbVarKind kind, const Ty *type) {
    TbLocals *l = f->locals;
    uint32_t *known = table_find(&l->by_decl, decl_key(d));
    uint32_t at = known ? *known : l->vars.count;
    if (!known) {
        ONE_PUSH(l->arena, &l->vars)->decl = d;
        table_put(l->arena, &l->by_decl, decl_key(d), at);
    }
    Local *v = &l->vars.items[at];
    v->owner = f->node;
    v->kind = kind;
    v->type = type;
    v->is_memory = true;
    return v;
}

static bool is_self(const Dcl *d) { return d->kind == DCL_PARAM && d->sub == UINT32_MAX; }

void tb_declare(TbFn *f, const Dcl *d, TbVarKind kind, const Ty *type) {
    const Local *v = declare(f, d, kind, type);
    if (is_self(d) && !f->outer) f->locals->self = (uint32_t)(v - f->locals->vars.items);
}

void tb_declare_ref(TbFn *f, const Dcl *var, TbVarKind kind, const Ty *type, TyRefKind ref) {
    Local *v = declare(f, var, kind, type);
    v->is_ref = true;
    v->ref = ref;
}

void tb_declare_same(TbFn *f, const Dcl *var, const Dcl *first) {
    TbLocals *l = f->locals;
    const uint32_t *at = table_find(&l->by_decl, decl_key(first));
    if (at && var != first) table_put(l->arena, &l->by_decl, decl_key(var), *at);
}

void tb_declare_func(TbFn *f, const Dcl *func) {
    Local *v = declare(f, func, TB_LET, NULL);
    v->is_memory = false;
    if (v->bodies.count) return;
    uint32_t node = new_node(f->locals, f->node, false);
    *ONE_PUSH(f->locals->arena, &v->bodies) = node;
    /* It keeps the actor that it runs on, needed or not, and so does whoever calls it. */
    const DclIso iso = func->kind == DCL_FUNC ? dcl_isolation(f->cx, func) : (DclIso){0};
    const Ty *type = iso.kind == DCL_ISO_PARAM ? dcl_type(f->cx, func) : NULL;
    const bool brings = ty_is(type, TY_FUNC) && type->as.func.iso == TY_ISO_PARAM;
    const Dcl *actor = brings || (iso.kind != DCL_ISO_SELF && iso.kind != DCL_ISO_PARAM) ? NULL : tt_isolated_param(f->body);
    const uint32_t *at = actor ? table_find(&f->locals->by_decl, decl_key(actor)) : NULL;
    if (at) capture(f->locals, node, *at, false);
}

static Local *find_local(const TbFn *f, const Dcl *d);

void tb_escape_local(TbFn *f, const Dcl *d) {
    const Local *v = d ? find_local(f, d) : NULL;
    if (!v || !v->bodies.count) return;
    for (uint32_t i = 0; i < v->bodies.count; i++) {
        uint32_t node = v->bodies.items[i];
        Node *n = &f->locals->nodes.items[node];
        if (n->escapes) continue;
        n->escapes = true;
        for (uint32_t c = 0; c < n->captures.count; c++)
            capture(f->locals, node, n->captures.items[c].var, true);
    }
}

void tb_declare_computed(TbFn *f, const Dcl *var, TbVarKind kind, const Ty *type, bool has_memory,
                         const Dcl *const *accessors, uint32_t count) {
    Indexes bodies = {0};
    for (uint32_t i = 0; i < count; i++) {
        tb_declare_func(f, accessors[i]);
        const Local *a = &f->locals->vars.items[*table_find(&f->locals->by_decl, decl_key(accessors[i]))];
        *ONE_PUSH(f->locals->arena, &bodies) = a->bodies.items[0];
    }
    Local *v = declare(f, var, kind, type);
    v->is_memory = has_memory;
    v->bodies = bodies;
}

/* ---- Using ---- */

/* `error` in a `catch` that names nothing: no answer of the checker leads from the clause to its variable, but the
 * rules for names do. The innermost such clause that has no variable yet declares it. */
static bool declare_error(TbFn *f, const Dcl *d) {
    if (d->kind != DCL_VAR || !sv_eq_cstr(d->name, "error")) return false;
    for (TbFn *g = f; g; g = g->outer) {
        for (TbCatch *c = g->catches; c; c = c->up) {
            if (c->pat->kind != TT_P_ANY) continue;
            c->pat->kind = TT_P_VAR;
            c->pat->decl = d;
            tb_declare(g, d, TB_LET, c->pat->ty);
            return true;
        }
    }
    return false;
}

static Local *find_local(const TbFn *f, const Dcl *d) {
    const uint32_t *at = table_find(&f->locals->by_decl, decl_key(d));
    return at ? &f->locals->vars.items[*at] : NULL;
}

/* willSet and didSet touch the memory of their own variable. */
static bool observes(const Dcl *func, const Dcl *var) {
    return func && func->kind == DCL_ACCESSOR && func->parent == var && (func->acc == DCL_WILL_SET || func->acc == DCL_DID_SET);
}

/* Members of a local type may call the functions beside it that capture nothing, which the verifier sees to. */
static bool is_beside_type(const TbFn *f, const Dcl *d) {
    while (f->outer) f = f->outer;
    const Dcl *member = f->body->decl ? f->body->decl : f->body->value_of;
    return d->kind == DCL_FUNC && member && dcl_is_local(member) && !dcl_is_in_code(member);
}

const Dcl *tb_local(TbFn *f, const Dcl *d, SrcLoc loc) {
    if (!d || (d->kind != DCL_VAR && d->kind != DCL_PARAM && d->kind != DCL_FUNC)) return d;
    Local *v = find_local(f, d);
    if (!v) {
        if (d->kind != DCL_PARAM && !dcl_is_in_code(d)) return d;
        if (is_beside_type(f, d)) return d;
        if (!declare_error(f, d)) {
            /* Else what declares it is refused, and that is the reason. */
            if (one_clean_since(f->cx, f->locals->mark)) {
                tb_refuse(f, UNKNOWN, BASE, loc, "a local name is used that nothing in the tree declares");
            }
            return NULL;
        }
        v = find_local(f, d);
    }
    /* Measured: the stock compiler does not find the parameters, variables and captures of a closure that stands in a
     * capture list. A name of theirs is an error there, or means what has the same name further out. */
    if (f->locals->nodes.items[v->owner].in_list && d->name.ptr[0] != '$') {
        tb_refuse(f, UNSUPPORTED, CLOSURES, loc, "a name that a closure inside of a capture list declares");
        return NULL;
    }
    v->is_used = true;
    const Dcl *decl = v->decl;
    uint32_t at = (uint32_t)(v - f->locals->vars.items);
    Indexes bodies = v->bodies;
    if (v->is_memory && v->owner != f->node) capture(f->locals, f->node, at, false);
    if (observes(f->body->decl, decl)) return decl;
    for (uint32_t i = 0; i < bodies.count; i++) add_user(f->locals, bodies.items[i], f->node);
    return decl;
}

bool tb_local_is_place(TbFn *f, const Dcl *d) {
    const Local *v = find_local(f, d);
    return v && v->kind != TB_LET;
}

static TyAnswer is_copyable(TbFn *f, const Ty *t, const GenSig *sig) {
    const Dcl *copyable = dcl_known(f->cx, DCL_K_COPYABLE);
    const Conf *conf;
    return copyable ? ty_conforms(f->cx, t, copyable, sig, &conf) : TY_CANNOT_TELL;
}

/* A noncopyable parameter is consumed when handed on; copyable ones may still be read later. A self that an init makes is
 * no such parameter. */
TtExpr *tb_hand_on(TbFn *f, TtExpr *e) {
    const TtExpr *place = e && e->kind == TT_E_LOAD && !e->as.load.hop.needed ? e->as.load.place : NULL;
    const Local *v = place && place->kind == TT_E_VAR ? find_local(f, place->as.ref.decl) : NULL;
    if (!v || v->kind != TB_VAR || v->is_ref || v->decl->kind != DCL_PARAM) return e;
    const Dcl *func = v->decl->parent;
    if (func && func->kind == DCL_INIT && v->decl == dcl_self_param(f->cx, func)) return e;
    if (is_copyable(f, v->type, f->body->sig) != TY_NO) return e;
    TtExpr *moved = tb_node(f, TT_E_CONSUME, e->ty, e->loc);
    moved->as.unary = e->as.load.place;
    return moved;
}

void tb_note_type(TbFn *f, const Ty *t) {
    if (t && (t->flags & TY_HAS_SELF) && f->outer) want_self(f->locals, f->node);
}

/* ---- Writing the captures down ---- */

static bool describe(TbFn *f, const Local *v, const TtBody *inside, bool escapes, TtCapture *out) {
    static const TtCaptureKind refs[] = {TT_CAP_WEAK, TT_CAP_UNOWNED, TT_CAP_UNMANAGED};
    out->var = out->inner = v->decl;
    out->type = v->type;
    if (v->kind == TB_INOUT) out->kind = TT_CAP_ADDRESS;
    else if (v->kind == TB_VAR) out->kind = escapes ? TT_CAP_BOX : TT_CAP_ADDRESS;
    else out->kind = v->is_ref ? refs[v->ref] : TT_CAP_VALUE;
    if (out->kind != TT_CAP_VALUE || !escapes) return true;
    TyAnswer copyable = is_copyable(f, v->type, inside->sig);
    if (copyable == TY_YES) return true;
    if (copyable != TY_NO) return tb_refuse(f, UNKNOWN, OWNERSHIP, v->decl->loc, "it is not known whether a captured value can be copied");
    if (v->decl->kind == DCL_PARAM)
        return tb_refuse(f, UNSUPPORTED, OWNERSHIP, v->decl->loc, "an escaping closure captures a parameter that cannot be copied");
    out->kind = TT_CAP_BOX;                     /* there is one value, which lives as long as the last closure */
    return true;
}

static bool captures_self(const TbLocals *l, const Node *n) {
    if (l->self == UINT32_MAX) return false;
    for (uint32_t i = 0; i < n->captures.count; i++) {
        if (n->captures.items[i].var == l->self) return true;
    }
    return false;
}

/* What `d` stands for if a capture list `[self]` or `[unowned self]` made it, else NULL; a weak one does not count. */
static const Dcl *listed_self(const TbFn *f, const Dcl *d, const Node **owner) {
    const Local *v = sv_eq_cstr(d->name, "self") ? find_local(f, d) : NULL;
    if (!v || (v->is_ref && v->ref == TY_REF_WEAK)) return NULL;
    *owner = &f->locals->nodes.items[v->owner];
    const TtExpr *from = NULL;
    for (uint32_t i = 0; i < (*owner)->listed_count; i++) if ((*owner)->listed[i].inner == d) from = (*owner)->listed[i].init;
    while (from && from->kind == TT_E_LOAD) from = from->as.load.place;
    return from && from->kind == TT_E_VAR && sv_eq_cstr(from->as.ref.decl->name, "self") ? from->as.ref.decl : NULL;
}

/* Does this code run on a `self`? What is around a closure is settled before the closure. */
static bool runs_on_self(const TbFn *f, const TtBody *body) {
    if (!body || body->iso.kind != DCL_ISO_SELF) return false;
    if (body->decl) return true;
    for (uint32_t i = 1; i < f->locals->nodes.count; i++)
        if (f->locals->nodes.items[i].body == body) return f->locals->nodes.items[i].actor != 0;
    return true;
}

/* Does a closure that uses `d` run on it? Stock takes the isolated parameter, and what `[self]` in a list names, even if
 * that is the `self` of a `guard let self`: only the code around the list has to run on a `self` (measured). */
static bool is_actor(const TbFn *f, const TtBody *closure, const Dcl *d, const Dcl *actor) {
    if (d == actor) return true;
    const Node *owner;
    return closure->iso.kind == DCL_ISO_SELF && listed_self(f, d, &owner) && owner->body && runs_on_self(f, owner->body->outer);
}

/* Is it the actor of a function around the one with the closure? Stock takes the first one that is used. */
static bool is_actor_further_out(const TbFn *f, const TtBody *closure, const Dcl *d) {
    const TtBody *at = closure;
    while (at && !tt_brings_actor(at)) at = at->outer;
    while (at && (at = at->outer)) {
        const Dcl *actor = tt_brings_actor(at) ? tt_isolated_param(at) : NULL;
        const Node *owner;
        for (const Dcl *from = d; actor && from; from = listed_self(f, from, &owner)) if (from == actor) return true;
    }
    return false;
}

/* The variable that is the actor in the body around: what a closure captures that keeps it. NULL: that runs elsewhere. */
static const Local *actor_around(const TbFn *f, const TtBody *closure, const Dcl *actor) {
    const TtBody *around = closure->outer;
    if (!around || around->decl || tt_brings_actor(around)) return find_local(f, actor);     /* a local function always has it */
    for (uint32_t i = 1; i < f->locals->nodes.count; i++) {
        const Node *n = &f->locals->nodes.items[i];
        if (n->body == around) return n->actor ? &f->locals->vars.items[n->actor - 1] : NULL;
    }
    return NULL;
}

static const Ty *actor_type(const TbFn *f, const Dcl *actor) {
    const Local *v = find_local(f, actor);
    return v ? v->type : NULL;
}

/* A closure runs on an actor that is a value only if it uses it: else it has no value to run on. Those around it come
 * first: what is kept only for a closure inside does not count as used. */
static bool settle_isolation(TbFn *f, uint32_t at) {
    Node *n = &f->locals->nodes.items[at];
    if (!n->body) return true;
    DclIso *iso = &n->body->iso;
    if (n->body->decl || (iso->kind != DCL_ISO_SELF && iso->kind != DCL_ISO_PARAM)) return true;
    if (tt_brings_actor(n->body)) return true;
    const Dcl *actor = tt_isolated_param(n->body);
    if (!actor) return tb_refuse(f, UNKNOWN, ISOLATION, n->body->loc, "the actor around a closure is not known");
    const Local *used = NULL;
    bool other = false;
    for (uint32_t i = 0; i < n->captures.count; i++) {
        const Local *v = &f->locals->vars.items[n->captures.items[i].var];
        if (!used && is_actor(f, n->body, v->decl, actor)) used = v;
        other = other || is_actor_further_out(f, n->body, v->decl);
    }
    for (uint32_t i = 0; i < n->listed_count; i++) {
        const Local *v = find_local(f, n->listed[i].inner);
        if (!v->is_used) continue;
        if (!used && is_actor(f, n->body, v->decl, actor)) used = v;
        other = other || is_actor_further_out(f, n->body, v->decl);
    }
    if (other) return tb_refuse(f, UNSUPPORTED, ISOLATION, n->body->loc, "a closure uses the actor of a function further out");
    if (!used && n->keeps_actor) {
        used = actor_around(f, n->body, actor);
        if (used) capture(f->locals, at, (uint32_t)(used - f->locals->vars.items), false);
    }
    if (!used) {
        *iso = (DclIso){.kind = n->for_caller ? DCL_ISO_CALLER : DCL_ISO_NONE};
        if (n->for_caller) {                                 /* made as what its place wants (measured) */
            const Ty *type = n->for_caller->ty;
            *n->for_caller = *n->expr;
            n->expr = n->for_caller;
            n->body->type = n->expr->ty = type;
        }
        n->body->checks_actor = false;
        return true;
    }
    if (used->type != actor_type(f, actor))
        return tb_refuse(f, UNSUPPORTED, ISOLATION, n->body->loc, "a closure runs on an actor of another type than the one around it");
    n->actor = (uint32_t)(used - f->locals->vars.items) + 1;
    return true;
}

/* Puts LET nodes around the closure of `n`, one for each of the first `count` items of its capture list. */
static void hold_listed(TbFn *f, Node *n, uint32_t count) {
    TtExpr *closure = tt_expr(f->cx, TT_E_CLOSURE, n->expr->ty, n->expr->loc), *at = n->expr;
    *closure = *n->expr;
    TtCapture *listed = ONE_NEW_N(f->cx->arena, TtCapture, n->listed_count);
    for (uint32_t i = 0; i < n->listed_count; i++) listed[i] = n->listed[i];
    for (uint32_t i = 0; i < count; i++) {
        TtExpr *value = listed[i].init, *held = tt_expr(f->cx, TT_E_PLACEHOLDER, value->ty, value->loc);
        TtExpr *body = i + 1 < count ? tt_expr(f->cx, TT_E_LET, closure->ty, closure->loc) : closure;
        held->as.hole = tt_new_hole(f->cx);
        *at = (TtExpr){.kind = TT_E_LET, .ty = closure->ty, .loc = closure->loc,
                       .as.open = {.value = value, .hole = held->as.hole, .body = body}};
        listed[i].init = held;
        at = body;
    }
    n->listed = listed;
}

/* An item of the capture list that the body never names is evaluated and given up at once (measured: an object is gone
 * before the closure is called). The items before it are evaluated before it. */
static uint32_t write_listed(TbFn *f, Node *n, TtCapture *list) {
    uint32_t count = 0, held = 0;
    bool *used = n->listed_count ? ONE_NEW_N(f->cx->arena, bool, n->listed_count) : NULL;
    for (uint32_t i = 0; i < n->listed_count; i++) {
        used[i] = find_local(f, n->listed[i].inner)->is_used;
        if (!used[i]) held = i + 1;
    }
    if (held && n->expr) hold_listed(f, n, held);
    for (uint32_t i = 0; i < n->listed_count; i++) {
        if (used[i]) list[count++] = n->listed[i];
    }
    return count;
}

static bool write_captures(TbFn *f, uint32_t node) {
    TbLocals *l = f->locals;
    Node *n = &l->nodes.items[node];
    if (!n->body) return true;
    bool needs_type = n->wants_self && !captures_self(l, n);
    if (needs_type && l->self == UINT32_MAX) {
        return tb_refuse(f, UNKNOWN, CLASSES, n->body->loc, "a closure needs the type of self, but there is no self");
    }
    uint32_t more = n->listed_count + n->captures.count + (needs_type ? 1 : 0), given = n->body->capture_count;
    if (!more) return true;
    TtCapture *list = ONE_NEW_N(f->cx->arena, TtCapture, given + more);
    for (uint32_t i = 0; i < given; i++) list[i] = n->body->captures[i];    /* the key path of a key path function */
    uint32_t count = given + write_listed(f, n, list + given);
    bool ok = true;
    for (uint32_t i = 0; i < n->captures.count; i++) {
        const Capture *c = &n->captures.items[i];
        ok = describe(f, &l->vars.items[c->var], n->body, c->escapes, &list[count++]) && ok;
    }
    if (needs_type) {
        const Local *self = &l->vars.items[l->self];
        if (self->type->kind == TY_METATYPE) ok = describe(f, self, n->body, false, &list[count++]) && ok;   /* a static member */
        else list[count++] = (TtCapture){.kind = TT_CAP_METATYPE, .type = ty_metatype(f->cx, self->type)};
    }
    const Dcl *actor = n->actor ? l->vars.items[n->actor - 1].decl : NULL;
    if (actor == tt_isolated_param(n->body)) actor = NULL;                  /* nobody has to say that one */
    for (uint32_t i = 0; actor && i < count; i++) list[i].is_actor = list[i].inner == actor;
    n->body->captures = list;
    n->body->capture_count = count;
    return ok;
}

/* A C function pointer has no context for values or for generic metadata.
 * A local declaration in a generic function inherits its signature even when
 * neither its type nor its code uses it. Inspect the typed code after capture
 * propagation, including substitutions whose types do not occur in the result. */
static bool closed_type(const Ty *t) {
    return !t || (ty_known(t) && !ty_is_dependent(t));
}

/* An existential opened here supplies its own metadata and witness table.
 * The verifier checks the opening scope separately in each body. */
static bool opened_here(const Ty *t) {
    return ty_is(t, TY_OPENED) && t->as.opened.id && closed_type(t->as.opened.exist);
}

static bool closed_conf(const Conf *c) {
    if (c && c->kind == CONF_ABSTRACT && opened_here(c->type)) return true;
    return !c || (c->kind != CONF_ABSTRACT && c->kind != CONF_PACK && ty_known(c->type) &&
                  !(c->flags & (TY_HAS_UNKNOWN | TY_HAS_PARAM | TY_HAS_ASSOC | TY_HAS_OPENED |
                                TY_HAS_PACK_ELEMENT | TY_HAS_SELF)));
}

static bool closed_subs(const Substs *s) {
    if (!s) return true;
    if (!s->sig) return false;
    for (uint32_t i = 0; i < s->sig->param_count; i++)
        if (!s->types || !s->types[i] || (!closed_type(s->types[i]) && !opened_here(s->types[i]))) return false;
    for (uint32_t i = 0; i < s->sig->conf_count; i++)
        if (s->confs && !closed_conf(s->confs[i])) return false;
    return true;
}

static bool closed_ref(const TtRef *r) {
    return !(r->decl && dcl_is_local_func(r->decl)) && closed_subs(r->subs) && closed_conf(r->conf);
}

static bool closed_expr(void *ctx, const TtExpr *e) {
    bool *ok = ctx;
    if (!*ok || (!closed_type(e->ty) && !opened_here(e->ty))) return *ok = false;
    switch (tt_expr_shape(e->kind)) {
        case TT_SH_REF: return *ok = closed_ref(&e->as.ref);
        case TT_SH_LIT:
            return *ok = closed_ref(&e->as.lit.init) && closed_conf(e->as.lit.conf) && closed_type(e->as.lit.raw);
        case TT_SH_LIST: return *ok = closed_ref(&e->as.list.init) && closed_conf(e->as.list.conf);
        case TT_SH_CALL: return *ok = closed_ref(&e->as.call.callee) && closed_type(e->as.call.func_type);
        case TT_SH_CAST: return *ok = closed_type(e->as.cast.to);
        case TT_SH_CONVERT:
            for (uint32_t i = 0; i < e->as.convert.conf_count; i++)
                if (!closed_conf(e->as.convert.confs[i])) return *ok = false;
            return true;
        case TT_SH_BUILTIN: return *ok = closed_subs(e->as.builtin.subs);
        case TT_SH_DEFAULT_ARG: return *ok = closed_subs(e->as.default_arg.subs);
        case TT_SH_CLOSURE: {
            /* An inner closure may capture the callback's own arguments. The
             * walker also checks its capture initializers and statements. */
            const TtBody *b = e->as.closure;
            if (!b || b->refused || b->decl || !b->outer || b->outer->decl || b->has_self ||
                !closed_type(b->type) || !closed_type(b->iso.actor)) return *ok = false;
            for (uint32_t i = 0; i < b->capture_count; i++)
                if (!closed_type(b->captures[i].type)) return *ok = false;
            return true;
        }
        case TT_SH_OPEN: return *ok = e->kind == TT_E_OPEN && e->as.open.opened_id != 0;
        case TT_SH_KEYPATH: return *ok = false;
        default: return true;
    }
}

static bool closed_pat(void *ctx, const TtPat *p) {
    bool *ok = ctx;
    return *ok = *ok && closed_type(p->ty) && closed_type(p->cast);
}

static bool closed_stmt(void *ctx, const TtStmt *s) {
    bool *ok = ctx;
    return *ok = *ok && s->kind != TT_S_FUNC && s->kind != TT_S_TYPE &&
                 (s->kind != TT_S_FOR_IN || (!s->as.for_in.is_async && s->as.for_in.next)) &&
                 (s->kind != TT_S_DO || closed_type(s->as.do_.thrown));
}

static bool closed_callback(const TtBody *body) {
    if (!body || body->refused || body->capture_count || body->has_self || !body->sig ||
        !ty_is(body->type, TY_FUNC) || !closed_type(body->type) || !closed_type(body->iso.actor)) return false;
    bool ok = true;
    const TtVisit v = {.ctx = &ok, .expr = closed_expr, .pat = closed_pat, .stmt = closed_stmt};
    tt_walk_body(&v, body);
    return ok;
}

static bool close_nested_callback(void *ctx, const TtExpr *e) {
    (void)ctx;
    if (e->kind == TT_E_CLOSURE) e->as.closure->sig = NULL;
    return true;
}

typedef struct Callbacks {
    TbFn *f;
    Node *in;
} Callbacks;

static bool callback_expr(void *ctx, const TtExpr *e) {
    Callbacks *c = ctx;
    TbFn *f = c->f;
    if (e->kind != TT_E_CONVERT || e->as.convert.how != TT_C_FUNC ||
        !ty_is(e->ty, TY_FUNC) || e->ty->as.func.rep != TY_REP_C) return true;
    TtExpr *from = e->as.convert.expr;
    if (!from) return false;
    if (from->kind == TT_E_CLOSURE) {
        if (closed_callback(from->as.closure)) {
            /* Drop inherited generic environments only after checking the entire tree. */
            from->as.closure->sig = NULL;
            tt_walk_body(&(TtVisit){.expr = close_nested_callback}, from->as.closure);
        }
        return false;
    }
    if (from->kind != TT_E_FUNC || from->as.ref.base || !from->as.ref.decl || c->in->body->autoclosure) return false;
    Local *v = find_local(f, from->as.ref.decl);
    if (!v || v->bodies.count != 1) return false;
    Node *node = &f->locals->nodes.items[v->bodies.items[0]];
    const TtBody *b = node->body;
    if (!b || b->decl != from->as.ref.decl) return false;
    const TtBody *scope = c->in->body;
    while (scope && scope != b->outer) scope = scope->outer;
    if (!scope) return false;
    /* A reference from a nested closure needs its own lexical parent and
     * closure number, even if another scope already uses this callback. */
    if (!node->callback || node->callback->outer != c->in->body) {
        const AstDecl *decl = b->decl->ast;
        if (!decl || decl->kind != DECL_FUNC || decl->as.func_decl.generics.param_count || !closed_callback(b)) return false;
        /* Keep the function declaration and direct calls unchanged. The view
         * must live as long as the tree, through lowering and verification. */
        TtBody *plain = ONE_NEW(f->cx->arena, TtBody);
        *plain = *b;
        plain->decl = NULL;
        plain->outer = c->in->body;
        plain->sig = NULL;
        plain->number = c->in->next_closure++;
        node->callback = plain;
    }
    from->kind = TT_E_CLOSURE;
    from->as.closure = node->callback;
    return false;
}

static bool callback_scope(void *ctx, const TtBody *body) {
    return body == ((Callbacks *)ctx)->in->body;
}

/* ---- Opening and closing ---- */

static uint32_t node_for(TbFn *f, bool escapes) {
    if (f->outer && f->body->decl) {
        const Local *known = find_local(f, f->body->decl);
        if (known && known->bodies.count) return known->bodies.items[0];
    }
    return new_node(f->locals, f->outer ? f->outer->node : NO_NODE, escapes);
}

void tb_open(TbFn *f, OneCx *cx, const TqApi *tq, TtFile *file, TbFn *outer, TtBody *body, const Dcl *scope,
             const Ty *result, bool escapes) {
    *f = (TbFn){.cx = cx, .tq = tq, .file = file, .outer = outer, .body = body, .scope = scope, .result = result};
    f->counters = outer && body->autoclosure ? outer->counters : &f->own;
    body->outer = outer ? outer->body : NULL;
    if (outer) {
        f->locals = outer->locals;
        f->self = outer->self;
    } else {
        f->locals = ONE_NEW(cx->arena, TbLocals);
        f->locals->arena = cx->arena;
        f->locals->self = UINT32_MAX;
        f->locals->mark = one_mark(cx);
    }
    f->node = node_for(f, escapes);
    f->in_list = outer && outer->in_list;
    f->locals->nodes.items[f->node].in_list = f->in_list;
    f->locals->nodes.items[f->node].body = body;
}

bool tb_close(TbFn *f) {
    f->locals->nodes.items[f->node].next_closure = f->counters->closures;
    if (f->outer) {
        if (f->body->refused) tb_failed(f->outer);
        return !f->body->refused;
    }
    /* 0 is this body: nothing is outside. The lists come last, they change what the isolation is told from. */
    for (uint32_t i = 1; i < f->locals->nodes.count; i++) {
        if (!settle_isolation(f, i)) tb_failed(f);
    }
    /* Any local function called from an escaping closure/function escapes with it. */
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t i = 1; i < f->locals->nodes.count; i++) {
            Node *n = &f->locals->nodes.items[i];
            if (n->escapes) continue;
            for (uint32_t u = 0; u < n->users.count; u++) {
                uint32_t user = n->users.items[u];
                if (user > 0 && f->locals->nodes.items[user].escapes) {
                    n->escapes = changed = true;
                    break;
                }
            }
        }
    }
    for (uint32_t i = 1; i < f->locals->nodes.count; i++) {
        Node *n = &f->locals->nodes.items[i];
        if (!n->escapes) continue;
        for (uint32_t c = 0; c < n->captures.count; c++)
            capture(f->locals, i, n->captures.items[c].var, true);
    }
    for (uint32_t i = 1; i < f->locals->nodes.count; i++) {
        if (!write_captures(f, i)) tb_failed(f);
    }
    if (!f->body->refused && f->locals->nodes.count > 1) {
        for (uint32_t i = 0; i < f->locals->nodes.count; i++) {
            Callbacks c = {f, &f->locals->nodes.items[i]};
            if (c.in->body && c.in->body->sig)
                tt_walk_body(&(TtVisit){.ctx = &c, .expr = callback_expr, .body = callback_scope}, c.in->body);
        }
    }
    /* Local defaults have their own bodies, outside the statements walked for the enclosing function. */
    for (uint32_t i = 1; i < f->locals->nodes.count; i++) {
        TtBody *body = f->locals->nodes.items[i].body;
        if (body && body->value_of && !body->refused) own_check_tree(f->cx, &(TtFile){.main = body});
    }
    return !f->body->refused;
}

/* ---- Functions ---- */

static TbVarKind param_kind(const Dcl *d, TyOwn own) {
    return own == TY_OWN_INOUT ? TB_INOUT : own == TY_OWN_CONSUMING && d && !(d->flags & DCL_F_LET) ? TB_VAR : TB_LET;
}

static bool declare_param(TbFn *f, const Dcl *d, TbVarKind kind) {
    const Ty *t = d ? dcl_type(f->cx, d) : NULL;
    if (!ty_known(t)) {
        return tb_refuse(f, UNKNOWN, BASE, d ? d->loc : f->body->loc, "the type of a parameter is not known");
    }
    tb_declare(f, d, kind, t);
    return true;
}

/* An accessor of a struct or enum gets self as inout if it writes. */
static bool accessor_mutates(OneCx *cx, const Dcl *func) {
    DclStorage s;
    if (func->flags & DCL_F_MUTATING) return true;
    if (func->kind != DCL_ACCESSOR || !func->parent || !dcl_storage(cx, func->parent, &s)) return false;
    if (func->acc == DCL_GET || func->acc == DCL_READ || func->acc == DCL_BORROW || func->acc == DCL_ADDRESS)
        return s.get_mutating;
    return !s.set_nonmutating;
}

static TbVarKind self_kind(TbFn *f, const Dcl *func, const Ty *self) {
    if (self->kind == TY_METATYPE || self->kind == TY_EXIST_META || ty_is_class(f->cx, self, f->body->sig)) return TB_LET;
    if (func->kind == DCL_INIT || (func->flags & DCL_F_CONSUMING)) return TB_VAR;
    return accessor_mutates(f->cx, func) ? TB_INOUT : TB_LET;
}

static bool declare_params(TbFn *f, const Dcl *func) {
    const DclParam *params;
    uint32_t count;
    if (!dcl_params(f->cx, func, &params, &count)) {
        return tb_refuse(f, UNKNOWN, BASE, func->loc, "the parameters of a function are not known");
    }
    const Dcl *self = dcl_self_param(f->cx, func);
    const Dcl **list = ONE_NEW_N(f->cx->arena, const Dcl *, count + 1);
    bool ok = true;
    for (uint32_t i = 0; i < count; i++) {
        list[i] = params[i].decl;
        ok = declare_param(f, params[i].decl, param_kind(params[i].decl, params[i].own)) && ok;
    }
    if (self) {
        const Ty *t = dcl_type(f->cx, self);
        list[count++] = self;
        ok = declare_param(f, self, ty_known(t) ? self_kind(f, func, t) : TB_LET) && ok;
        f->self = self;
    }
    f->body->params = list;
    f->body->param_count = count;
    f->body->has_self = self != NULL;
    return ok;
}

static bool func_facts(OneCx *cx, const Dcl *func, TtBody *body) {
    body->type = dcl_type(cx, func);
    body->iso = dcl_isolation(cx, func);
    const char *what = !ty_known(body->type) || body->type->kind != TY_FUNC ? "type"
                     : !dcl_sig(cx, func, &body->sig) ? "generic signature"
                     : body->iso.kind == DCL_ISO_UNKNOWN ? "isolation" : NULL;
    if (!what) return true;
    const Dcl *told = func;                                     /* an accessor has it from its property, and so on */
    while (told->parent && !*dcl_why(cx, told)) told = told->parent;
    one_refuse(cx, ONE_TREE, ONE_WHY_UNKNOWN, ONE_CAP_BASE, func->loc, "the %s of the function %.*s is not known: %s",
               what, (int)func->name.len, func->name.ptr, dcl_why(cx, told));
    return false;
}

static bool no_gaps(TbFn *f, const Dcl *owner) {
    SrcLoc first = f->body->loc;
    uint32_t gaps = f->tq->gaps(f->tq->ctx, owner, 0, &first);
    if (!gaps) return true;
    const char *why = f->tq->why(f->tq->ctx);
    if (owner->file == UINT32_MAX)                              /* no line says which one it is */
        return tb_refuse(f, UNKNOWN, BASE, first, "the checker has no answer for %u expressions of the library body of %s, first: %s",
                         gaps, dcl_full_name(f->cx, owner), why);
    return tb_refuse(f, UNKNOWN, BASE, first, "the checker has no answer for %u expressions of a body, first: %s", gaps, why);
}

static void scan_default_expr(TbFn *f, const AstExpr *e);

static void scan_default_stmts(TbFn *f, AstStmt *const *stmts, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        const AstStmt *s = stmts[i];
        if (!s) continue;
        switch (s->kind) {
            case STMT_EXPR: case STMT_RETURN: case STMT_THROW: scan_default_expr(f, s->as.expr); break;
            case STMT_DEFER: scan_default_stmts(f, s->as.block.body, s->as.block.body_count); break;
            case STMT_IF: case STMT_GUARD:
                for (uint32_t k = 0; k < s->as.if_stmt.cond_count; k++) scan_default_expr(f, s->as.if_stmt.conds[k].expr);
                scan_default_stmts(f, s->as.if_stmt.then_body, s->as.if_stmt.then_count);
                scan_default_stmts(f, s->as.if_stmt.else_body, s->as.if_stmt.else_count);
                if (s->as.if_stmt.else_if) scan_default_stmts(f, &s->as.if_stmt.else_if, 1);
                break;
            case STMT_DO:
                scan_default_stmts(f, s->as.do_stmt.body, s->as.do_stmt.body_count);
                for (uint32_t k = 0; k < s->as.do_stmt.catch_count; k++)
                    scan_default_stmts(f, s->as.do_stmt.catches[k].body, s->as.do_stmt.catches[k].body_count);
                break;
            case STMT_DECL:
                if (s->as.decl && (s->as.decl->kind == DECL_LET || s->as.decl->kind == DECL_VAR)) {
                    for (uint32_t k = 0; k < s->as.decl->as.var_decl.binding_count; k++)
                        scan_default_expr(f, s->as.decl->as.var_decl.bindings[k].init);
                }
                break;
            default: break;
        }
    }
}

static bool is_enclosing_local(const TbFn *f, const Local *v) {
    for (const TbFn *g = f->outer; g; g = g->outer) {
        if (v->owner == g->node) return true;
    }
    return false;
}

static void scan_default_expr(TbFn *f, const AstExpr *e) {
    if (!e) return;
    if (e->kind == EXPR_IDENT || e->kind == EXPR_SELF) {
        const TqRef *ref = f->tq->ref(f->tq->ctx, e);
        const Local *v = ref && ref->decl ? find_local(f, ref->decl) : NULL;
        if (v && is_enclosing_local(f, v)) (void)tb_local(f, ref->decl, e->loc);
        return;
    }
    switch (e->kind) {
        case EXPR_MEMBER: scan_default_expr(f, e->as.member.base); break;
        case EXPR_OPTIONAL_CHAIN: case EXPR_FORCE_UNWRAP: case EXPR_PREFIX: case EXPR_POSTFIX:
        case EXPR_AWAIT: case EXPR_UNSAFE: case EXPR_CONSUME: case EXPR_COPY: case EXPR_INOUT:
            scan_default_expr(f, e->as.unary.inner);
            break;
        case EXPR_TRY: scan_default_expr(f, e->as.try_expr.expr); break;
        case EXPR_CAST: scan_default_expr(f, e->as.cast.expr); break;
        case EXPR_SPECIALIZE: scan_default_expr(f, e->as.specialize.base); break;
        case EXPR_BINARY: case EXPR_ASSIGN:
            scan_default_expr(f, e->as.op_expr.lhs);
            scan_default_expr(f, e->as.op_expr.rhs);
            break;
        case EXPR_TERNARY:
            scan_default_expr(f, e->as.ternary.cond);
            scan_default_expr(f, e->as.ternary.then_expr);
            scan_default_expr(f, e->as.ternary.else_expr);
            break;
        case EXPR_CALL: case EXPR_SUBSCRIPT:
            scan_default_expr(f, e->as.call.callee);
            for (uint32_t i = 0; i < e->as.call.arg_count; i++) scan_default_expr(f, e->as.call.args[i].value);
            for (uint32_t i = 0; i < e->as.call.trailer_count; i++) scan_default_expr(f, e->as.call.trailers[i].closure);
            break;
        case EXPR_TUPLE:
            for (uint32_t i = 0; i < e->as.tuple.elem_count; i++) scan_default_expr(f, e->as.tuple.elems[i].value);
            break;
        case EXPR_ARRAY:
            for (uint32_t i = 0; i < e->as.array.elem_count; i++) scan_default_expr(f, e->as.array.elems[i]);
            break;
        case EXPR_DICT:
            for (uint32_t i = 0; i < e->as.dict.elem_count; i++) {
                scan_default_expr(f, e->as.dict.elems[i].key);
                scan_default_expr(f, e->as.dict.elems[i].value);
            }
            break;
        case EXPR_STRING_INTERP:
            for (uint32_t i = 0; i < e->as.interp.part_count; i++) scan_default_expr(f, e->as.interp.parts[i]);
            break;
        case EXPR_CLOSURE:
            for (uint32_t i = 0; i < e->as.closure.capture_count; i++) scan_default_expr(f, e->as.closure.captures[i].init);
            scan_default_stmts(f, e->as.closure.body, e->as.closure.body_count);
            break;
        default: break;
    }
}

/* Swift includes captures of a local function's default-argument expressions in the function's capture set,
 * so calling the function before a captured local is declared is diagnosed even when an explicit argument is passed. */
static void capture_default_locals(TbFn *f, const Dcl *func) {
    if (!f->outer || func->kind != DCL_FUNC) return;
    const DclParam *params = NULL;
    uint32_t count = 0;
    if (!dcl_params(f->cx, func, &params, &count)) return;
    for (uint32_t i = 0; i < count; i++) {
        if (params[i].def == DCL_DEF_GENERATOR && params[i].expr) scan_default_expr(f, params[i].expr);
    }
}

static bool written_body(TbFn *f, const Dcl *func) {
    if (!no_gaps(f, func) || !declare_params(f, func)) return false;
    capture_default_locals(f, func);
    const TqBody *written = f->tq->body_of(f->tq->ctx, func);
    if (!written) return tb_refuse(f, UNKNOWN, BASE, func->loc, "the checker does not give the body of a function");
    return tb_fill_body(f, written);
}

/* The setter of an observed local variable is a body without statements: lw_accessor.c knows what it does. Here only its
 * captures are found, those of the variable. */
static bool implicit_setter(TbFn *f, const Dcl *func) {
    return declare_params(f, func) && tb_local(f, func->parent, func->loc);
}

/* An accessor is where its word is, and a body ends at its closing brace. */
static void body_places(TtBody *body, const Dcl *func) {
    const AstAccessor *a = func->acc_ast;
    const AstDecl *d = func->ast;
    const bool is_func = d && (d->kind == DECL_FUNC || d->kind == DECL_INIT || d->kind == DECL_DEINIT);
    const SrcLoc end = a ? a->body_end : is_func ? d->as.func_decl.body_end : one_no_loc();
    body->loc = a && a->loc.line ? a->loc : func->loc;
    body->end = end.line ? end : body->loc;
}

static void local_defaults(TbFn *outer, const Dcl *func);

TtBody *tb_func(OneCx *cx, const TqApi *tq, TtFile *file, TbFn *outer, const Dcl *func) {
    TtBody *body = ONE_NEW(cx->arena, TtBody);
    body->decl = func;
    body_places(body, func);
    bool ok = func_facts(cx, func, body);
    TbFn f;
    if (outer) dcl_set_local_body(func, body);
    if (outer && func->kind == DCL_FUNC && !func->image && func->file == cx->file) local_defaults(outer, func);
    tb_open(&f, cx, tq, file, outer, body, func, ok ? body->type->as.func.result : ty_unknown(cx), true);
    const bool implicit = func->kind == DCL_ACCESSOR && !func->acc_ast;
    if (!ok || !(implicit ? implicit_setter(&f, func) : written_body(&f, func))) tb_failed(&f);
    tb_close(&f);
    return body;
}

static const Ty *thunk_type(OneCx *cx, const Ty *result) {
    TyFunc t = {.result = result, .escaping = true};
    return ty_func(cx, &t);
}

static void return_value(TbFn *f, const AstExpr *e) {
    TtStmt **stmts = ONE_NEW(f->cx->arena, TtStmt *);
    stmts[0] = tb_return(f, e, e->loc);
    f->body->stmts = stmts;
    f->body->stmt_count = stmts[0] ? 1 : 0;
    if (!stmts[0]) tb_failed(f);
}

static const Ty *escaping(OneCx *cx, const Ty *func) {
    TyFunc t = func->as.func;
    t.escaping = true;
    return ty_func(cx, &t);
}

static bool is_autoclosure(OneCx *cx, const Dcl *scope) {
    const DclParam *params;
    uint32_t count = 0;
    if (scope->kind != DCL_PARAM || !dcl_params(cx, scope->parent, &params, &count)) return false;
    for (uint32_t i = 0; i < count; i++)
        if (params[i].decl == scope) return params[i].autoclosure;
    return false;
}

/* The function for a default argument gives out what may not escape in the function that takes it. */
static void let_escape(TbFn *f, const Ty *want) {
    const Ty *to = escaping(f->cx, want);
    TtExpr *e = f->body->stmt_count ? f->body->stmts[0]->as.expr : NULL;
    f->body->type = thunk_type(f->cx, to);
    if (!e || e->ty == to) return;
    if (e->kind == TT_E_CONVERT && e->as.convert.expr->ty == to) {
        f->body->stmts[0]->as.expr = e->as.convert.expr;
    } else if (e->kind == TT_E_CLOSURE || e->kind == TT_E_CONVERT) {
        e->ty = to;
        if (e->kind == TT_E_CLOSURE) {
            e->as.closure->type = to;
        } else if (e->as.convert.how == TT_C_FUNC && e->as.convert.expr->kind == TT_E_CLOSURE &&
                   ty_is(e->as.convert.expr->ty, TY_FUNC) && !e->as.convert.expr->ty->as.func.escaping) {
            const Ty *inner_to = escaping(f->cx, e->as.convert.expr->ty);
            e->as.convert.expr->ty = inner_to;
            e->as.convert.expr->as.closure->type = inner_to;
        }
        tb_note_type(f, to);
    } else {
        tb_refuse(f, UNSUPPORTED, CLOSURES, e->loc, "a default argument that is a function of this form");
        tb_failed(f);
    }
}

/* The function for a default argument gives one that evaluates it. */
static void return_autoclosure(TbFn *f, const AstExpr *e, const Ty *want) {
    if (want->kind != TY_FUNC) {
        tb_refuse(f, UNKNOWN, CLOSURES, e->loc, "the type of an autoclosure is not known");
        tb_failed(f);
        return;
    }
    TtStmt **stmts = ONE_NEW(f->cx->arena, TtStmt *);
    TtExpr *made = tb_autoclosure(f, e, escaping(f->cx, want));
    if (!made) {
        tb_failed(f);
        return;
    }
    stmts[0] = tt_stmt(f->cx, TT_S_RETURN, e->loc);
    stmts[0]->as.expr = made;
    f->body->stmts = stmts;
    f->body->stmt_count = 1;
}

static TtBody *initial_value(OneCx *cx, const TqApi *tq, TtFile *file, const Dcl *scope, const AstExpr *value,
                             const Ty *want, TbFn *outer) {
    TtBody *body = ONE_NEW(cx->arena, TtBody);
    if (scope->kind == DCL_VAR || scope->kind == DCL_PARAM) body->value_of = scope;
    body->loc = body->end = value->loc;
    body->iso = tt_iso_of_value(cx, scope);
    body->type = thunk_type(cx, want);
    bool ok = ty_known(want) && dcl_sig(cx, scope, &body->sig) && body->iso.kind != DCL_ISO_UNKNOWN;
    TbFn f;
    if (outer) body->decl = scope;
    tb_open(&f, cx, tq, file, outer, body, scope, want, !outer);
    if (ok) {
        if (is_autoclosure(cx, scope)) return_autoclosure(&f, value, want);
        else return_value(&f, value);
        if (scope->kind == DCL_PARAM && ty_is(want, TY_FUNC) && !want->as.func.escaping) let_escape(&f, want);
    } else {
        tb_refuse(&f, UNKNOWN, BASE, value->loc, "%s of an initial value is not known", !ty_known(want) ? "the type" : body->iso.kind == DCL_ISO_UNKNOWN ? "the isolation" : "the generic signature");
        tb_failed(&f);
    }
    tb_close(&f);
    return body;
}

TtBody *tb_initial_value(OneCx *cx, const TqApi *tq, TtFile *file, const Dcl *scope, const AstExpr *value,
                         const Ty *want) {
    return initial_value(cx, tq, file, scope, value, want, NULL);
}

/* Even an unused default must be checked. Its captures belong to the surrounding lexical scope. */
static void local_defaults(TbFn *outer, const Dcl *func) {
    const DclParam *params;
    uint32_t count;
    if (!dcl_params(outer->cx, func, &params, &count)) return;
    for (uint32_t i = 0; i < count; i++) {
        const DclParam *p = &params[i];
        if (!p->expr || !p->decl || p->def != DCL_DEF_GENERATOR) continue;
        const Ty *type = tq_default_type(outer->cx, func, i);
        (void)initial_value(outer->cx, outer->tq, outer->file, p->decl, p->expr, type, outer);
    }
}

/* ---- Autoclosures ---- */

static TtExpr *closure_node(TbFn *f, const TbFn *inside) {
    TtBody *body = inside->body;
    TtExpr *n = tt_expr(f->cx, TT_E_CLOSURE, body->type, body->loc);
    n->as.closure = body;
    f->locals->nodes.items[inside->node].expr = n;
    tb_note_type(f, body->type);
    return n;
}

/* A @Sendable autoclosure, and so that of an `async let`, leaves the actor of the code around it; every other one stays
 * there, async or not (measured). If it does not use that actor, settle_isolation has the last word. */
DclIso tb_autoclosure_iso(const TbFn *f, const TyFunc *t) {
    if (t->iso == TY_ISO_GLOBAL_ACTOR) return (DclIso){.kind = DCL_ISO_GLOBAL_ACTOR, .actor = t->global_actor};
    if (t->iso == TY_ISO_CALLER) return (DclIso){.kind = DCL_ISO_CALLER};
    DclIsoKind here = f->body->iso.kind;
    return t->sendable || here == DCL_ISO_CALLER || here == DCL_ISO_ERASED ? (DclIso){.kind = DCL_ISO_NONE} : f->body->iso;
}

static TtExpr *autoclosure(TbFn *f, const AstExpr *e, const Ty *func, bool waited_for) {
    if (!ty_known(func) || func->kind != TY_FUNC) {
        tb_refuse(f, UNKNOWN, CLOSURES, e->loc, "the type of an autoclosure is not known");
        return NULL;
    }
    const TyFunc *t = &func->as.func;
    TtBody *body = ONE_NEW(f->cx->arena, TtBody);
    body->number = f->counters->autoclosures++;
    body->autoclosure = true;
    body->type = func;
    body->sig = f->body->sig;
    body->iso = tb_autoclosure_iso(f, t);
    body->waited_for = waited_for;
    body->loc = body->end = e->loc;
    TbFn g;
    tb_open(&g, f->cx, f->tq, f->file, f, body, f->scope, t->result, t->escaping && !waited_for);
    return_value(&g, e);
    TtExpr *made = tb_close(&g) ? closure_node(f, &g) : NULL;
    if (made) made->loc = tb_start_of(e);
    return made;
}

TtExpr *tb_autoclosure(TbFn *f, const AstExpr *e, const Ty *func) { return autoclosure(f, e, func, false); }

TtExpr *tb_async_value(TbFn *f, const AstExpr *e, const Ty *ty, const Ty *thrown) {
    TyFunc t = {.result = ty, .thrown = thrown, .async = true, .sendable = true, .escaping = true};
    return autoclosure(f, e, ty_func(f->cx, &t), true);
}

/* ---- Closures ---- */

static TyRefKind ref_kind(uint64_t mods) {
    if (mods & MOD_WEAK) return TY_REF_WEAK;
    return mods & MOD_UNOWNED_UNSAFE ? TY_REF_UNMANAGED : TY_REF_UNOWNED;
}

#define REF_MODS (MOD_WEAK | MOD_UNOWNED | MOD_UNOWNED_SAFE | MOD_UNOWNED_UNSAFE)

/* `[x]`, `[x = e]`, `[weak self]`: the values are computed outside, where the closure is made. That of a weak or unowned one
 * is the reference itself. */
static bool listed_capture(TbFn *f, const AstCaptureItem *item, const TqCapture *known, TtCapture *out) {
    static const TtCaptureKind refs[] = {TT_CAP_WEAK, TT_CAP_UNOWNED, TT_CAP_UNMANAGED};
    if (!item->init || !known->inner || !ty_known(known->type)) {
        return tb_refuse(f, UNKNOWN, CLOSURES, item->name.loc, "the variable of a capture list is not known");
    }
    bool is_ref = (item->mods & REF_MODS) != 0;
    out->kind = is_ref ? refs[ref_kind(item->mods)] : TT_CAP_VALUE;
    out->inner = known->inner;
    out->type = known->type;
    const bool in_list = f->in_list;
    f->in_list = true;
    out->init = tb_convert(f, tb_value_any(f, item->init), known->type, false);
    f->in_list = in_list;
    return out->init != NULL;
}

static bool listed_captures(TbFn *f, const AstExpr *e, const TqClosure *q, TtCapture **out) {
    uint32_t count = e->kind == EXPR_CLOSURE ? e->as.closure.capture_count : 0;
    if (count != q->capture_count) {
        return tb_refuse(f, UNKNOWN, CLOSURES, e->loc, "the checker does not know the variables of a capture list");
    }
    *out = count ? ONE_NEW_N(f->cx->arena, TtCapture, count) : NULL;
    bool ok = true;
    for (uint32_t i = 0; i < count; i++) {
        ok = listed_capture(f, &e->as.closure.captures[i], &q->captures[i], &(*out)[i]) && ok;
    }
    return ok;
}

TtCapture *tb_listed(TbFn *f, const TtBody *closure, uint32_t *count) {
    const uint32_t *at = table_find(&f->locals->with_list, (uint64_t)(uintptr_t)closure);
    *count = at ? f->locals->nodes.items[*at].listed_count : 0;
    return at ? f->locals->nodes.items[*at].listed : NULL;
}

static void declare_listed(TbFn *g, const AstExpr *e, TtCapture *listed, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        const Dcl *d = listed[i].inner;
        TbVarKind kind = listed[i].kind == TT_CAP_WEAK && !(d->flags & DCL_F_LET) ? TB_VAR : TB_LET;
        if (listed[i].kind == TT_CAP_VALUE) tb_declare(g, d, kind, listed[i].type);
        else tb_declare_ref(g, d, kind, listed[i].type, ref_kind(e->as.closure.captures[i].mods));
        if (sv_eq_cstr(d->name, "self")) g->self = d;
    }
    Node *n = &g->locals->nodes.items[g->node];
    n->listed = listed;
    n->listed_count = count;
    if (count) table_put(g->locals->arena, &g->locals->with_list, (uint64_t)(uintptr_t)g->body, g->node);
}

static bool closure_params(TbFn *g, const TqClosure *q) {
    const TyFunc *t = &q->type->as.func;
    if (q->param_count != t->param_count) {
        return tb_refuse(g, UNKNOWN, CLOSURES, g->body->loc, "a closure has other parameters than its type");
    }
    bool ok = true;
    for (uint32_t i = 0; i < q->param_count; i++) ok = declare_param(g, q->params[i], param_kind(q->params[i], t->params[i].own)) && ok;
    g->body->params = q->params;
    g->body->param_count = q->param_count;
    return ok;
}

/* The single expression of a closure is its result. An `if` is one only if it cannot be an ordinary statement. */
static bool returns_implicitly(TbFn *g, const TqClosure *q) {
    if (q->body_count != 1 || q->drops_value) return false;
    const AstStmt *s = q->body[0];
    if (s->kind == STMT_EXPR) return true;
    return !ty_is_void(g->result) && tb_is_value_stmt(s);
}

TtExpr *tb_closure(TbFn *f, const AstExpr *e) {
    const TqClosure *q = f->tq->closure(f->tq->ctx, e);
    if (!q || !ty_known(q->type) || q->type->kind != TY_FUNC) {
        tb_refuse(f, UNKNOWN, CLOSURES, e->loc, "the type of a closure is not known");
        return NULL;
    }
    TtCapture *listed;
    bool ok = listed_captures(f, e, q, &listed);
    TtBody *body = ONE_NEW(f->cx->arena, TtBody);
    body->number = f->counters->closures++;
    body->type = q->type;
    body->sig = f->body->sig;
    body->iso = f->tq->isolation(f->tq->ctx, e);
    body->checks_actor = q->checks_actor;
    body->older = q->older;
    body->loc = body->end = e->loc;
    if (e->kind == EXPR_CLOSURE && e->as.closure.body_end.line) body->end = e->as.closure.body_end;
    if (body->iso.kind == DCL_ISO_UNKNOWN) {
        ok = tb_refuse(f, UNKNOWN, ISOLATION, e->loc, "the isolation of a closure is not known");
    }
    if (!ok) return NULL;
    TbFn g;
    tb_open(&g, f->cx, f->tq, f->file, f, body, f->scope, q->type->as.func.result, q->type->as.func.escaping);
    declare_listed(&g, e, listed, q->capture_count);
    TqBody written = {.stmts = q->body, .count = q->body_count, .drops_value = q->drops_value,
                      .implicit_return = returns_implicitly(&g, q)};
    if (!closure_params(&g, q) || !tb_fill_body(&g, &written)) tb_failed(&g);
    g.locals->nodes.items[g.node].keeps_actor = q->keeps_actor;
    TtExpr *made = tb_close(&g) ? closure_node(f, &g) : NULL;
    if (!made || !q->from_caller) return made;
    TyFunc type = q->type->as.func;
    type.iso = TY_ISO_CALLER;
    return g.locals->nodes.items[g.node].for_caller = tb_convert(f, made, ty_func(f->cx, &type), false);
}
