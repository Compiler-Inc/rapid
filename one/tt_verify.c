/*
 * tt_verify.c: checks every promise at the top of tt.h, so that lowering need not check any.
 *
 * One pass over the tree, with a table of what is in scope: variables, holes, opened types, jump targets. A place wants
 * exactly one type; types are interned, so that is a comparison of pointers. The first mistake in a body ends its
 * check. A mistake is ONE_WHY_BUG; a declaration whose facts are not known is ONE_WHY_UNKNOWN, since then nothing can
 * be said about the tree. The texts name nodes and rules, never anything of the program.
 */
#include "tt_priv.h"
#include "dcl_lists.h"
#include "dcl_sendable.h"

/* A variable of the body in work or of one around it. */
typedef struct Local {
    const TtBody *body;         /* where it can be used without another capture */
    const Ty *type;             /* of its storage */
    bool live;
    bool late;                  /* declared without a value: a `let` may be assigned */
    bool is_param, is_self;
    bool is_computed;           /* no memory: closures capture what its accessors capture */
    TyOwn own;
    uint32_t pattern;           /* the last pattern that binds it, 0: none in a clause */
} Local;

typedef struct Hole {
    const Ty *type;
    bool live, lvalue, either;  /* `either`: may be used as a place or as a value */
    const TtExpr *value;        /* what an OPEN or a LET puts there */
} Hole;

/* What changes when the check enters a closure, a `defer`, a `try?` or a `do`. */
typedef struct Flow {
    bool can_throw;             /* something around catches or hands on */
    const Ty *thrown;           /* the exact type a THROW needs; NULL: any */
    const Ty *yielded;          /* type of the enclosing STMT expression */
    const TtStmt *in_switch;
    uint32_t clause, clause_count;
    uint32_t opt_scopes, expansions;
    uint32_t pack_loops;        /* `for x in repeat ..` around this place: elements are there, but no `each` */
    uint32_t element;           /* the number of the opened packs of the innermost expansion, 0: none seen yet */
    uint32_t jump_floor;        /* targets opened below this depth are out of reach */
    bool in_defer;
    bool in_local_default;      /* checking an inlined local-function default argument */
} Flow;

/* `case a, b`: the patterns of a clause are numbered through; all of them bind the variables of the first. */
typedef struct Clause { uint32_t first, now, bound; } Clause;

typedef struct Verifier {
    OneCx *cx;
    TtBody *top;                /* gets the mark; NULL for a global without an initial value */
    const TtBody *body;
    const GenSig *sig;
    Flow flow;
    TtMap locals, future, holes, opened, targets, types;
    TtMap rounds;               /* the first pack that is looked at in the rounds of an expansion, by the number of their elements */
    TtMap near;                 /* bodies of the local functions in the blocks around */
    ONE_VEC(const Dcl *) scope;
    ONE_VEC(const Dcl *) future_scope;
    uint32_t depth;             /* number of open targets */
    Clause clause;              /* of the pattern in work; all 0: it stands alone */
    uint32_t patterns;
    const TtLoad *load;         /* the LOAD whose place is checked next */
    const char *node;
    SrcLoc loc;
    OneCap cap;
} Verifier;

#define CHECK(x) do { if (!(x)) return false; } while (0)

static bool refuse(Verifier *v, OneWhy why, const char *text) {
    if (v->top) v->top->refused = true;
    return one_refuse(v->cx, ONE_TREE, why, v->cap, v->loc, "%s: %s", v->node, text);
}
static bool bad(Verifier *v, const char *text) { return refuse(v, ONE_WHY_BUG, text); }
static bool not_known(Verifier *v, const char *text) { return refuse(v, ONE_WHY_UNKNOWN, text); }

static bool too_deep(Verifier *v) { return refuse(v, ONE_WHY_TODO, "the code is nested deeper than the stack is"); }

/* With what the declaration itself has to say about it. */
static bool not_known_of(Verifier *v, const Dcl *d, const char *text) {
    const char *why = dcl_why(v->cx, d);
    return not_known(v, why && *why ? one_printf(v->cx->arena, "%s: %s", text, why) : text);
}

/* ---- Types ---- */

/* Key paths open an existential with id zero. TtMap reserves NULL for empty slots. */
static const void *number_key(uint32_t n) { return (const void *)(((uintptr_t)n + 1u) << 3); }

static bool opened_live(const Verifier *v, const Ty *t);

static bool list_live(const Verifier *v, const Ty *const *items, uint32_t count) {
    for (uint32_t i = 0; i < count; i++)
        if (!opened_live(v, items[i])) return false;
    return true;
}

static bool func_live(const Verifier *v, const TyFunc *f) {
    for (uint32_t i = 0; i < f->param_count; i++)
        if (!opened_live(v, f->params[i].type)) return false;
    return opened_live(v, f->result) && opened_live(v, f->thrown);
}

/* Every opened type in `t` belongs to an OPEN around this place. */
static bool opened_live(const Verifier *v, const Ty *t) {
    if (!t || !(t->flags & TY_HAS_OPENED)) return true;
    switch (t->kind) {
    case TY_OPENED: return tt_map_get(&v->opened, number_key(t->as.opened.id)) == v;
    case TY_NOMINAL: return list_live(v, t->as.nominal.args, t->as.nominal.arg_count);
    case TY_PACK: return list_live(v, t->as.pack.elems, t->as.pack.count);
    case TY_TUPLE:
        for (uint32_t i = 0; i < t->as.tuple.count; i++)
            if (!opened_live(v, t->as.tuple.elems[i].type)) return false;
        return true;
    case TY_FUNC: return func_live(v, &t->as.func);
    case TY_ASSOC: return opened_live(v, t->as.assoc.base);
    case TY_REF: return opened_live(v, t->as.ref.type);
    case TY_OPAQUE: return list_live(v, t->as.opaque.subs->types, t->as.opaque.subs->sig->param_count);
    case TY_EXIST:
        for (uint32_t i = 0; i < t->as.exist.req_count; i++)
            if (!opened_live(v, t->as.exist.reqs[i].type)) return false;
        return opened_live(v, t->as.exist.superclass);
    case TY_METATYPE: case TY_EXIST_META: case TY_PACK_EXPANSION: case TY_SELF: case TY_ERROR_BOX:
        return opened_live(v, t->as.inner);
    default: return true;
    }
}

/* One `repeat` goes over packs of the same shape, in a type as in code. */
static bool even_packs(Verifier *v, const Ty *t) {
    if (!t || !(t->flags & (TY_HAS_PACK | TY_HAS_PACK_ELEMENT))) return true;
    const Ty *pack = NULL, *other = NULL;
    if (t->kind == TY_PACK_EXPANSION) {
        pack = ty_first_pack(t->as.inner);
        other = ty_uneven_pack(v->sig, t->as.inner);
    } else if (t->kind == TY_PACK_ELEMENT) {
        void **first = tt_map_at(&v->rounds, number_key(t->as.pack_element.id));
        if (!*first) *first = (void *)(uintptr_t)t->as.pack_element.pack;
        pack = *first;
        if (!ty_even_packs(v->sig, pack, t->as.pack_element.pack)) other = t->as.pack_element.pack;
    }
    if (other) {
        if (v->top) v->top->refused = true;
        return one_refuse(v->cx, ONE_TREE, ONE_WHY_SOURCE, ONE_CAP_PACKS, v->loc,
                          "pack expansion requires that '%s' and '%s' have the same shape", ty_str(v->cx, pack), ty_str(v->cx, other));
    }
    for (uint32_t i = 0, n = ty_child_count(t); i < n; i++) CHECK(even_packs(v, ty_child(t, i)));
    return true;
}

/* Known, formal, reduced, and valid at this place. */
static bool good_type(Verifier *v, const Ty *t) {
    if (!t) return bad(v, "a type is missing");
    const void *sig_mark = v->sig ? (const void *)v->sig : (const void *)v;
    if (tt_map_get(&v->types, t) == sig_mark) return true;
    if (!ty_known(t)) return bad(v, "a type is not known");
    if (t->flags & TY_HAS_LOWERED) return bad(v, "a lowered type stands in the tree");
    if (ty_reduce(v->cx, t, v->sig) != t) return bad(v, one_printf(v->cx->arena, "a type is not reduced: %s", ty_str(v->cx, t)));
    if (!opened_live(v, t)) return bad(v, "an opened type is used outside of its OPEN");
    if (t->flags & TY_HAS_PACK_ELEMENT && !v->flow.expansions && !v->flow.pack_loops)
        return bad(v, "the element of a pack is used outside of an expansion");
    CHECK(even_packs(v, t));
    if (!(t->flags & (TY_HAS_OPENED | TY_HAS_PACK_ELEMENT))) *tt_map_at(&v->types, t) = (void *)(uintptr_t)sig_mark;
    return true;
}

static bool same(Verifier *v, const Ty *got, const Ty *want, const char *text) {
    return got == want || bad(v, text);
}

static bool is_nominal(Verifier *v, const Ty *t, DclKnown which) {
    return ty_is(t, TY_NOMINAL) && dcl_is_known(v->cx, t->as.nominal.decl, which);
}

static const Ty *arg_of(const Ty *t, uint32_t i) {
    return ty_is(t, TY_NOMINAL) && i < t->as.nominal.arg_count ? t->as.nominal.args[i] : NULL;
}

static bool is_metatype(const Ty *t) { return ty_is(t, TY_METATYPE) || ty_is(t, TY_EXIST_META); }

static bool is_pointer(Verifier *v, const Ty *t) {
    static const DclKnown kinds[] = {
        DCL_K_UNSAFE_POINTER, DCL_K_UNSAFE_MUTABLE_POINTER, DCL_K_UNSAFE_RAW_POINTER, DCL_K_UNSAFE_MUTABLE_RAW_POINTER,
        DCL_K_AUTORELEASING_POINTER, DCL_K_OPAQUE_POINTER,
    };
    for (uint32_t i = 0; i < sizeof kinds / sizeof *kinds; i++)
        if (is_nominal(v, t, kinds[i])) return true;
    return false;
}

/* What may differ between two types: `self` stands for dynamic Self, or the element `element` for each parameter pack. */
typedef struct Match { const Ty *self; uint32_t *element; } Match;

static bool match_list(const Ty *const *a, const Ty *const *b, uint32_t count, const Match *m);

/* All packs of an expansion are opened under one number. */
static bool match_element(const Ty *pack, const Ty *got, uint32_t *number) {
    if (!pack->as.param.is_pack || got->kind != TY_PACK_ELEMENT || got->as.pack_element.pack != pack) return false;
    if (!*number) *number = got->as.pack_element.id;
    return *number == got->as.pack_element.id;
}

static bool match_func_types(const TyFunc *a, const TyFunc *b, const Match *m);
static bool match_exist(const Ty *a, const Ty *b, const Match *m);

static bool match(const Ty *want, const Ty *got, const Match *m) {
    if (want == got && !(m->element && want && want->flags & TY_HAS_PACK)) return true;
    if (!want || !got) return false;
    if (want->kind == TY_SELF && !m->element) return got == m->self;
    if (want->kind == TY_PARAM && m->element) return match_element(want, got, m->element);
    if (!(want->flags & (m->element ? TY_HAS_PACK : TY_HAS_SELF)) || want->kind != got->kind) return false;
    switch (want->kind) {
    case TY_NOMINAL:
        return want->as.nominal.decl == got->as.nominal.decl && want->as.nominal.arg_count == got->as.nominal.arg_count
            && match_list(want->as.nominal.args, got->as.nominal.args, want->as.nominal.arg_count, m);
    case TY_TUPLE:
        if (want->as.tuple.count != got->as.tuple.count) return false;
        for (uint32_t i = 0; i < want->as.tuple.count; i++)
            if (!sv_eq(want->as.tuple.elems[i].label, got->as.tuple.elems[i].label)
                || !match(want->as.tuple.elems[i].type, got->as.tuple.elems[i].type, m)) return false;
        return true;
    case TY_FUNC: return match_func_types(&want->as.func, &got->as.func, m);
    case TY_ASSOC:
        return want->as.assoc.assoc == got->as.assoc.assoc && match(want->as.assoc.base, got->as.assoc.base, m);
    case TY_METATYPE: case TY_EXIST_META: case TY_SELF:
        return match(want->as.inner, got->as.inner, m);
    case TY_PACK_EXPANSION:     /* one inside opens its own packs */
        return m->element ? want == got : match(want->as.inner, got->as.inner, m);
    case TY_PACK:
        return want->as.pack.count == got->as.pack.count
            && match_list(want->as.pack.elems, got->as.pack.elems, want->as.pack.count, m);
    case TY_REF: return want->as.ref.kind == got->as.ref.kind && match(want->as.ref.type, got->as.ref.type, m);
    case TY_OPAQUE: {
        const Substs *a = want->as.opaque.subs, *b = got->as.opaque.subs;
        return want->as.opaque.owner == got->as.opaque.owner && want->as.opaque.index == got->as.opaque.index
            && a && b && a->sig == b->sig && match_list(a->types, b->types, a->sig->param_count, m);
    }
    case TY_EXIST: return match_exist(want, got, m);
    default: return false;
    }
}

static bool match_func_types(const TyFunc *a, const TyFunc *b, const Match *m) {
    if (a->param_count != b->param_count || a->async != b->async || a->escaping != b->escaping) return false;
    for (uint32_t i = 0; i < a->param_count; i++)
        if (a->params[i].own != b->params[i].own || !match(a->params[i].type, b->params[i].type, m)) return false;
    return match(a->result, b->result, m) && match(a->thrown, b->thrown, m);
}

static bool match_exist(const Ty *a, const Ty *b, const Match *m) {
    if (a->as.exist.proto_count != b->as.exist.proto_count || a->as.exist.req_count != b->as.exist.req_count
        || a->as.exist.any_object != b->as.exist.any_object || a->as.exist.inverses != b->as.exist.inverses) return false;
    for (uint32_t i = 0; i < a->as.exist.proto_count; i++)
        if (a->as.exist.protos[i] != b->as.exist.protos[i]) return false;
    for (uint32_t i = 0; i < a->as.exist.req_count; i++) {
        const GenReq *p = &a->as.exist.reqs[i], *q = &b->as.exist.reqs[i];
        if (p->kind != q->kind || p->subject != q->subject || !match(p->type, q->type, m)) return false;
    }
    return match(a->as.exist.superclass, b->as.exist.superclass, m);
}

/* `got` is the declared type `want` with the type of the receiver in place of dynamic Self. */
static bool match_self(const Ty *want, const Ty *got, const Ty *self) {
    return match(want, got, &(Match){.self = self});
}

static bool match_list(const Ty *const *a, const Ty *const *b, uint32_t count, const Match *m) {
    for (uint32_t i = 0; i < count; i++)
        if (!match(a[i], b[i], m)) return false;
    return true;
}

/* The type of the receiver, without its metatype. */
static const Ty *receiver(const TtRef *r) {
    const Ty *t = r->base ? r->base->ty : NULL;
    return is_metatype(t) ? t->as.inner : t;
}

/* Whether it throws depends on the arguments, or on the conformance. */
static bool may_rethrow(const TtRef *r) {
    return r->dispatch == TT_WITNESS || (r->decl && r->decl->ast && r->decl->ast->mods & MOD_RETHROWS);
}

static bool match_thrown(Verifier *v, const Ty *want, const Ty *got, const TtRef *r) {
    if (match_self(want, got, receiver(r))) return true;
    return want && !got && (may_rethrow(r) || ty_is_never(v->cx, want));
}

/* A convenience init that a subclass inherits is called on the subclass and makes one of those, any init of a class that
 * is called on a type parameter makes one of that, and `Self(...)` a Self. */
static bool makes_subclass(const TtRef *r) {
    const Ty *t = receiver(r);
    const bool is_some = ty_is(t, TY_PARAM) || ty_is(t, TY_ASSOC) || ty_is(t, TY_OPAQUE) || ty_is(t, TY_SELF);
    return r->decl->kind == DCL_INIT && (r->decl->flags & DCL_F_CONVENIENCE || is_some);
}

static bool is_bare_any_object(const Ty *t) {
    if (ty_is(t, TY_OPENED)) t = t->as.opened.exist;
    return ty_is(t, TY_EXIST) && t->as.exist.any_object && !t->as.exist.proto_count && !t->as.exist.superclass;
}

static bool is_dynamic_any_object(Verifier *v, const TtRef *r) {
    return r->dispatch == TT_OBJC && r->base && is_bare_any_object(receiver(r)) &&
           dcl_may_lack(v->cx, r->decl, r->base->ty, v->sig);
}

/* The function type of a use against that of the declaration. Isolation, @Sendable and escaping may differ: the checker
 * adjusts them at the reference. */
static bool match_func(Verifier *v, const Ty *want, const Ty *got, const TtRef *r) {
    if (dcl_may_lack(v->cx, r->decl, receiver(r), v->sig)) {
        want = ty_wrapped(v->cx, want);
        const Ty *ug = ty_wrapped(v->cx, got);
        if (ug || !is_dynamic_any_object(v, r)) got = ug;
    }
    if (!ty_is(want, TY_FUNC) || !ty_is(got, TY_FUNC)) return false;
    const TyFunc *a = &want->as.func, *b = &got->as.func;
    const Ty *self = receiver(r);
    if (a->param_count != b->param_count || a->async != b->async || !match_thrown(v, a->thrown, b->thrown, r)) return false;
    for (uint32_t i = 0; i < a->param_count; i++) {
        const TyParam *x = &a->params[i], *y = &b->params[i];
        if (x->own != y->own || x->variadic != y->variadic || x->autoclosure != y->autoclosure) return false;
        if (!match_self(x->type, y->type, self)) return false;
    }
    if (match_self(a->result, b->result, self)) return true;
    if (!self) return false;
    const Ty *made = ty_wrapped(v->cx, b->result);
    if (!made) made = b->result;
    return makes_subclass(r) && (made != b->result) == (ty_wrapped(v->cx, a->result) != NULL) &&
           (made == self || (self->kind == TY_SELF && made == self->as.inner));
}

/* ---- Scopes ---- */

static bool is_error(Verifier *v, const Ty *t) {
    return ty_is(t, TY_EXIST) && t->as.exist.proto_count == 1 && dcl_is_known(v->cx, t->as.exist.protos[0], DCL_K_ERROR);
}

static const char other_variables[] = "the patterns of a clause bind different variables";

static bool add_local(Verifier *v, const Dcl *d, const Ty *type, bool late, bool is_param, TyOwn own) {
    if (!d) return bad(v, "a variable has no declaration");
    void **slot = tt_map_at(&v->locals, d);
    Local *l = *slot;
    bool follows = v->clause.now > v->clause.first;
    if (l && l->live && l->body == v->body) {
        if (!follows || l->pattern < v->clause.first || l->pattern == v->clause.now) return bad(v, "a variable is declared twice");
        l->pattern = v->clause.now;
        v->clause.bound++;
        return same(v, l->type, type, other_variables);
    }
    if (follows) return bad(v, other_variables);
    if (!l) *slot = l = ONE_NEW(v->cx->arena, Local);
    *l = (Local){v->body, type, true, late, is_param, false, false, own, v->clause.now};
    *ONE_PUSH(v->cx->arena, &v->scope) = d;
    return true;
}

static void leave_scope(Verifier *v, uint32_t mark) {
    while (v->scope.count > mark) ((Local *)tt_map_get(&v->locals, v->scope.items[--v->scope.count]))->live = false;
}

static bool visible(Verifier *v, const Dcl *d, const Local **out) {
    const Local *l = tt_map_get(&v->locals, d);
    if ((!l || !l->live) && v->flow.in_local_default) l = tt_map_get(&v->future, d);
    if (!l || !l->live) return bad(v, "a variable is used where it is not declared");
    if (l->body != v->body && !l->is_computed) return bad(v, "a variable of the body around this one is not captured");
    if (out) *out = l;
    return true;
}

/* A local function or closure may capture a `let`/`var` declared later in the same enclosing body;
 * lowering enforces exact control-flow declaration order at each call/closure formation site. */
static bool visible_for_capture(Verifier *v, const Dcl *d, const Local **out) {
    const Local *l = tt_map_get(&v->locals, d);
    if (!l || !l->live) l = tt_map_get(&v->future, d);
    if (!l || !l->live) return bad(v, "a variable is used where it is not declared");
    if (l->body != v->body && !l->is_computed) return bad(v, "a variable of the body around this one is not captured");
    if (out) *out = l;
    return true;
}

static bool bind_hole(Verifier *v, uint32_t number, const Ty *type, bool lvalue, bool either) {
    if (!number) return bad(v, "a placeholder has no number");
    void **slot = tt_map_at(&v->holes, number_key(number));
    if (*slot) return bad(v, "a placeholder is bound twice");
    Hole *h = ONE_NEW(v->cx->arena, Hole);
    *h = (Hole){.type = type, .live = true, .lvalue = lvalue, .either = either};
    *slot = h;
    return true;
}

static void close_hole(Verifier *v, uint32_t number) { ((Hole *)tt_map_get(&v->holes, number_key(number)))->live = false; }

/* ---- Isolation and effects ---- */


/* `self` of the function around: the one variable whose actor a body with ISO_SELF runs on. */
static bool is_self(const TtExpr *e) {
    while (e && (e->kind == TT_E_LOAD || e->kind == TT_E_COPY)) e = e->kind == TT_E_LOAD ? e->as.load.place : e->as.unary;
    return e && e->kind == TT_E_VAR && e->as.ref.decl && e->as.ref.decl->kind == DCL_PARAM
        && e->as.ref.decl->sub == UINT32_MAX;
}

/* The object itself, behind everything that keeps it the same one. */
static const TtExpr *bare_actor(const TtExpr *e) {
    for (;;) {
        if (!e) return NULL;
        TtConvKind how = e->kind == TT_E_CONVERT ? e->as.convert.how : TT_C_NONE;
        if (e->kind == TT_E_LOAD) e = e->as.load.place;
        else if (e->kind == TT_E_COPY) e = e->as.unary;
        else if (how == TT_C_UPCAST || how == TT_C_WRAP || how == TT_C_ERASE || how == TT_C_LVALUE_REF) e = e->as.convert.expr;
        else return e;
    }
}

/* Two expressions that name one actor. It is evaluated once, so nothing but a name can stand there twice. */
static bool same_actor(const TtExpr *a, const TtExpr *b) {
    a = bare_actor(a);
    b = bare_actor(b);
    if (!a || !b || a->kind != b->kind) return false;
    if (a->kind == TT_E_VAR) return a->as.ref.decl == b->as.ref.decl;
    return a->kind == TT_E_CURRENT_ISO || (a->kind == TT_E_PLACEHOLDER && a->as.hole == b->as.hole);
}

/* The same, also behind the box or the LET that the hole stands for. */
static const TtExpr *actor_behind(const Verifier *v, const TtExpr *e) {
    e = bare_actor(e);
    while (e && e->kind == TT_E_PLACEHOLDER) {
        const Hole *h = tt_map_get(&v->holes, number_key(e->as.hole));
        if (!h || !h->value) break;
        e = bare_actor(h->value);
    }
    return e;
}

/* The body runs on this actor. */
static bool runs_on(const Verifier *v, const TtExpr *actor) {
    DclIso here = v->body->iso;
    const TtExpr *e = actor_behind(v, actor);
    if (!e || e->kind == TT_E_CURRENT_ISO || e->kind == TT_E_NIL) return e != NULL;
    if (here.kind == DCL_ISO_GLOBAL_ACTOR) return e->ty == here.actor;
    if (here.kind != DCL_ISO_SELF && here.kind != DCL_ISO_PARAM) return false;
    return e->kind == TT_E_VAR && e->as.ref.decl == tt_actor_inside(v->body);
}

/* Until an init is through and once a deinit runs, nobody else can see the fields. A closure in them may run later. */
static bool owns_self(const Verifier *v, const TtRef *r) {
    const Dcl *f = v->body->decl;
    return r->direct_storage && is_self(r->base) && f && (f->kind == DCL_INIT || f->kind == DCL_DEINIT);
}

/* Whether something isolated to `iso` lies on the other side of a border, seen from the body. `actor`: the one that
 * ISO_SELF or ISO_PARAM means. */
static bool crosses(Verifier *v, DclIso iso, const TtRef *r, const TtExpr *actor) {
    /* The language lets a body that cannot wait use some of what belongs to a global actor. */
    const bool lets = !v->body->type->as.func.async && r->decl;
    if (lets && iso.kind == DCL_ISO_GLOBAL_ACTOR && (v->body->older || dcl_isolation_only_warns(v->cx, r->decl))) return false;
    if (iso.kind == DCL_ISO_GLOBAL_ACTOR) return !tt_iso_same(iso, v->body->iso) && !owns_self(v, r);
    /* Whoever is in the module reads a constant of an actor where he is, as the checker has it. */
    if (iso.kind == DCL_ISO_SELF && r->decl && r->decl->kind == DCL_VAR && r->decl->flags & DCL_F_LET && r->decl->file != UINT32_MAX) return false;
    if (iso.kind == DCL_ISO_SELF) return !runs_on(v, actor) && !owns_self(v, r);
    return iso.kind == DCL_ISO_ERASED || (iso.kind == DCL_ISO_PARAM && !runs_on(v, actor));
}

/* An error of this type leaves the place; NULL: of a type that is not told. On its way it can become `any Error`. */
static bool way_out(Verifier *v, const Ty *thrown) {
    const Ty *to = v->flow.thrown;
    if (!v->flow.can_throw) return bad(v, "an error has no way out of here");
    return !to || !thrown || to == thrown || is_error(v, to) || bad(v, "the error has another type than the place around");
}

static bool effects(Verifier *v, bool can_throw, bool suspends) {
    if (can_throw) CHECK(way_out(v, NULL));
    if (suspends && !v->body->type->as.func.async) return bad(v, "a body that is not async would have to wait");
    return true;
}

static bool check_value(Verifier *v, const TtExpr *e);
static bool check_expr(Verifier *v, const TtExpr *e);

static bool check_hop(Verifier *v, const TtHop *hop) {
    if (!hop->needed) return (hop->to.kind == DCL_ISO_NONE && !hop->actor) || bad(v, "a hop that is not needed has a target");
    CHECK(effects(v, false, true));
    if (hop->to.kind == DCL_ISO_GLOBAL_ACTOR) CHECK(good_type(v, hop->to.actor));
    else if (hop->to.kind == DCL_ISO_SELF || hop->to.kind == DCL_ISO_PARAM) {
        if (!hop->actor) return bad(v, "a hop to an actor has no actor");
    } else if (hop->to.kind == DCL_ISO_NONE) {
        if (hop->actor) return bad(v, "a hop to no actor has an actor");
    } else if (hop->to.kind != DCL_ISO_ERASED) return bad(v, "a hop leads nowhere");
    return !hop->actor || check_value(v, hop->actor);
}

/* Whether `hop` goes where `iso` and `actor` say. */
static bool check_goal(Verifier *v, const TtHop *hop, DclIso iso, const TtExpr *actor) {
    if (!tt_iso_same(iso, hop->to)) return bad(v, "the hop does not lead to the isolation of what it is for");
    if (iso.kind != DCL_ISO_SELF && iso.kind != DCL_ISO_PARAM) return true;
    return same_actor(hop->actor, actor) || bad(v, "the hop leads to another actor");
}

static const Ty *type_of_ref(Verifier *v, const TtRef *r);

/* A getter that throws or waits: the LOAD has to say so. */
static bool check_getter(Verifier *v, const TtRef *r, const Dcl *getter, const TtLoad *load) {
    if (getter->flags & DCL_F_ASYNC && !(load && load->is_async)) return bad(v, "a getter waits and no LOAD says so");
    if (!(getter->flags & DCL_F_THROWS)) return true;
    if (!load || !load->can_throw) return bad(v, "a getter throws and no LOAD says so");
    TtRef ref = *r;
    ref.decl = getter;
    const Ty *t = type_of_ref(v, &ref);
    CHECK(t);
    return way_out(v, ty_is(t, TY_FUNC) ? t->as.func.thrown : NULL);
}

/* Storage may lie behind a border, or have a getter that throws or waits, only as the outermost part of what a LOAD
 * reads, and the LOAD has to say so. */
static bool check_border(Verifier *v, const TtRef *r, const TtLoad *load) {
    DclIso iso = dcl_isolation(v->cx, r->decl);
    if (iso.kind == DCL_ISO_UNKNOWN) return not_known_of(v, r->decl, "the isolation of the storage");
    const bool anywhere = (r->decl->flags & DCL_F_LET) && dcl_is_script_variable(v->cx, r->decl);  /* see needs_hop */
    if (!anywhere && crosses(v, iso, r, r->base)) {
        if (load && load->hop.needed) CHECK(check_goal(v, &load->hop, iso, r->base));
        else if (!dcl_is_shared_memory(v->cx, r->decl)) return bad(v, "storage of another actor is reached without a hop");
    }
    if (r->direct_storage) return true;
    const Dcl *getter = dcl_accessor(v->cx, r->decl, DCL_GET);
    return !getter || check_getter(v, r, getter, load);
}

/* ---- References ---- */

static bool is_member(Verifier *v, const Dcl *d) { return dcl_nominal(v->cx, d) != NULL; }

static const Dcl *container(const Dcl *d) {
    const Dcl *c = d->kind == DCL_ACCESSOR && d->parent ? d->parent->parent : d->parent;
    return c;
}

static bool wants_metatype(const Dcl *d) { return d->flags & DCL_F_STATIC || d->kind == DCL_CASE; }

static bool below(Verifier *v, const Ty *t, const Ty *super) {
    for (; t && ty_known(t); t = t->kind == TY_SELF ? t->as.inner : ty_superclass(v->cx, t, v->sig))
        if (t == super) return true;
    return false;
}


/* The base has the type of `self` where the member is declared. A subclass may stay as it is if the member speaks of
 * dynamic Self, since the result then has that type. */
static bool check_base_type(Verifier *v, const TtRef *r) {
    const Dcl *d = r->decl;
    const Ty *self = dcl_self_type(v->cx, container(d));
    if (!ty_known(self)) return not_known(v, "the type of self");
    self = ty_subst(v->cx, self, r->subs, v->sig);
    if (!ty_known(self)) return not_known(v, "the type of self after substitution");
    bool meta = wants_metatype(d) || (d->kind == DCL_INIT && r->allocating) ||
                (is_metatype(r->base->ty) && dl_is_root_class_object_method(v->cx, receiver(r), d));
    if (meta != is_metatype(r->base->ty) && !(meta && r->base->ty->kind == TY_EXIST_META))
        return bad(v, meta ? "the base is no metatype" : "the base is a metatype");
    const Ty *have = meta ? receiver(r) : r->base->ty;
    if (have == self || is_dynamic_any_object(v, r)) return true;
    const Ty *type = dcl_type(v->cx, d);
    if (type && (type->flags & TY_HAS_SELF || makes_subclass(r)) && below(v, have, self)) return true;
    return bad(v, "the base has another type than self of the member");
}

/* Functions: a place if they mutate self, else a value. Storage: the place rules decide. */
static bool check_base(Verifier *v, const TtRef *r) {
    const Dcl *d = r->decl;
    if (!is_member(v, d)) return !r->base || bad(v, "something outside of types has a base");
    if (!r->base) {
        bool free = d->kind == DCL_CASE || d->kind == DCL_INIT || (d->kind == DCL_VAR && d->flags & DCL_F_STATIC);
        return free || bad(v, "a member has no base");
    }
    CHECK(check_expr(v, r->base));
    CHECK(check_base_type(v, r));
    bool is_func = d->kind == DCL_FUNC || d->kind == DCL_INIT || d->kind == DCL_ACCESSOR || d->kind == DCL_CASE;
    /* What a protocol gives a class can put another instance in the place. */
    bool changes = is_func && d->flags & DCL_F_MUTATING;
    if ((d->kind == DCL_VAR || d->kind == DCL_SUBSCRIPT) && r->base->lvalue && ty_is_class(v->cx, r->base->ty, v->sig)) {
        DclStorage st;
        if (!dcl_storage(v->cx, d, &st)) return not_known_of(v, d, "the mutability of a property");
        changes = st.get_mutating || (st.settable && !st.set_nonmutating);
    }
    if (is_metatype(r->base->ty) || (!changes && ty_is_class(v->cx, r->base->ty, v->sig)))
        return !r->base->lvalue || bad(v, "the base is a reference and is not loaded");
    if (d->kind == DCL_INIT && !r->allocating) return r->base->lvalue || bad(v, "an init has no place to fill");
    if (!is_func) return true;
    if (d->flags & DCL_F_MUTATING) return r->base->lvalue || bad(v, "a mutating member has no place as base");
    return !r->base->lvalue || bad(v, "the base is a place and is not loaded");
}

static bool check_subs(Verifier *v, const Dcl *d, const Substs *subs) {
    const GenSig *sig = NULL;
    if (!dcl_sig(v->cx, d, &sig)) return not_known_of(v, d, "the generic signature of a declaration");
    if (!sig) return !subs || bad(v, "substitutions for something that is not generic");
    if (!subs) return bad(v, "a generic declaration has no substitutions");
    if (subs->sig != sig) return bad(v, "the substitutions belong to another signature");
    for (uint32_t i = 0; i < sig->param_count; i++) CHECK(good_type(v, subs->types[i]));
    for (uint32_t i = 0; i < sig->conf_count; i++)
        if (!subs->confs[i]) return bad(v, "a conformance is missing");
    return true;
}

/* A function that captures can only be used where all it captures can be reached: not in the members of a type beside it. */
static bool check_local_func(Verifier *v, const Dcl *d) {
    const TtBody *f = tt_map_get(&v->near, d);
    if (!f && d->kind == DCL_FUNC && dcl_is_in_code(d) && dcl_local_body(d)) {
        const TtBody *in = v->body;
        while (in->outer) in = in->outer;
        const Dcl *member = in->decl ? in->decl : in->value_of;
        const bool beside = member && dcl_is_local(member) && !dcl_is_in_code(member);
        if (!beside) return bad(v, "a local function is used outside of its block");
        return !dcl_local_body(d)->capture_count || refuse(v, ONE_WHY_SOURCE, "a member of a local type cannot use a function that captures local state");
    }
    if (!f) return !(d->kind == DCL_FUNC && dcl_is_in_code(d)) || bad(v, "a local function is used outside of its block");
    for (uint32_t i = 0; i < f->capture_count; i++)
        if (f->captures[i].var) CHECK(visible_for_capture(v, f->captures[i].var, NULL));
    return true;
}

static bool check_dispatch(Verifier *v, const TtRef *r) {
    const Dcl *d = r->decl, *owner = dcl_nominal(v->cx, d);
    bool in_protocol = container(d) && container(d)->kind == DCL_PROTOCOL;
    if (r->dispatch != TT_WITNESS && r->conf) return bad(v, "a conformance without witness dispatch");
    switch (r->dispatch) {
    case TT_DIRECT: return !in_protocol || bad(v, "a requirement has no code of its own to go to");
    case TT_WITNESS:
        if (!r->conf) return bad(v, "witness dispatch without a conformance");
        if (!in_protocol || r->conf->proto != owner) return bad(v, "the conformance is to another protocol");
        return !r->base || r->conf->type == receiver(r) || bad(v, "the conformance is that of another type");
    case TT_OBJC_SUPER:
        if (in_protocol) return owner->flags & DCL_F_OBJC || bad(v, "a message to super for a protocol that Objective-C does not know");
        /* fallthrough */
    case TT_CLASS: case TT_SUPER:
        return (owner && (owner->kind == DCL_CLASS || owner->kind == DCL_ACTOR)) || bad(v, "class dispatch outside of a class");
    case TT_OBJC:
        return d->flags & (DCL_F_OBJC | DCL_F_DYNAMIC) || dcl_foreign(v->cx, d) || bad(v, "Objective-C does not know this");
    case TT_VALUE: break;
    }
    return bad(v, "a declaration is no function value");
}

static bool check_ref(Verifier *v, const TtRef *r) {
    if (!r->decl) return bad(v, "a declaration is missing");
    if (r->subs || !is_dynamic_any_object(v, r)) CHECK(check_subs(v, r->decl, r->subs));
    CHECK(check_dispatch(v, r));
    CHECK(check_local_func(v, r->decl));
    return check_base(v, r);
}

/* The type of a declaration as this reference, on an object of type `on`, sees it; NULL after a refusal. */
static const Ty *type_of_ref_on(Verifier *v, const TtRef *r, const Ty *on) {
    const Ty *t = dcl_type(v->cx, r->decl);
    if (ty_known(t)) t = ty_subst(v->cx, t, r->subs, v->sig);
    if (ty_known(t)) return dcl_may_lack(v->cx, r->decl, on, v->sig) ? ty_optional(v->cx, t) : t;
    not_known_of(v, r->decl, "the type of a declaration");
    return NULL;
}

static const Ty *type_of_ref(Verifier *v, const TtRef *r) { return type_of_ref_on(v, r, receiver(r)); }

/* What a stored or computed variable holds: for weak and unowned ones the reference storage. */
static const Ty *storage_type(Verifier *v, const TtRef *r, DclStorage *s) {
    const Ty *t = type_of_ref(v, r);
    if (!t) return NULL;
    if (!dcl_storage(v->cx, r->decl, s)) {
        not_known(v, "the storage of a variable");
        return NULL;
    }
    return s->is_ref ? ty_ref(v->cx, s->ref, t) : t;
}

/* ---- Places ---- */

/* Can the variable change after it has its value? Then it is a place, and a closure shares its memory. */
static bool can_change(const Dcl *d, const Local *l) {
    return l->is_param ? l->own == TY_OWN_INOUT || (l->own == TY_OWN_CONSUMING && !(d->flags & DCL_F_LET)) : !(d->flags & DCL_F_LET);
}

/* Whoever uses a local variable with accessors calls them, and so has to reach what they capture. */
static bool check_local_accessors(Verifier *v, const TtRef *r, const TtLoad *load) {
    static const DclAcc all[] = {DCL_GET, DCL_SET, DCL_MODIFY, DCL_READ, DCL_WILL_SET, DCL_DID_SET,
                                 DCL_BORROW, DCL_MUTATE};
    DclStorage s;
    if (r->direct_storage || r->decl->kind != DCL_VAR || !dcl_storage(v->cx, r->decl, &s)) return true;
    for (size_t i = 0; i < sizeof all / sizeof *all; i++) {
        const Dcl *d = s.written & (1u << all[i]) ? dcl_accessor(v->cx, r->decl, all[i]) : NULL;
        if (d) CHECK(check_local_func(v, d));
    }
    const Dcl *getter = s.written & (1u << DCL_GET) ? dcl_accessor(v->cx, r->decl, DCL_GET) : NULL;
    return !getter || check_getter(v, r, getter, load);
}

static bool check_local_var(Verifier *v, const TtExpr *e, const TtLoad *load) {
    const Dcl *d = e->as.ref.decl;
    const Local *l = NULL;
    if (e->as.ref.base || e->as.ref.subs || e->as.ref.conf) return bad(v, "a local variable needs nothing but its name");
    CHECK(visible(v, d, &l));
    CHECK(check_local_accessors(v, &e->as.ref, load));
    CHECK(same(v, e->ty, l->type, "another type than that of the variable"));
    if (can_change(d, l)) return e->lvalue || bad(v, "a variable is read without a LOAD");
    if (!e->lvalue || l->late) return true;
    return bad(v, l->is_self ? "self is no place here" : l->is_param ? "a parameter is no place" : "a `let` is no place");
}

static bool is_local_var(const Verifier *v, const Dcl *d) {
    return d->kind == DCL_PARAM || tt_map_get(&v->locals, d) || dcl_is_in_code(d);
}

static bool check_var(Verifier *v, const TtExpr *e, const TtLoad *load) {
    const TtRef *r = &e->as.ref;
    if (!r->decl) return bad(v, "a declaration is missing");
    if (r->decl->kind != DCL_VAR && r->decl->kind != DCL_PARAM) return bad(v, "this is no variable");
    if (is_local_var(v, r->decl)) return check_local_var(v, e, load);
    if (is_member(v, r->decl) && !(r->decl->flags & DCL_F_STATIC)) return bad(v, "a property needs a MEMBER node");
    CHECK(check_ref(v, r));
    DclStorage s = {0};
    const Ty *t = storage_type(v, r, &s);
    CHECK(t);
    if (!match_self(t, e->ty, receiver(r))) return bad(v, "another type than that of the variable");
    if (!e->lvalue && !(load && load->hop.needed) && s.stored && s.settable) return bad(v, "a variable is read without a LOAD");
    return check_border(v, r, load);
}

/* A part of a value can only be written if the value is a place itself. A getter that mutates needs the place to read. */
static bool check_part(Verifier *v, const TtExpr *e, const TtRef *r, const DclStorage *s) {
    const TtExpr *base = r->base;
    if (!base || is_metatype(base->ty) || ty_is_class(v->cx, base->ty, v->sig)) return true;
    if (e->lvalue) return base->lvalue || s->set_nonmutating || bad(v, "a part of a value is no place");
    return !base->lvalue || s->get_mutating || bad(v, "part of a place is read without a LOAD");
}

static bool check_member(Verifier *v, const TtExpr *e, const TtLoad *load) {
    const TtRef *r = &e->as.ref;
    if (!r->decl || r->decl->kind != DCL_VAR || !is_member(v, r->decl)) return bad(v, "this is no property");
    CHECK(check_ref(v, r));
    if (!r->base) return bad(v, "a property has no base");
    DclStorage s = {0};
    const Ty *t = storage_type(v, r, &s);
    CHECK(t);
    if (!match_self(t, e->ty, receiver(r))) return bad(v, "another type than that of the property");
    if (r->direct_storage && !s.stored) return bad(v, "there is no memory to touch");
    CHECK(check_part(v, e, r, &s));
    return check_border(v, r, load);
}

static bool check_args(Verifier *v, const TtCall *c, const TyFunc *f);

static bool check_subscript(Verifier *v, const TtExpr *e, const TtLoad *load) {
    const TtCall *c = &e->as.call;
    if (!c->callee.decl || c->callee.decl->kind != DCL_SUBSCRIPT) return bad(v, "this is no subscript");
    if (c->can_throw || c->is_async || c->hop.needed || c->hop.actor) return bad(v, "effects belong to the LOAD");
    CHECK(check_ref(v, &c->callee));
    const Ty *t = type_of_ref(v, &c->callee);
    CHECK(t);
    CHECK(good_type(v, c->func_type));
    if (!match_func(v, t, c->func_type, &c->callee)) return bad(v, "another type than that of the subscript");
    CHECK(check_args(v, c, &c->func_type->as.func));
    CHECK(same(v, e->ty, c->func_type->as.func.result, "another type than the subscript gives"));
    DclStorage s = {0};
    if (!dcl_storage(v->cx, c->callee.decl, &s)) return not_known(v, "the storage of a subscript");
    CHECK(check_part(v, e, &c->callee, &s));
    return check_border(v, &c->callee, load);
}

static bool is_writable(Verifier *v, const TtExpr *e);

/* Setting a part of a value changes the value: its place must be writable too. Not so behind a reference. */
static bool writable_storage(Verifier *v, const TtRef *r) {
    DclStorage s = {0};
    if (!dcl_storage(v->cx, r->decl, &s)) return not_known(v, "the storage of a variable");
    const Dcl *f = v->body->decl;
    bool initializing = (r->direct_storage && f && (f->kind == DCL_INIT || f->kind == DCL_ACCESSOR)) ||
                        (!r->base && !s.init && (r->decl->flags & DCL_F_LET) &&
                         r->decl->parent && r->decl->parent->kind == DCL_MODULE &&
                         r->decl->file == v->cx->file &&
                         (!f || f->kind == DCL_MODULE || f == r->decl));
    if (!s.settable && !initializing) return bad(v, "this cannot be set");
    if (!r->base || s.set_nonmutating || is_metatype(r->base->ty) || ty_is_class(v->cx, r->base->ty, v->sig)) return true;
    return is_writable(v, r->base);
}

static bool is_writable(Verifier *v, const TtExpr *e) {
    switch (e->kind) {
    case TT_E_VAR: return is_local_var(v, e->as.ref.decl) || writable_storage(v, &e->as.ref);
    case TT_E_MEMBER: return writable_storage(v, &e->as.ref);
    case TT_E_SUBSCRIPT: return writable_storage(v, &e->as.call.callee);
    case TT_E_ELEM: return is_writable(v, e->as.elem.base);
    case TT_E_FORCE: case TT_E_OPT_BIND: return is_writable(v, e->as.unary);
    case TT_E_CONVERT: return is_writable(v, e->as.convert.expr);
    case TT_E_APPLY_KEYPATH:
        if (is_nominal(v, e->as.binary.rhs->ty, DCL_K_REFERENCE_WRITABLE_KEY_PATH)) return true;
        if (!is_nominal(v, e->as.binary.rhs->ty, DCL_K_WRITABLE_KEY_PATH)) return bad(v, "the key path cannot write");
        return e->as.binary.lhs->lvalue ? is_writable(v, e->as.binary.lhs) : bad(v, "a key path writes into a value");
    default: return true;       /* a PLACEHOLDER: checked where the hole is bound */
    }
}

static bool check_place(Verifier *v, const TtExpr *e) {
    CHECK(check_expr(v, e));
    return e->lvalue || bad(v, "a place is wanted here");
}

static bool check_target(Verifier *v, const TtExpr *e) {
    CHECK(check_place(v, e));
    return is_writable(v, e);
}

static bool check_value(Verifier *v, const TtExpr *e) {
    CHECK(check_expr(v, e));
    if (e->lvalue) return bad(v, "a place is read without a LOAD");
    return e->kind != TT_E_INOUT || bad(v, "INOUT stands only for an argument");
}

static bool value_of(Verifier *v, const TtExpr *e, const Ty *type, const char *text) {
    CHECK(check_value(v, e));
    return same(v, e->ty, type, text);
}

static bool check_bool(Verifier *v, const TtExpr *e) {
    CHECK(check_value(v, e));
    return is_nominal(v, e->ty, DCL_K_BOOL) || bad(v, "a condition is no Bool");
}

static bool check_load(Verifier *v, const TtExpr *e) {
    const TtLoad *l = &e->as.load;
    CHECK(effects(v, l->can_throw, l->is_async));
    CHECK(check_hop(v, &l->hop));
    v->load = l;
    CHECK(check_expr(v, l->place));
    if (!l->place->lvalue && !l->can_throw && !l->is_async && !l->hop.needed) return bad(v, "a value needs no LOAD");
    return same(v, e->ty, l->place->ty, "a LOAD changes the type");
}

/* ---- Calls ---- */

static bool is_sendable_erasure(OneCx *cx, const Ty *from, const Ty *to, bool nested, bool *dropped) {
    if (from == to) return true;
    if (!ty_known(from) || !ty_known(to) || from->kind != to->kind) return false;
    switch (from->kind) {
    case TY_EXIST: {
        if (!nested && cx->options->language_mode >= 6u) return false;
        if (from->as.exist.any_object != to->as.exist.any_object ||
            from->as.exist.superclass != to->as.exist.superclass ||
            from->as.exist.inverses != to->as.exist.inverses ||
            from->as.exist.req_count != to->as.exist.req_count) return false;
        for (uint32_t i = 0; i < from->as.exist.req_count; i++) {
            const GenReq *a = &from->as.exist.reqs[i], *b = &to->as.exist.reqs[i];
            if (a->kind != b->kind || a->subject != b->subject || a->proto != b->proto || a->type != b->type) return false;
        }
        for (uint32_t i = 0; i < to->as.exist.proto_count; i++) {
            bool found = false;
            for (uint32_t j = 0; j < from->as.exist.proto_count; j++)
                if (from->as.exist.protos[j] == to->as.exist.protos[i]) { found = true; break; }
            if (!found) return false;
        }
        for (uint32_t i = 0; i < from->as.exist.proto_count; i++) {
            bool found = false;
            for (uint32_t j = 0; j < to->as.exist.proto_count; j++)
                if (from->as.exist.protos[i] == to->as.exist.protos[j]) { found = true; break; }
            if (found) continue;
            if (!dcl_is_known(cx, from->as.exist.protos[i], DCL_K_SENDABLE)) return false;
            *dropped = true;
        }
        return true;
    }
    case TY_EXIST_META:
        return is_sendable_erasure(cx, from->as.inner, to->as.inner, true, dropped);
    case TY_NOMINAL:
        if (from->as.nominal.decl != to->as.nominal.decl ||
            from->as.nominal.arg_count != to->as.nominal.arg_count || !from->as.nominal.arg_count) return false;
        for (uint32_t i = 0; i < from->as.nominal.arg_count; i++)
            if (!is_sendable_erasure(cx, from->as.nominal.args[i], to->as.nominal.args[i], true, dropped)) return false;
        return true;
    case TY_TUPLE:
        if (from->as.tuple.count != to->as.tuple.count) return false;
        for (uint32_t i = 0; i < from->as.tuple.count; i++) {
            if (!sv_eq(from->as.tuple.elems[i].label, to->as.tuple.elems[i].label)) return false;
            if (!is_sendable_erasure(cx, from->as.tuple.elems[i].type, to->as.tuple.elems[i].type, true, dropped)) return false;
        }
        return true;
    default:
        return false;
    }
}

static bool is_preconcurrency_inout(OneCx *cx, const TtExpr *place, const Ty *want) {
    const Dcl *decl = NULL;
    if (place->kind == TT_E_VAR || place->kind == TT_E_MEMBER) decl = place->as.ref.decl;
    else if (place->kind == TT_E_SUBSCRIPT) decl = place->as.call.callee.decl;
    if (!decl || !dcl_predates_concurrency(cx, decl)) return false;
    bool dropped = false;
    return is_sendable_erasure(cx, place->ty, want, false, &dropped) && dropped;
}

static bool check_arg(Verifier *v, const TtExpr *e, const TyParam *p) {
    if (p->own == TY_OWN_INOUT) {
        CHECK(check_expr(v, e));
        if (e->kind != TT_E_INOUT) return bad(v, "an inout argument is no INOUT node");
        if (e->ty != p->type && !is_preconcurrency_inout(v->cx, e->as.unary, p->type))
            return same(v, e->ty, p->type, "an argument has another type than its parameter");
    } else {
        CHECK(check_value(v, e));
        CHECK(same(v, e->ty, p->type, "an argument has another type than its parameter"));
    }
    if (p->autoclosure && e->kind == TT_E_CLOSURE && !(e->as.closure && e->as.closure->autoclosure))
        return bad(v, "an autoclosure parameter gets another closure");
    return true;
}

static bool check_variadic(Verifier *v, const TtExpr *e, const TyParam *p) {
    CHECK(check_value(v, e));
    if (!p->variadic || e->kind != TT_E_ARRAY) return bad(v, "a variadic argument is an ARRAY for a variadic parameter");
    return (is_nominal(v, e->ty, DCL_K_ARRAY) && arg_of(e->ty, 0) == p->type)
        || bad(v, "a variadic argument has another element type");
}

/* The items of a pack stand for one parameter each: substitution has spread the pack in the function type. */
static bool check_args(Verifier *v, const TtCall *c, const TyFunc *f) {
    uint32_t next = 0;
    for (uint32_t i = 0; i < c->arg_count; i++) {
        const TtArg *a = &c->args[i];
        if (a->local_default && (a->kind != TT_ARG_VALUE || !c->callee.decl ||
            c->callee.decl->kind != DCL_FUNC || !dcl_is_in_code(c->callee.decl)))
            return bad(v, "a local default must supply a value to a local function");
        bool pack = a->kind == TT_ARG_PACK;
        uint32_t count = pack ? a->item_count : 1;
        if (count > f->param_count - next) return bad(v, "more arguments than parameters");
        const bool prev_local_default = v->flow.in_local_default;
        if (a->local_default) v->flow.in_local_default = true;
        for (uint32_t j = 0; j < count; j++, next++) {
            if (a->kind == TT_ARG_VARIADIC) CHECK(check_variadic(v, a->expr, &f->params[next]));
            else if (f->params[next].variadic) return bad(v, "a variadic parameter gets a single value");
            else CHECK(check_arg(v, pack ? a->items[j] : a->expr, &f->params[next]));
        }
        v->flow.in_local_default = prev_local_default;
    }
    if (next != f->param_count) return bad(v, "fewer arguments than parameters");
    if (!c->arg_count) return true;
    if (!c->order) return bad(v, "the order of evaluation is missing");
    uint8_t *seen = one_alloc(v->cx->arena, c->arg_count);
    for (uint32_t i = 0; i < c->arg_count; i++)
        if (c->order[i] >= c->arg_count || seen[c->order[i]]++) return bad(v, "the order does not name each argument once");
    return true;
}

/* Where a function value runs, as far as its type says so. */
static DclIso isolation_of_value(const TyFunc *f) {
    DclIso iso = {.kind = DCL_ISO_NONE};
    if (f->iso == TY_ISO_GLOBAL_ACTOR) return (DclIso){.kind = DCL_ISO_GLOBAL_ACTOR, .actor = f->global_actor};
    if (f->iso == TY_ISO_ERASED) iso.kind = DCL_ISO_ERASED;
    for (uint32_t i = 0; f->iso == TY_ISO_PARAM && i < f->param_count; i++)
        if (f->params[i].isolated) return (DclIso){.kind = DCL_ISO_PARAM, .param = i};
    return iso;
}

/* A function in the body of another one, on the actor of that. */
static bool keeps_actor(Verifier *v, const Dcl *d, DclIso iso) {
    if (!dcl_is_local_func(d) || (iso.kind != DCL_ISO_SELF && iso.kind != DCL_ISO_PARAM)) return false;
    const Ty *t = dcl_type(v->cx, d);
    return ty_is(t, TY_FUNC) && t->as.func.iso != TY_ISO_PARAM;
}

/* For a call of an optional `@objc` method value (`target?.method?(...)`), recover the underlying method declaration
 * in Swift 5 mode so pre-concurrency/foreign isolation rules match tq_checker_body's settle_hop(). */
static const Dcl *optional_method_decl(const Verifier *v, const TtCall *c) {
    if (c->callee.decl || v->cx->options->language_mode >= 6) return NULL;
    const TtExpr *e = c->value;
    bool chained = false;
    while (e) {
        if (e->kind == TT_E_OPT_BIND) { chained = true; e = e->as.unary; }
        else if (e->kind == TT_E_CONVERT && (e->as.convert.how == TT_C_IUO || e->as.convert.how == TT_C_FUNC))
            e = e->as.convert.expr;
        else if (e->kind == TT_E_LOAD) e = e->as.load.place;
        else if (e->kind == TT_E_OPEN || e->kind == TT_E_LET) e = e->as.open.body;
        else break;
    }
    if (!chained || !e || (e->kind != TT_E_FUNC && e->kind != TT_E_MEMBER)) return NULL;
    return e->as.ref.decl && e->as.ref.decl->kind == DCL_FUNC ? e->as.ref.decl : NULL;
}

static bool check_call_border(Verifier *v, const TtCall *c) {
    const Dcl *d = c->callee.decl;
    DclIso iso = d ? dcl_isolation(v->cx, d) : isolation_of_value(&c->func_type->as.func);
    if (iso.kind == DCL_ISO_UNKNOWN) return not_known_of(v, d, "the isolation of the callee");
    const TtExpr *actor = c->callee.base;
    if (keeps_actor(v, d, iso)) {
        const TtBody *around = v->body;
        while (around && around->decl != d->parent) around = around->outer;
        if (!around) return bad(v, "a local function is called outside of the function that it is in");
        const bool stays = tt_iso_same(iso, v->body->iso) && tt_isolated_param(v->body) == tt_isolated_param(around);
        return stays || d->flags & DCL_F_ASYNC || bad(v, "a local function of another actor is called without a hop");
    }
    if (iso.kind == DCL_ISO_PARAM) {
        bool given = iso.param < c->arg_count && c->args[iso.param].kind == TT_ARG_VALUE;
        if (!given) return bad(v, "the isolated parameter gets no value");
        actor = c->args[iso.param].expr;
    }
    TtRef checked = c->callee;
    if (!checked.decl) checked.decl = optional_method_decl(v, c);
    if (!crosses(v, iso, &checked, actor)) return true;
    /* An async callee goes to the actor that it gets by itself. */
    const bool goes = iso.kind == DCL_ISO_PARAM && c->func_type->as.func.async;
    if (!c->hop.needed) return iso.maybe || goes || bad(v, "a callee of another actor is called without a hop");
    return check_goal(v, &c->hop, iso, actor);
}

static bool check_callee(Verifier *v, const TtCall *c) {
    if (c->callee.dispatch == TT_VALUE) {
        if (c->callee.decl || !c->value) return bad(v, "a call of a value needs the value and no declaration");
        return value_of(v, c->value, c->func_type, "the function has another type than the call");
    }
    if (c->value) return bad(v, "a call has a declaration and a value");
    CHECK(check_ref(v, &c->callee));
    const Dcl *d = c->callee.decl;
    if (d->kind != DCL_FUNC && d->kind != DCL_INIT && d->kind != DCL_ACCESSOR && d->kind != DCL_CASE)
        return bad(v, "this cannot be called");
    const Ty *t = type_of_ref(v, &c->callee);
    CHECK(t);
    return match_func(v, t, c->func_type, &c->callee) || bad(v, "the call has another type than the declaration");
}

/* An error has to be told, except where the arguments or the conformance decide that there is none. */
static bool check_throws(Verifier *v, const TtCall *c) {
    const Ty *thrown = c->func_type->as.func.thrown;
    if (c->can_throw) return thrown ? way_out(v, thrown) : bad(v, "a call throws and its function does not");
    return !thrown || ty_is_never(v->cx, thrown) || may_rethrow(&c->callee)
        || bad(v, "a function that throws is called as if it did not");
}

/* self.init and super.init give nothing back: `self` is the memory they fill. */
static bool check_call_result(Verifier *v, const TtExpr *e) {
    const TtCall *c = &e->as.call;
    const Dcl *d = c->callee.decl;
    if (d && d->kind == DCL_INIT && !c->callee.allocating) {
        const Ty *value = d->flags & DCL_F_FAILABLE ? ty_wrapped(v->cx, e->ty) : e->ty;
        return ty_is_void(value) || bad(v, "a delegating init gives a value");
    }
    return same(v, e->ty, c->func_type->as.func.result, "another type than the function gives");
}

static bool check_call(Verifier *v, const TtExpr *e) {
    const TtCall *c = &e->as.call;
    CHECK(good_type(v, c->func_type));
    if (c->func_type->kind != TY_FUNC) return bad(v, "the type of the call is no function type");
    const TyFunc *f = &c->func_type->as.func;
    CHECK(check_callee(v, c));
    if (e->kind == TT_E_CASE && (!c->callee.decl || c->callee.decl->kind != DCL_CASE)) return bad(v, "this is no enum case");
    CHECK(check_throws(v, c));
    if (c->is_async != f->async) return bad(v, "call and function do not agree on async");
    CHECK(effects(v, false, c->is_async));
    CHECK(check_hop(v, &c->hop));
    CHECK(check_call_border(v, c));
    CHECK(check_args(v, c, f));
    return check_call_result(v, e);
}

/* One value, or the pieces of one that the compiler hands to the library: address, length and flags of a string. */
static bool takes_literal(const TyFunc *f) {
    for (uint32_t i = 0; f->param_count > 1 && i < f->param_count; i++)
        if (f->params[i].type->kind != TY_BUILTIN) return false;
    return f->param_count != 0;
}

/* The protocol of the conformance is the one for this kind of literal: the public one, or that of the library's own types,
 * whose init takes the Builtin value itself. */
static bool check_literal_conf(Verifier *v, const TtExpr *e, const Conf *conf) {
    static const DclKnown text[] = {DCL_K_BY_STRING, DCL_K_BY_CLUSTER, DCL_K_BY_SCALAR,
                                    DCL_K_BUILTIN_STRING, DCL_K_BUILTIN_CLUSTER, DCL_K_BUILTIN_SCALAR};
    DclKnown one = DCL_K_COUNT, builtin = DCL_K_COUNT;
    if (conf->type != e->ty) return bad(v, "the conformance is that of another type");
    switch (e->kind) {
    case TT_E_NIL: one = DCL_K_BY_NIL; break;
    case TT_E_INT: one = DCL_K_BY_INTEGER; builtin = DCL_K_BUILTIN_INTEGER; break;
    case TT_E_FLOAT: one = DCL_K_BY_FLOAT; builtin = DCL_K_BUILTIN_FLOAT; break;
    case TT_E_BOOL: one = DCL_K_BY_BOOL; builtin = DCL_K_BUILTIN_BOOL; break;
    case TT_E_ARRAY: one = DCL_K_BY_ARRAY; break;
    case TT_E_DICT: one = DCL_K_BY_DICTIONARY; break;
    default:
        for (uint32_t i = 0; i < sizeof text / sizeof *text; i++)
            if (dcl_is_known(v->cx, conf->proto, text[i])) return true;
        break;
    }
    if (one != DCL_K_COUNT && dcl_is_known(v->cx, conf->proto, one)) return true;
    return (builtin != DCL_K_COUNT && dcl_is_known(v->cx, conf->proto, builtin)) || bad(v, "the conformance is to another protocol");
}

/* The init behind a literal: takes `param` (its first one), gives `ty`. */
static bool check_literal_init(Verifier *v, const TtRef *init, const Ty *ty, const Ty **param) {
    if (!init->decl) return bad(v, "a literal has a conformance and no init");
    if (init->decl->kind != DCL_INIT || init->base) return bad(v, "a literal needs an init without a base");
    CHECK(check_subs(v, init->decl, init->subs));
    const Ty *t = type_of_ref(v, init);
    CHECK(t);
    if (t->kind != TY_FUNC || !takes_literal(&t->as.func)) return bad(v, "the init of a literal takes one value");
    const bool inherited_self = ty_is_class(v->cx, ty, v->sig) && (init->decl->flags & DCL_F_CONVENIENCE) &&
                                below(v, ty, t->as.func.result);
    if (!match_self(t->as.func.result, ty, ty) && t->as.func.result != ty && !inherited_self)
        return bad(v, "the init gives another type");
    *param = t->as.func.params[0].type;
    return true;
}

static bool check_digits(Verifier *v, const TtExpr *e) {
    StrView s = e->as.lit.text;
    if (e->kind == TT_E_BOOL && !sv_eq_cstr(s, "true") && !sv_eq_cstr(s, "false")) return bad(v, "neither true nor false");
    if (e->kind != TT_E_INT && e->kind != TT_E_FLOAT) return true;
    if (!s.len || s.ptr[0] < '0' || s.ptr[0] > '9') return bad(v, "a number has no digits");
    for (uint32_t i = 0; i < s.len; i++)
        if (s.ptr[i] == '_') return bad(v, "a number is not cleaned of `_`");
    return true;
}

/* No protocol stands behind a regex: its init takes the text and the version of the format. */
static bool check_regex(Verifier *v, const TtExpr *e) {
    const TtRef *init = &e->as.lit.init;
    if (e->as.lit.conf) return bad(v, "there is no protocol for this literal");
    if (!is_nominal(v, e->ty, DCL_K_REGEX)) return bad(v, "the result is no Regex");
    if (!init->decl || init->decl->kind != DCL_INIT || init->base) return bad(v, "a literal needs an init without a base");
    CHECK(check_subs(v, init->decl, init->subs));
    const Ty *t = type_of_ref(v, init);
    CHECK(t);
    return (t->kind == TY_FUNC && t->as.func.result == e->ty) || bad(v, "the init gives another type");
}

static bool check_literal(Verifier *v, const TtExpr *e) {
    const Ty *param = NULL;
    if (e->kind == TT_E_REGEX) return check_regex(v, e);
    CHECK(check_digits(v, e));
    if (!e->as.lit.conf) {
        if (e->as.lit.init.decl) return bad(v, "a literal has an init and no conformance");
        if (e->kind == TT_E_NIL) return ty_wrapped(v->cx, e->ty) || bad(v, "nil without a conformance is no Optional");
        return e->ty->kind == TY_BUILTIN || bad(v, "a literal without a conformance is no Builtin value");
    }
    CHECK(check_literal_conf(v, e, e->as.lit.conf));
    CHECK(check_literal_init(v, &e->as.lit.init, e->ty, &param));
    if (e->kind == TT_E_NIL && !e->as.lit.raw) return true;
    CHECK(good_type(v, e->as.lit.raw));
    return same(v, e->as.lit.raw, param, "the init takes another type of value");
}

/* The type of an item. Dictionaries alternate between key and value, tuples in the init of a dictionary literal. */
static const Ty *item_type(const TtExpr *e, const Ty *param, uint32_t i) {
    if (e->kind == TT_E_ARRAY) return e->as.list.conf ? param : arg_of(e->ty, 0);
    if (!e->as.list.conf) return arg_of(e->ty, i & 1);
    return ty_is(param, TY_TUPLE) && param->as.tuple.count == 2 ? param->as.tuple.elems[i & 1].type : NULL;
}

static bool check_collection(Verifier *v, const TtExpr *e) {
    const Ty *param = NULL;
    if (e->as.list.conf) {
        CHECK(check_literal_conf(v, e, e->as.list.conf));
        CHECK(check_literal_init(v, &e->as.list.init, e->ty, &param));
    } else if (!is_nominal(v, e->ty, e->kind == TT_E_ARRAY ? DCL_K_ARRAY : DCL_K_DICTIONARY)) {
        return bad(v, "a collection of another type needs a conformance");
    }
    if (e->kind == TT_E_DICT && e->as.list.count & 1) return bad(v, "a key has no value");
    for (uint32_t i = 0; i < e->as.list.count; i++)
        CHECK(value_of(v, e->as.list.items[i], item_type(e, param, i), "an item has another type than the elements"));
    return true;
}

static bool check_tuple(Verifier *v, const TtExpr *e) {
    if (e->ty->kind != TY_TUPLE || e->ty->as.tuple.count != e->as.list.count) return bad(v, "another number of elements");
    if (e->as.list.conf || e->as.list.init.decl) return bad(v, "a tuple needs no conformance");
    for (uint32_t i = 0; i < e->as.list.count; i++)
        CHECK(value_of(v, e->as.list.items[i], e->ty->as.tuple.elems[i].type, "an element has another type"));
    return true;
}

/* ---- Conversions ---- */

static bool check_inner(Verifier *v, const TtExpr *inner, uint32_t hole, const Ty *from, const Ty *to) {
    if (!inner) return (from == to && !hole) || bad(v, "the conversion of the elements is missing");
    CHECK(bind_hole(v, hole, from, false, false));
    CHECK(value_of(v, inner, to, "the elements are converted to another type"));
    close_hole(v, hole);
    return true;
}

/* A checker's answer about a conversion: NO says that the tree is wrong. */
static bool answered(Verifier *v, TyAnswer a, const char *wrong) {
    if (a == TY_CANNOT_TELL) return not_known(v, "whether a type conforms");
    return a == TY_YES || bad(v, wrong);
}

/* What `any P<Int> & Base` asks for besides its protocols. */
static bool check_exist_needs(Verifier *v, const Ty *type, const Ty *exist, const char *wrong) {
    if (exist->as.exist.any_object && !ty_is_class(v->cx, type, v->sig)) return bad(v, wrong);
    if (exist->as.exist.superclass && !below(v, type, exist->as.exist.superclass)) return bad(v, wrong);
    for (uint32_t i = 0; i < exist->as.exist.req_count; i++) {
        const GenReq *req = &exist->as.exist.reqs[i];
        const Conf *conf = NULL;
        if (req->kind != GEN_SAME_TYPE || !ty_is(req->subject, TY_ASSOC) || !ty_is(req->subject->as.assoc.base, TY_PARAM))
            return not_known(v, "what an existential asks for");
        const Dcl *assoc = req->subject->as.assoc.assoc;
        CHECK(answered(v, ty_conforms(v->cx, type, assoc->parent, v->sig, &conf), wrong));
        const Ty *is = ty_witness_type(v->cx, conf, assoc, v->sig);
        if (!ty_known(is)) return not_known(v, "the associated type behind an existential");
        CHECK(same(v, is, req->type, "the existential wants another associated type"));
    }
    return true;
}

/* An existential in another one: the type inside is not known, only what the first one promises about it. */
static bool check_exist_to_exist(Verifier *v, const Ty *from, const Ty *to) {
    static const char wrong[] = "the existential does not promise what the other one asks for";
    if (from == to || from->kind != to->kind || (from->kind != TY_EXIST && from->kind != TY_EXIST_META))
        return bad(v, "both sides are existentials");
    if (from->kind == TY_EXIST_META) from = from->as.inner, to = to->as.inner;
    if (from->kind == TY_EXIST_META && to->kind == TY_EXIST &&
        !to->as.exist.any_object && !to->as.exist.proto_count && !to->as.exist.superclass) return true;
    if (from->kind != TY_EXIST || to->kind != TY_EXIST) return bad(v, "both sides are existentials");
    if (from->as.exist.inverses & ~to->as.exist.inverses) return bad(v, wrong);
    const Ty *inside = ty_opened(v->cx, UINT32_MAX, from);
    for (uint32_t i = 0; i < to->as.exist.proto_count; i++)
        CHECK(answered(v, ty_conforms(v->cx, inside, to->as.exist.protos[i], v->sig, NULL), wrong));
    return check_exist_needs(v, inside, to, wrong);
}

/* Two structs or enums that no conversion joins. Everything else is taken: the lowering of the types inside says more. */
static bool never_converts(Verifier *v, const Ty *from, const Ty *to) {
    if (!ty_is(from, TY_NOMINAL) || !ty_is(to, TY_NOMINAL) || from->as.nominal.decl == to->as.nominal.decl) return false;
    if (ty_wrapped(v->cx, to) || is_nominal(v, to, DCL_K_ANY_HASHABLE) || ty_is_class(v->cx, to, v->sig)) return false;
    if (is_nominal(v, from, DCL_K_DOUBLE) && is_nominal(v, to, DCL_K_CGFLOAT)) return false;
    if (is_nominal(v, from, DCL_K_CGFLOAT) && is_nominal(v, to, DCL_K_DOUBLE)) return false;
    return !is_pointer(v, to);
}

/* `pairs.map { k, v in .. }`: a function of several values stands for one of a single tuple of them, one of
 * none for one of `()`. */
static bool takes_apart(const TyFunc *from, const TyFunc *to) {
    if (to->param_count != 1 || from->param_count == 1 || !ty_is(to->params[0].type, TY_TUPLE)) return false;
    const TyParam *p = &to->params[0];
    return p->own != TY_OWN_INOUT && !p->variadic && !p->isolated && p->type->as.tuple.count == from->param_count;
}

static bool params_convert(Verifier *v, const TyFunc *from, const TyFunc *to) {
    bool apart = takes_apart(from, to);
    if (!apart && from->param_count != to->param_count) return false;
    for (uint32_t i = 0; i < from->param_count; i++) {
        const TyParam *p = &from->params[i], *q = &to->params[apart ? 0 : i];
        const Ty *given = apart ? q->type->as.tuple.elems[i].type : q->type;
        bool in_place = p->own == TY_OWN_INOUT;
        if (p->variadic != q->variadic || p->isolated != q->isolated || in_place != (q->own == TY_OWN_INOUT)) return false;
        if (in_place ? p->type != given : never_converts(v, given, p->type)) return false;
    }
    return true;
}

/* A function may do less than its new type says, never more. Isolation and representation may change. */
static bool check_func_conv(Verifier *v, const Ty *a, const Ty *b) {
    if (a->kind != TY_FUNC || b->kind != TY_FUNC || a == b) return bad(v, "both sides are functions");
    const TyFunc *from = &a->as.func, *to = &b->as.func;
    bool throws = !from->thrown || from->thrown == to->thrown || ty_is_never(v->cx, from->thrown)
        || (to->thrown && to->thrown->kind == TY_EXIST);
    bool fits = throws && (!from->async || to->async)
        && (from->escaping || from->rep == TY_REP_C || from->rep == TY_REP_THIN || !to->escaping)
        && params_convert(v, from, to) && !never_converts(v, from->result, to->result);
    return fits || bad(v, "a function cannot stand for one of this type");
}

static bool check_confs(Verifier *v, const TtExpr *e, const Ty *type, const Ty *exist) {
    if (e->as.convert.conf_count != exist->as.exist.proto_count) return bad(v, "one conformance per protocol is wanted");
    for (uint32_t i = 0; i < e->as.convert.conf_count; i++) {
        const Conf *c = e->as.convert.confs[i];
        if (!c || c->type != type || c->proto != exist->as.exist.protos[i]) return bad(v, "a conformance does not fit");
    }
    return check_exist_needs(v, type, exist, "the existential cannot hold this type");
}

static bool check_tuple_conv(Verifier *v, const TtExpr *e, const Ty *from) {
    if (!ty_is(from, TY_TUPLE) || e->ty->kind != TY_TUPLE || from->as.tuple.count != e->ty->as.tuple.count
        || e->as.convert.elem_count != from->as.tuple.count) return bad(v, "the tuples do not have the same elements");
    CHECK(bind_hole(v, e->as.convert.hole, from, false, false));
    for (uint32_t i = 0; i < e->as.convert.elem_count; i++)
        CHECK(value_of(v, e->as.convert.elems[i], e->ty->as.tuple.elems[i].type, "an element gets another type"));
    close_hole(v, e->as.convert.hole);
    return true;
}

static bool check_collection_conv(Verifier *v, const TtExpr *e, const Ty *from) {
    const Ty *to = e->ty;
    if (!ty_is(from, TY_NOMINAL) || !ty_is(to, TY_NOMINAL) || from->as.nominal.decl != to->as.nominal.decl)
        return bad(v, "the collections are not of one kind");
    bool dict = is_nominal(v, to, DCL_K_DICTIONARY);
    if (!dict && !is_nominal(v, to, DCL_K_ARRAY) && !is_nominal(v, to, DCL_K_SET)) return bad(v, "this is no collection");
    CHECK(check_inner(v, e->as.convert.inner, e->as.convert.hole, arg_of(from, 0), arg_of(to, 0)));
    if (!dict) return !e->as.convert.inner2 || bad(v, "only a dictionary has two element types");
    return check_inner(v, e->as.convert.inner2, e->as.convert.hole2, arg_of(from, 1), arg_of(to, 1));
}

static bool check_opaque_conv(Verifier *v, const Ty *opaque, const Ty *underlying) {
    if (opaque->kind != TY_OPAQUE) return opaque->flags & TY_HAS_OPAQUE || bad(v, "there is no opaque type");
    const DclBehind *all;
    uint32_t count;
    if (!dcl_opaque_choices(v->cx, opaque->as.opaque.owner, opaque->as.opaque.index, &all, &count) || !count)
        return not_known(v, "the type behind an opaque one");
    const Ty *t = NULL;
    for (uint32_t i = 0; i < count && t != underlying; i++) t = ty_subst(v->cx, all[i].type, opaque->as.opaque.subs, v->sig);
    return same(v, underlying, t, "this is not the type behind the opaque one");
}

/* The operand is checked already and is a value, or what `check_operand` lets through. */
static bool check_conv_types(Verifier *v, const TtExpr *e) {
    OneCx *cx = v->cx;
    const TtExpr *x = e->as.convert.expr;
    const Ty *a = x->ty, *b = e->ty;
    bool same_ref;
    switch (e->as.convert.how) {
    case TT_C_WRAP: return ty_wrapped(cx, b) == a || bad(v, "the Optional holds another type");
    case TT_C_MAP_OPTIONAL:
        if (!ty_wrapped(cx, a) || !ty_wrapped(cx, b) || !e->as.convert.inner) return bad(v, "both sides are Optionals");
        return check_inner(v, e->as.convert.inner, e->as.convert.hole, ty_wrapped(cx, a), ty_wrapped(cx, b));
    case TT_C_TUPLE: return check_tuple_conv(v, e, a);
    case TT_C_UPCAST:
        if (a->kind == TY_SELF && a->as.inner == b) return true;
        return (a != b && below(v, a->kind == TY_SELF ? a->as.inner : a, b)) || bad(v, "this is no superclass");
    case TT_C_ERASE:
        if (b->kind != TY_EXIST || a == b) return bad(v, "the result is no existential");
        if (b->as.exist.any_object && !ty_is_class(cx, a, v->sig)) return bad(v, "the existential holds objects only");
        return check_confs(v, e, a, b);
    case TT_C_EXIST_TO_EXIST: return check_exist_to_exist(v, a, b);
    case TT_C_ERASE_META:
        if (a->kind != TY_METATYPE || b->kind != TY_EXIST_META) return bad(v, "both sides are metatypes");
        return check_confs(v, e, a->as.inner, b->as.inner);
    case TT_C_UPCAST_META:
        return (a->kind == TY_METATYPE && b->kind == TY_METATYPE && a != b && below(v, a->as.inner, b->as.inner))
            || bad(v, "this is no metatype of a superclass");
    case TT_C_FUNC: return check_func_conv(v, a, b);
    case TT_C_COLLECTION: return check_collection_conv(v, e, a);
    case TT_C_HASHABLE:
        if (!is_nominal(v, b, DCL_K_ANY_HASHABLE) || e->as.convert.conf_count != 1) return bad(v, "one conformance is wanted");
        return (e->as.convert.confs[0] && e->as.convert.confs[0]->type == a
                && dcl_is_known(cx, e->as.convert.confs[0]->proto, DCL_K_HASHABLE)) || bad(v, "a conformance does not fit");
    case TT_C_BRIDGE_TO_OBJC:
        return (a != b && (ty_is_class(cx, b, v->sig) || b->kind == TY_EXIST)) || bad(v, "the result is no object");
    case TT_C_BRIDGE_FROM_OBJC:
        return (a != b && (ty_is_class(cx, a, v->sig) || a->kind == TY_EXIST || ty_wrapped(cx, a)))
            || bad(v, "the operand is no object");
    case TT_C_CF:
        return (a != b && ty_is_class(cx, a, v->sig) && ty_is_class(cx, b, v->sig)) || bad(v, "both sides are classes");
    case TT_C_INOUT_TO_PTR: return (x->kind == TT_E_INOUT && is_pointer(v, b)) || bad(v, "an INOUT becomes a pointer");
    case TT_C_ARRAY_TO_PTR: return (is_nominal(v, a, DCL_K_ARRAY) && is_pointer(v, b)) || bad(v, "an array becomes a pointer");
    case TT_C_STRING_TO_PTR:
        return (is_nominal(v, a, DCL_K_STRING) && is_pointer(v, b)) || bad(v, "a string becomes a pointer");
    case TT_C_PTR_TO_PTR: return (a != b && is_pointer(v, a) && is_pointer(v, b)) || bad(v, "both sides are pointers");
    case TT_C_DOUBLE_CGFLOAT:
        return (is_nominal(v, a, DCL_K_DOUBLE) && is_nominal(v, b, DCL_K_CGFLOAT))
            || (is_nominal(v, a, DCL_K_CGFLOAT) && is_nominal(v, b, DCL_K_DOUBLE)) || bad(v, "Double and CGFloat are wanted");
    case TT_C_TO_OPAQUE: return check_opaque_conv(v, b, a);
    case TT_C_FROM_OPAQUE: return check_opaque_conv(v, a, b);
    case TT_C_META_TO_OBJECT:
        return ((is_metatype(a) && b->kind == TY_EXIST && b->as.exist.any_object && !b->as.exist.proto_count) ||
                (ty_is(a, TY_METATYPE) && ty_is(a->as.inner, TY_EXIST) &&
                 a->as.inner->as.exist.proto_count == 1 && !a->as.inner->as.exist.superclass &&
                 ((a->as.inner->as.exist.protos[0]->flags & DCL_F_OBJC) ||
                  dcl_foreign(cx, a->as.inner->as.exist.protos[0]) != NULL) &&
                 b->kind == TY_NOMINAL && b->as.nominal.decl->parent &&
                 b->as.nominal.decl->parent->kind == DCL_MODULE &&
                 sv_eq_cstr(b->as.nominal.decl->parent->name, "ObjectiveC") &&
                 sv_eq_cstr(b->as.nominal.decl->name, "Protocol")))
            || bad(v, "a metatype becomes AnyObject or Protocol");
    case TT_C_IUO: return ty_wrapped(cx, a) == b || bad(v, "the Optional holds another type");
    case TT_C_LVALUE_REF:
        same_ref = (a->kind == TY_REF && a->as.ref.type == b) || (b->kind == TY_REF && b->as.ref.type == a);
        return same_ref || bad(v, "one side is the storage of the other");
    case TT_C_ERROR: return (a != b && (is_error(v, a) || is_error(v, b))) || bad(v, "one side is any Error");
    case TT_C_NONE: case TT_C_COUNT: break;
    }
    return bad(v, "this is no conversion");
}

static bool check_convert(Verifier *v, const TtExpr *e) {
    const TtExpr *x = e->as.convert.expr;
    TtConvKind how = e->as.convert.how;
    CHECK(check_expr(v, x));
    bool takes_inout = how == TT_C_INOUT_TO_PTR || how == TT_C_ARRAY_TO_PTR;
    if (x->kind == TT_E_INOUT && !takes_inout) return bad(v, "INOUT stands only for an argument");
    if (e->lvalue != x->lvalue && (e->lvalue || how != TT_C_IUO)) return bad(v, "a place is read without a LOAD");
    if (x->lvalue && !e->lvalue) return bad(v, "a place is read without a LOAD");
    if (e->lvalue && how != TT_C_IUO) return bad(v, "the result of a conversion is no place");
    return check_conv_types(v, e);
}

/* ---- Holes ---- */

static bool check_placeholder(Verifier *v, const TtExpr *e) {
    const Hole *h = tt_map_get(&v->holes, number_key(e->as.hole));
    if (!e->as.hole || !h || !h->live) return bad(v, "nothing around it provides this value");
    if (!h->either && e->lvalue != h->lvalue) return bad(v, "place and value are mixed up");
    return same(v, e->ty, h->type, "the value has another type");
}

/* What the placeholder of OPEN, LET and MAKE_ESCAPABLE stands for; NULL after a refusal. */
static const Ty *held_type(Verifier *v, const TtExpr *e) {
    const Ty *t = e->as.open.value->ty;
    uint32_t id = e->as.open.opened_id;
    if (e->kind != TT_E_OPEN && id) return bad(v, "only OPEN opens a type"), NULL;
    if (e->kind == TT_E_LET) return t;
    if (e->kind == TT_E_MAKE_ESCAPABLE) {
        if (t->kind != TY_FUNC) return bad(v, "a closure is wanted"), NULL;
        if (t->as.func.escaping) return t;
        TyFunc f = t->as.func;
        f.escaping = true;
        return ty_func(v->cx, &f);
    }
    if (t->kind != TY_EXIST && t->kind != TY_EXIST_META) return bad(v, "only an existential can be opened"), NULL;
    if (!id) return bad(v, "the opened type has no number"), NULL;
    if (tt_map_get(&v->opened, number_key(id))) return bad(v, "a type is opened twice"), NULL;
    if (t->kind == TY_EXIST) return ty_opened(v->cx, id, t);
    return ty_metatype(v->cx, ty_opened(v->cx, id, t->as.inner));
}

static bool check_open(Verifier *v, const TtExpr *e) {
    const TtExpr *value = e->as.open.value;
    CHECK(check_expr(v, value));
    if (value->kind == TT_E_INOUT) return bad(v, "INOUT stands only for an argument");
    if (value->lvalue && e->kind == TT_E_MAKE_ESCAPABLE) return bad(v, "a place is read without a LOAD");
    const Ty *held = held_type(v, e);
    CHECK(held);
    /* Known from here on, and live until the end of the node: `v` stands for live, `locals` for closed. */
    if (e->kind == TT_E_OPEN) *tt_map_at(&v->opened, number_key(e->as.open.opened_id)) = v;
    CHECK(bind_hole(v, e->as.open.hole, held, value->lvalue, false));
    ((Hole *)tt_map_get(&v->holes, number_key(e->as.open.hole)))->value = value;
    CHECK(value_of(v, e->as.open.body, e->ty, "the body gives another type"));
    close_hole(v, e->as.open.hole);
    if (e->kind == TT_E_OPEN) *tt_map_at(&v->opened, number_key(e->as.open.opened_id)) = &v->locals;
    return true;
}

/* ---- Key paths ---- */

/* What a key path can do up to a part. Behind `?` it reads and nothing else, whatever follows. */
typedef enum Access { READS = 0, WRITES_PLACE, WRITES_OBJECT } Access;

static bool check_kp_storage(Verifier *v, const TtKeyPathPart *p, const Ty *from, Access *access) {
    DclStorage s = {0};
    bool stored = p->kind == TT_KP_STORED;
    if (!dcl_storage(v->cx, p->ref.decl, &s)) return not_known(v, "the storage of a property");
    if (p->ref.direct_storage != stored) return bad(v, "exactly the parts that are stored touch the memory");
    if (stored && (!s.stored || s.is_ref)) return bad(v, "there is no memory to touch");
    if (!s.settable) *access = READS;
    else if (s.set_nonmutating || ty_is_class(v->cx, from, v->sig)) *access = WRITES_OBJECT;
    return true;
}

static bool check_kp_member(Verifier *v, const TtKeyPathPart *p, const Ty *from) {
    const TtRef *r = &p->ref;
    if (!r->decl || (r->decl->kind != DCL_VAR && r->decl->kind != DCL_SUBSCRIPT)) return bad(v, "a part is no property");
    if (r->base) return bad(v, "a part of a key path has a base");
    /* Behind a box the member belongs to ty_opened(0, box), which exists in this part only. */
    const bool in_box = ty_is(from, TY_EXIST);
    if (in_box) *tt_map_at(&v->opened, number_key(0)) = v;
    const bool subs_fit = check_subs(v, r->decl, r->subs);
    if (in_box) *tt_map_at(&v->opened, number_key(0)) = &v->locals;
    CHECK(subs_fit);
    const Ty *self = dcl_self_type(v->cx, container(r->decl)), *t = type_of_ref_on(v, r, from);
    CHECK(t);
    if (!ty_known(self)) return not_known(v, "the type of self");
    self = ty_subst(v->cx, self, r->subs, v->sig);
    if (r->decl->flags & DCL_F_STATIC) self = ty_metatype(v->cx, self);
    if (in_box && ty_is(self, TY_OPENED) && !self->as.opened.id) self = self->as.opened.exist;
    if (self != from && !below(v, from, self)) return bad(v, "a part belongs to another type than the one before gives");
    if (r->decl->kind == DCL_VAR) {
        if (p->arg_count) return bad(v, "a property takes no arguments");
        return match_self(t, p->type, from) || bad(v, "a part has another type than the property");
    }
    if (p->kind == TT_KP_STORED) return bad(v, "a subscript is not stored");
    if (t->kind != TY_FUNC || t->as.func.param_count != p->arg_count) return bad(v, "another number of arguments");
    for (uint32_t i = 0; i < p->arg_count; i++) {
        CHECK(check_arg(v, p->args[i].expr, &t->as.func.params[i]));
        if (!p->equatable || !p->hashable || !p->equatable[i] || !p->hashable[i])
            return bad(v, "an argument has no conformance to Equatable and Hashable");
    }
    return match_self(t->as.func.result, p->type, from) || bad(v, "a part has another type than the subscript");
}

static bool check_kp_part(Verifier *v, const TtKeyPathPart *p, const Ty *from, Access *access) {
    CHECK(good_type(v, p->type));
    if (p->kind == TT_KP_STORED || p->kind == TT_KP_COMPUTED)
        return check_kp_member(v, p, from) && check_kp_storage(v, p, from, access);
    if (p->ref.decl || p->arg_count) return bad(v, "only a member has a declaration");
    switch (p->kind) {
    case TT_KP_CHAIN: case TT_KP_FORCE: return ty_wrapped(v->cx, from) == p->type || bad(v, "a part takes no Optional");
    case TT_KP_WRAP: return ty_wrapped(v->cx, p->type) == from || bad(v, "a part gives no Optional");
    case TT_KP_TUPLE:
        return (ty_is(from, TY_TUPLE) && p->index < from->as.tuple.count && from->as.tuple.elems[p->index].type == p->type)
            || bad(v, "a part is no element of the tuple");
    default: return bad(v, "this is no part of a key path");
    }
}

static bool is_keypath(Verifier *v, const Ty *t) {
    return is_nominal(v, t, DCL_K_KEY_PATH) || is_nominal(v, t, DCL_K_WRITABLE_KEY_PATH)
        || is_nominal(v, t, DCL_K_REFERENCE_WRITABLE_KEY_PATH);
}

/* A literal can be made as `any KeyPath<S, Int> & Sendable`; the class alone does not say Sendable. */
static const Ty *made_keypath(Verifier *v, const Ty *t) {
    if (t->kind != TY_EXIST || !t->as.exist.superclass || t->as.exist.proto_count != 1 || t->as.exist.req_count) return t;
    return t->as.exist.protos[0] == dcl_known(v->cx, DCL_K_SENDABLE) ? t->as.exist.superclass : t;
}

static bool check_keypath(Verifier *v, const TtExpr *e) {
    const TtKeyPath *k = e->as.keypath;
    const Ty *made = made_keypath(v, e->ty);
    if (!k) return bad(v, "the key path is missing");
    CHECK(good_type(v, k->root) && good_type(v, k->value));
    if (!is_keypath(v, made) || arg_of(made, 0) != k->root || arg_of(made, 1) != k->value)
        return bad(v, "root and value are not those of the type");
    const Ty *t = k->root;
    Access can = WRITES_PLACE, wanted = is_nominal(v, made, DCL_K_REFERENCE_WRITABLE_KEY_PATH) ? WRITES_OBJECT
                                      : is_nominal(v, made, DCL_K_WRITABLE_KEY_PATH) ? WRITES_PLACE : READS;
    bool chain = false;
    for (uint32_t i = 0; i < k->part_count; i++) {
        CHECK(check_kp_part(v, &k->parts[i], t, &can));
        chain |= k->parts[i].kind == TT_KP_CHAIN;
        t = k->parts[i].type;
    }
    if (wanted > (chain ? READS : can)) return bad(v, "a part cannot be written");
    return same(v, t, k->value, "the last part gives another type than the key path");
}

static bool check_apply_keypath(Verifier *v, const TtExpr *e) {
    const TtExpr *base = e->as.binary.lhs, *path = e->as.binary.rhs;
    CHECK(check_expr(v, base) && check_value(v, path));
    if (base->kind == TT_E_INOUT) return bad(v, "INOUT stands only for an argument");
    if (base->lvalue && !e->lvalue) return bad(v, "part of a place is read without a LOAD");
    if (is_nominal(v, path->ty, DCL_K_ANY_KEY_PATH)) return true;
    if (!is_keypath(v, path->ty) && !is_nominal(v, path->ty, DCL_K_PARTIAL_KEY_PATH)) return bad(v, "this is no key path");
    CHECK(same(v, base->ty, arg_of(path->ty, 0), "the base is not the root of the key path"));
    return !is_keypath(v, path->ty) || same(v, e->ty, arg_of(path->ty, 1), "another type than the key path gives");
}

/* ---- Expressions ---- */

/* A method without a base takes self first, as `inout` if it changes it: (Self) -> (Args) -> Result. NULL after a refusal. */
static const Ty *behind_self(Verifier *v, const TtRef *r, const Ty *t) {
    static const char wrong[] = "a method without a base takes self first";
    const Ty *self = dcl_self_type(v->cx, container(r->decl));
    if (ty_known(self)) self = ty_subst(v->cx, self, r->subs, v->sig);
    if (!ty_known(self)) return not_known(v, "the type of self"), NULL;
    if (!ty_is(t, TY_FUNC) || t->as.func.param_count != 1) return bad(v, wrong), NULL;
    const TyParam *p = &t->as.func.params[0];
    bool in_place = r->decl->flags & DCL_F_MUTATING && !ty_is_class(v->cx, self, v->sig);
    if (!below(v, p->type, self) || (p->own == TY_OWN_INOUT) != in_place) return bad(v, wrong), NULL;
    return t->as.func.result;
}

/* A function as a value. */
static bool check_func_value(Verifier *v, const TtExpr *e) {
    const TtRef *r = &e->as.ref;
    const Dcl *d = r->decl;
    if (!d) return bad(v, "a declaration is missing");
    if (d->kind != DCL_FUNC && d->kind != DCL_INIT && d->kind != DCL_CASE) return bad(v, "this is no function");
    bool unbound = !r->base && d->kind == DCL_FUNC && is_member(v, d) && !(d->flags & DCL_F_STATIC);
    if (r->subs || !is_dynamic_any_object(v, r)) CHECK(check_subs(v, d, r->subs));
    CHECK(check_dispatch(v, r));
    CHECK(check_local_func(v, d));
    if (!unbound) CHECK(check_base(v, r));
    const Ty *t = type_of_ref(v, r), *got = e->ty;
    CHECK(t);
    if (unbound) CHECK(got = behind_self(v, r, got));
    return match_func(v, t, got, r) || bad(v, "another type than that of the function");
}

/* `#selector(Base.tap)` names a method without having an object. */
/* It names a method or accessor of Objective-C, and uses neither an object nor types. */
static bool check_selector(Verifier *v, const TtExpr *e) {
    const TtRef *r = &e->as.ref;
    if (!r->decl) return bad(v, "a declaration is missing");
    if (r->base || r->subs || r->conf || r->dispatch != TT_OBJC) return bad(v, "a selector needs nothing but the declaration");
    if (r->decl->kind != DCL_FUNC && r->decl->kind != DCL_INIT && r->decl->kind != DCL_ACCESSOR) return bad(v, "this has no selector");
    CHECK(check_dispatch(v, r));
    return is_nominal(v, e->ty, DCL_K_SELECTOR) || bad(v, "the result is no Selector");
}

static bool check_elem(Verifier *v, const TtExpr *e) {
    const TtExpr *base = e->as.elem.base;
    CHECK(check_expr(v, base));
    if (base->kind == TT_E_INOUT) return bad(v, "INOUT stands only for an argument");
    if (base->ty->kind != TY_TUPLE || e->as.elem.index >= base->ty->as.tuple.count) return bad(v, "there is no such element");
    if (base->lvalue != e->lvalue) return bad(v, "element and tuple are both places or both values");
    return same(v, e->ty, base->ty->as.tuple.elems[e->as.elem.index].type, "another type than that of the element");
}

/* The operand of OPT_BIND and FORCE is a place exactly if the node is one. */
static bool check_unwrap(Verifier *v, const TtExpr *e) {
    const TtExpr *x = e->as.unary;
    if (e->kind == TT_E_OPT_BIND && !v->flow.opt_scopes) return bad(v, "there is no OPT_SCOPE around it");
    CHECK(check_expr(v, x));
    if (x->kind == TT_E_INOUT) return bad(v, "INOUT stands only for an argument");
    if (x->lvalue != e->lvalue) return bad(v, "node and operand are both places or both values");
    const Ty *value = x->lvalue && x->ty->kind == TY_REF ? x->ty->as.ref.type : x->ty;
    return ty_wrapped(v->cx, value) == e->ty || bad(v, "the Optional holds another type");
}

/* `try?` and `try!`: errors end here. Nothing that a THROW statement could need is known, since none can be inside. */
static bool check_caught(Verifier *v, const TtExpr *e) {
    Flow before = v->flow;
    v->flow.can_throw = true;
    v->flow.thrown = NULL;
    bool ok = check_value(v, e->as.unary);
    v->flow = before;
    CHECK(ok);
    if (e->kind == TT_E_TRY_OPT && !ty_wrapped(v->cx, e->ty)) return bad(v, "the result is no Optional");
    return same(v, e->ty, e->as.unary->ty, "node and operand have different types");
}

static bool check_opt_scope(Verifier *v, const TtExpr *e) {
    v->flow.opt_scopes++;
    CHECK(value_of(v, e->as.unary, e->ty, "node and operand have different types"));
    v->flow.opt_scopes--;
    return ty_wrapped(v->cx, e->ty) || bad(v, "the result is no Optional");
}

static bool check_expansion(Verifier *v, const TtExpr *e) {
    if (e->ty->kind != TY_PACK_EXPANSION) return bad(v, "the result is no expansion");
    uint32_t around = v->flow.element;
    v->flow.expansions++;
    v->flow.element = 0;
    CHECK(check_value(v, e->as.unary));
    if (!match(e->ty->as.inner, e->as.unary->ty, &(Match){.element = &v->flow.element}))
        return bad(v, "the operand is no element of the expansion");
    v->flow.expansions--;
    v->flow.element = around;
    return true;
}

/* What one element of a pack is declared as: `each x` of a parameter, or of a tuple that holds nothing but an expansion. */
static const Ty *pattern_of(const Ty *t) {
    if (ty_is(t, TY_TUPLE) && t->as.tuple.count == 1) t = t->as.tuple.elems[0].type;
    return ty_is(t, TY_PACK_EXPANSION) ? t->as.inner : NULL;
}

static bool check_pack_each(Verifier *v, const TtExpr *e) {
    if (!v->flow.expansions) return bad(v, "there is no PACK_EXPAND around it");
    CHECK(check_expr(v, e->as.unary));
    if (!(e->ty->flags & TY_HAS_PACK_ELEMENT)) return bad(v, "the result is no element of a pack");
    const Ty *pattern = pattern_of(e->as.unary->ty);
    if (pattern && match(pattern, e->ty, &(Match){.element = &v->flow.element})) return true;
    return bad(v, "the operand is not the pack of this element");
}

static bool check_type_of(Verifier *v, const TtExpr *e) {
    CHECK(check_value(v, e->as.unary));
    if (!is_metatype(e->ty)) return bad(v, "the result is no metatype");
    const Ty *t = e->ty->as.inner, *x = e->as.unary->ty;
    if (e->ty == ty_metatype(v->cx, x) || (t->kind == TY_SELF && t->as.inner == x)) return true;
    return bad(v, "another metatype than that of the operand");
}

static bool check_unary(Verifier *v, const TtExpr *e) {
    const TtExpr *x = e->as.unary;
    switch (e->kind) {
    case TT_E_DISCARD:
        CHECK(check_value(v, x));
        return ty_is_void(e->ty) || bad(v, "the result is not ()");
    case TT_E_INOUT:
        CHECK(check_target(v, x));
        /* Builtins can address the reference storage itself. A writeback access instead passes its strong value. */
        if (x->ty->kind == TY_REF && e->ty == x->ty->as.ref.type) return true;
        return same(v, e->ty, x->ty, "node and operand have different types");
    case TT_E_OPT_SCOPE: return check_opt_scope(v, e);
    case TT_E_OPT_BIND: case TT_E_FORCE: return check_unwrap(v, e);
    case TT_E_TRY_OPT: case TT_E_TRY_FORCE: return check_caught(v, e);
    case TT_E_TYPE_OF: return check_type_of(v, e);
    case TT_E_PACK_EXPAND: return check_expansion(v, e);
    case TT_E_PACK_EACH: return check_pack_each(v, e);
    case TT_E_TYPE_VALUE:
        CHECK(check_value(v, x));
        if (!is_metatype(x->ty) || (!ty_is(x->ty->as.inner, TY_PARAM) && !ty_is(x->ty->as.inner, TY_INTEGER)))
            return bad(v, "the operand is no value parameter");
        return ty_decl(e->ty) == dcl_known(v->cx, DCL_K_INT) || bad(v, "the result is no Int");
    case TT_E_NEVER:
        CHECK(check_value(v, x));
        return ty_is_never(v->cx, x->ty) || bad(v, "the operand is not Never");
    case TT_E_CONSUME:          /* `consume x` ends the variable itself, so x may stand there as a place */
        CHECK(check_expr(v, x));
        if (x->kind == TT_E_INOUT) return bad(v, "INOUT stands only for an argument");
        break;
    default: CHECK(check_value(v, x)); break;
    }
    return same(v, e->ty, x->ty, "node and operand have different types");
}

static bool check_assign(Verifier *v, const TtExpr *e) {
    CHECK(check_value(v, e->as.binary.rhs));
    CHECK(check_target(v, e->as.binary.lhs));
    CHECK(same(v, e->as.binary.rhs->ty, e->as.binary.lhs->ty, "the value has another type than the place"));
    return ty_is_void(e->ty) || bad(v, "the result is not ()");
}

static bool check_cast(Verifier *v, const TtExpr *e) {
    const Ty *to = e->as.cast.to;
    CHECK(check_value(v, e->as.cast.expr));
    CHECK(good_type(v, to));
    if (e->kind == TT_E_IS) return is_nominal(v, e->ty, DCL_K_BOOL) || bad(v, "the result is no Bool");
    if (e->kind == TT_E_AS_FORCE) return same(v, e->ty, to, "another type than the cast gives");
    return ty_wrapped(v->cx, e->ty) == to || bad(v, "the result is not the Optional of the type");
}

static bool check_default_arg(Verifier *v, const TtExpr *e) {
    const Dcl *d = e->as.default_arg.func;
    const DclParam *params = NULL;
    uint32_t count = 0;
    if (!d) return bad(v, "a declaration is missing");
    CHECK(check_subs(v, d, e->as.default_arg.subs));
    if (!dcl_params(v->cx, d, &params, &count)) return not_known_of(v, d, "the parameters of a function");
    if (e->as.default_arg.param >= count) return bad(v, "there is no such parameter");
    const DclParam *p = &params[e->as.default_arg.param];
    if (p->def == DCL_DEF_NONE) return bad(v, "the parameter has no default");
    return same(v, e->ty, ty_subst(v->cx, p->type, e->as.default_arg.subs, v->sig), "another type than the parameter");
}

static bool check_builtin(Verifier *v, const TtExpr *e) {
    const Substs *subs = e->as.builtin.subs;
    if (!e->as.builtin.name.len) return bad(v, "the name is missing");
    for (uint32_t i = 0; subs && i < subs->sig->param_count; i++) CHECK(good_type(v, subs->types[i]));
    for (uint32_t i = 0; i < e->as.builtin.arg_count; i++) {
        const TtExpr *x = e->as.builtin.args[i];
        CHECK(check_expr(v, x));
        if (x->lvalue) return bad(v, "a place is read without a LOAD");
    }
    return true;
}

static bool check_current_iso(Verifier *v, const TtExpr *e) {
    const Ty *t = ty_wrapped(v->cx, e->ty);
    return (ty_is(t, TY_EXIST) && t->as.exist.proto_count == 1
            && dcl_is_known(v->cx, t->as.exist.protos[0], DCL_K_ACTOR)) || bad(v, "the result is not (any Actor)?");
}

static bool check_ternary(Verifier *v, const TtExpr *e) {
    CHECK(check_bool(v, e->as.ternary.cond));
    CHECK(value_of(v, e->as.ternary.yes, e->ty, "a branch has another type"));
    return value_of(v, e->as.ternary.no, e->ty, "a branch has another type");
}

static bool check_stmt(Verifier *v, const TtStmt *s);
static bool check_body(Verifier *v, const TtBody *b);

static bool check_stmt_expr(Verifier *v, const TtExpr *e) {
    const TtStmt *s = e->as.stmt;
    if (!s || (s->kind != TT_S_IF && s->kind != TT_S_SWITCH && s->kind != TT_S_DO)) return bad(v, "if, switch or do is wanted");
    const Ty *before = v->flow.yielded;
    v->flow.yielded = e->ty;
    CHECK(check_stmt(v, s));
    v->flow.yielded = before;
    return true;
}

static bool check_closure(Verifier *v, const TtExpr *e) {
    const TtBody *b = e->as.closure;
    if (!b) return bad(v, "the body is missing");
    if (b->decl) return bad(v, "a closure has no declaration");
    CHECK(same(v, e->ty, b->type, "node and body have different types"));
    return check_body(v, b);
}

/* Only these can be places. */
static bool may_be_place(const TtExpr *e) {
    switch (e->kind) {
    case TT_E_VAR: case TT_E_MEMBER: case TT_E_SUBSCRIPT: case TT_E_ELEM: case TT_E_PLACEHOLDER: case TT_E_OPT_BIND:
    case TT_E_FORCE: case TT_E_APPLY_KEYPATH: return true;
    default: return e->kind == TT_E_CONVERT && e->as.convert.how == TT_C_IUO;
    }
}

static bool check_kind(Verifier *v, const TtExpr *e, const TtLoad *load) {
    switch (e->kind) {
    case TT_E_VAR: return check_var(v, e, load);
    case TT_E_MEMBER: return check_member(v, e, load);
    case TT_E_SUBSCRIPT: return check_subscript(v, e, load);
    case TT_E_FUNC: return check_func_value(v, e);
    case TT_E_SELECTOR: return check_selector(v, e);
    case TT_E_TYPE: return is_metatype(e->ty) || bad(v, "the result is no metatype");
    case TT_E_CURRENT_ISO: return check_current_iso(v, e);
    case TT_E_IMAGE_HANDLE:
        return dcl_is_known(v->cx, ty_decl(e->ty), DCL_K_UNSAFE_RAW_POINTER) || bad(v, "the result is no UnsafeRawPointer");
    case TT_E_ASSIGN: return check_assign(v, e);
    case TT_E_APPLY_KEYPATH: return check_apply_keypath(v, e);
    case TT_E_TUPLE: return check_tuple(v, e);
    case TT_E_CALL: case TT_E_CASE: return check_call(v, e);
    case TT_E_AVAILABLE:
        return is_nominal(v, e->ty, DCL_K_BOOL) || bad(v, "the result is no Bool");
    default: break;
    }
    switch (tt_expr_shape(e->kind)) {
    case TT_SH_LIT: return check_literal(v, e);
    case TT_SH_LIST: return check_collection(v, e);
    case TT_SH_ELEM: return check_elem(v, e);
    case TT_SH_LOAD: return check_load(v, e);
    case TT_SH_UNARY: return check_unary(v, e);
    case TT_SH_TERNARY: return check_ternary(v, e);
    case TT_SH_STMT: return check_stmt_expr(v, e);
    case TT_SH_CLOSURE: return check_closure(v, e);
    case TT_SH_KEYPATH: return check_keypath(v, e);
    case TT_SH_CAST: return check_cast(v, e);
    case TT_SH_CONVERT: return check_convert(v, e);
    case TT_SH_OPEN: return check_open(v, e);
    case TT_SH_BUILTIN: return check_builtin(v, e);
    case TT_SH_HOLE: return check_placeholder(v, e);
    case TT_SH_DEFAULT_ARG: return check_default_arg(v, e);
    default: return bad(v, "this kind of node does not exist");
    }
}

/* Every expression comes through here once. After it, `e` is not NULL and has a type. */
static bool check_expr(Verifier *v, const TtExpr *e) {
    const TtLoad *load = v->load;
    v->load = NULL;
    if (!e) return bad(v, "an expression is missing");
    if (!tt_stack_left()) return too_deep(v);
    const char *node = v->node;
    SrcLoc loc = v->loc;
    OneCap cap = v->cap;
    v->node = tt_expr_name(e->kind);
    if (!v->node) v->node = "expression";
    if (e->loc.line) v->loc = e->loc;
    v->cap = tt_expr_cap(e->kind);
    CHECK(good_type(v, e->ty));
    if (e->lvalue && !may_be_place(e)) return bad(v, "this can be no place");
    CHECK(check_kind(v, e, load));
    v->node = node;
    v->loc = loc;
    v->cap = cap;
    return true;
}

/* ---- Patterns ---- */

/* The values that a case holds, as the parameters of its type. */
static bool check_case_pat(Verifier *v, const TtPat *p) {
    const Dcl *d = p->decl;
    if (!d || d->kind != DCL_CASE || dcl_nominal(v->cx, d) != ty_decl(p->ty)) return bad(v, "the case is that of another type");
    const Ty *t = dcl_type(v->cx, d);
    if (ty_known(t)) t = ty_subst(v->cx, t, ty_nominal_substs(v->cx, p->ty, v->sig), v->sig);
    if (!ty_known(t)) return not_known(v, "the values of an enum case");
    uint32_t count = t->kind == TY_FUNC ? t->as.func.param_count : 0;
    if (!p->sub_count) return true;             /* `case .a` does not look at them */
    if (p->sub_count == 1 && count > 1) {
        const Ty *all = p->subs[0] ? p->subs[0]->ty : NULL;
        if (!ty_is(all, TY_TUPLE) || all->as.tuple.count != count) return bad(v, "one pattern per value is wanted");
        for (uint32_t i = 0; i < count; i++)
            CHECK(same(v, all->as.tuple.elems[i].type, t->as.func.params[i].type, "a value has another type"));
        return true;
    }
    if (p->sub_count != count) return bad(v, "one pattern per value is wanted");
    for (uint32_t i = 0; i < count; i++) {
        if (!p->subs[i]) return bad(v, "a pattern is missing");
        CHECK(same(v, p->subs[i]->ty, t->as.func.params[i].type, "a value has another type"));
    }
    return true;
}

static bool check_var_pat(Verifier *v, const TtPat *p, bool late) {
    const Dcl *d = p->decl;
    if (!d || d->kind != DCL_VAR) return bad(v, "the variable is missing");
    if (p->sub_count) return bad(v, "a variable has no patterns inside");
    const Ty *declared = dcl_type(v->cx, d);
    if (!ty_known(declared)) return not_known_of(v, d, "the type of a variable");
    CHECK(same(v, p->ty, declared, "the variable has another type than the value"));
    DclStorage s = {0};
    if (!dcl_storage(v->cx, d, &s)) return not_known(v, "the storage of a variable");
    const bool in_global = !v->body || (!v->body->outer && !v->body->decl);     /* without a body: it has no value yet */
    if (!dcl_is_in_code(d) && dcl_module_of(d) && in_global) return true;
    return add_local(v, d, s.is_ref ? ty_ref(v->cx, s.ref, p->ty) : p->ty, late, false, TY_OWN_DEFAULT);
}

static bool check_pat_fields(Verifier *v, const TtPat *p, bool late) {
    switch (p->kind) {
    case TT_P_ANY: return !p->sub_count || bad(v, "nothing is looked at");
    case TT_P_VAR: return check_var_pat(v, p, late);
    case TT_P_TUPLE:
        if (p->ty->kind != TY_TUPLE || p->ty->as.tuple.count != p->sub_count) return bad(v, "another number of elements");
        for (uint32_t i = 0; i < p->sub_count; i++) {
            if (!p->subs[i]) return bad(v, "a pattern is missing");
            CHECK(same(v, p->subs[i]->ty, p->ty->as.tuple.elems[i].type, "an element has another type"));
        }
        return true;
    case TT_P_CASE: return check_case_pat(v, p);
    case TT_P_SOME:
        if (p->sub_count != 1 || !p->subs[0]) return bad(v, "one pattern for the value is wanted");
        return ty_wrapped(v->cx, p->ty) == p->subs[0]->ty || bad(v, "the Optional holds another type");
    case TT_P_BOOL: return (is_nominal(v, p->ty, DCL_K_BOOL) && !p->sub_count) || bad(v, "the value is no Bool");
    case TT_P_IS:
        CHECK(good_type(v, p->cast));
        if (p->sub_count > 1 || (p->sub_count && !p->subs[0])) return bad(v, "at most one pattern is wanted");
        return !p->sub_count || same(v, p->subs[0]->ty, p->cast, "the pattern looks at another type than the cast gives");
    case TT_P_EXPR: {
        Clause around = v->clause;
        if (p->sub_count) return bad(v, "a comparison has no patterns inside");
        v->clause = (Clause){0};
        CHECK(bind_hole(v, p->hole, p->ty, false, false));
        CHECK(check_bool(v, p->match));
        close_hole(v, p->hole);
        v->clause = around;
        return true;
    }
    }
    return bad(v, "this kind of pattern does not exist");
}

static bool check_pat(Verifier *v, const TtPat *p, bool late) {
    if (!p) return bad(v, "a pattern is missing");
    if (!tt_stack_left()) return too_deep(v);
    const char *node = v->node;
    v->node = tt_pat_name(p->kind) ? one_printf(v->cx->arena, "pattern %s", tt_pat_name(p->kind)) : "pattern";
    if (p->loc.line) v->loc = p->loc;
    CHECK(good_type(v, p->ty));
    CHECK(check_pat_fields(v, p, late));
    for (uint32_t i = 0; i < p->sub_count; i++) CHECK(check_pat(v, p->subs[i], late));
    v->node = node;
    return true;
}

/* `let`, `var` and the pattern of an initial value cannot fail. */
static bool always_matches(const TtPat *p) {
    if (!p) return true;
    if (p->kind != TT_P_ANY && p->kind != TT_P_VAR && p->kind != TT_P_TUPLE) return false;
    for (uint32_t i = 0; i < p->sub_count; i++)
        if (!always_matches(p->subs[i])) return false;
    return true;
}

/* ---- Statements ---- */

/* The functions of a block see each other, and statements before them may call them. */
static void set_near(Verifier *v, TtStmt *const *items, uint32_t count, bool near) {
    for (uint32_t i = 0; i < count; i++) {
        const TtStmt *s = items[i];
        if (s && s->kind == TT_S_FUNC && s->as.func && s->as.func->decl)
            *tt_map_at(&v->near, s->as.func->decl) = near ? s->as.func : NULL;
    }
}

static void note_future_pat(Verifier *v, const TtPat *p, bool late) {
    if (!p) return;
    if (p->kind == TT_P_VAR && p->decl && p->decl->kind == DCL_VAR && dcl_is_in_code(p->decl)) {
        DclStorage s = {0};
        if (dcl_storage(v->cx, p->decl, &s) && ty_known(p->ty)) {
            void **slot = tt_map_at(&v->future, p->decl);
            if (!*slot) *slot = ONE_NEW(v->cx->arena, Local);
            Local *l = *slot;
            if (!l->live) {
                *l = (Local){.body = v->body, .type = s.is_ref ? ty_ref(v->cx, s.ref, p->ty) : p->ty,
                             .live = true, .late = late, .own = TY_OWN_DEFAULT};
                *ONE_PUSH(v->cx->arena, &v->future_scope) = p->decl;
            }
        }
        return;
    }
    for (uint32_t i = 0; i < p->sub_count; i++) note_future_pat(v, p->subs[i], late);
}

static void leave_future(Verifier *v, uint32_t mark) {
    while (v->future_scope.count > mark) ((Local *)tt_map_get(&v->future, v->future_scope.items[--v->future_scope.count]))->live = false;
}

static bool check_stmts(Verifier *v, TtStmt *const *items, uint32_t count) {
    uint32_t mark = v->scope.count, fmark = v->future_scope.count;
    set_near(v, items, count, true);
    for (uint32_t i = 0; i < count; i++) {
        const TtStmt *s = items[i];
        if (s && (s->kind == TT_S_LET_VAR || s->kind == TT_S_ASYNC_LET))
            note_future_pat(v, s->as.let_var.pat, !s->as.let_var.init);
    }
    for (uint32_t i = 0; i < count; i++) CHECK(check_stmt(v, items[i]));
    set_near(v, items, count, false);
    leave_future(v, fmark);
    leave_scope(v, mark);
    return true;
}

/* What the conditions bind stays in scope; the caller leaves it. */
static bool check_conds(Verifier *v, const TtCond *conds, uint32_t count) {
    if (!count) return bad(v, "there is no condition");
    for (uint32_t i = 0; i < count; i++) {
        if (conds[i].kind == TT_COND_BOOL) {
            CHECK(check_bool(v, conds[i].expr));
            continue;
        }
        CHECK(check_value(v, conds[i].expr));
        CHECK(check_pat(v, conds[i].pat, false));
        CHECK(same(v, conds[i].pat->ty, conds[i].expr->ty, "pattern and value have different types"));
    }
    return true;
}

static void open_target(Verifier *v, const TtStmt *s) {
    *tt_map_at(&v->targets, s) = (void *)(uintptr_t)++v->depth;
}

static void close_target(Verifier *v, const TtStmt *s) {
    *tt_map_at(&v->targets, s) = NULL;
    v->depth--;
}

static bool check_jump(Verifier *v, const TtStmt *s) {
    const TtStmt *t = s->as.target;
    uintptr_t depth = t ? (uintptr_t)tt_map_get(&v->targets, t) : 0;
    if (!depth) return bad(v, "the target is no statement around it");
    if (depth <= v->flow.jump_floor) return bad(v, "the jump leaves a closure or a defer");
    bool loop = t->kind == TT_S_WHILE || t->kind == TT_S_REPEAT || t->kind == TT_S_FOR_IN;
    return s->kind == TT_S_BREAK || loop || bad(v, "the target is no loop");
}

static bool check_if(Verifier *v, const TtStmt *s) {
    uint32_t mark = v->scope.count;
    if (s->kind == TT_S_GUARD) {
        /* What the conditions bind is not there yet in the `else`. */
        if (s->as.if_.then_count) return bad(v, "a guard has no `then`");
        if (!s->as.if_.else_count) return bad(v, "a guard has to leave in its `else`");
        CHECK(check_stmts(v, s->as.if_.else_items, s->as.if_.else_count));
        return check_conds(v, s->as.if_.conds, s->as.if_.cond_count);
    }
    CHECK(check_conds(v, s->as.if_.conds, s->as.if_.cond_count));
    CHECK(check_stmts(v, s->as.if_.then_items, s->as.if_.then_count));
    leave_scope(v, mark);
    return check_stmts(v, s->as.if_.else_items, s->as.if_.else_count);
}

/* The condition of a `repeat` does not see the variables of the loop. */
static bool check_loop(Verifier *v, const TtStmt *s) {
    uint32_t mark = v->scope.count;
    CHECK(check_conds(v, s->as.loop.conds, s->as.loop.cond_count));
    if (s->kind == TT_S_REPEAT && v->scope.count != mark) return bad(v, "the condition binds variables");
    CHECK(check_stmts(v, s->as.loop.items, s->as.loop.count));
    leave_scope(v, mark);
    return true;
}

/* What happens to an element of type `got`. */
static bool check_round(Verifier *v, const TtStmt *s, const Ty *got) {
    CHECK(check_pat(v, s->as.for_in.pat, false));
    if (got != s->as.for_in.pat->ty) return bad(v, "the pattern looks at another type");
    if (s->as.for_in.where) CHECK(check_bool(v, s->as.for_in.where));
    return check_stmts(v, s->as.for_in.items, s->as.for_in.count);
}

static bool check_for_pack(Verifier *v, const TtStmt *s) {
    const TtExpr *all = s->as.for_in.make_iterator;
    if (s->as.for_in.next || s->as.for_in.hole || s->as.for_in.is_async) return bad(v, "an expansion has no iterator");
    CHECK(check_value(v, all));
    v->flow.pack_loops++;
    CHECK(check_round(v, s, all->as.unary->ty));
    v->flow.pack_loops--;
    return true;
}

static bool check_for(Verifier *v, const TtStmt *s) {
    uint32_t mark = v->scope.count;
    if (s->as.for_in.make_iterator && s->as.for_in.make_iterator->kind == TT_E_PACK_EXPAND) {
        CHECK(check_for_pack(v, s));
        leave_scope(v, mark);
        return true;
    }
    if (s->as.for_in.is_async) CHECK(effects(v, false, true));
    CHECK(check_value(v, s->as.for_in.make_iterator));
    const Ty *iterator = s->as.for_in.make_iterator->ty;
    CHECK(bind_hole(v, s->as.for_in.hole, iterator, !s->as.for_in.by_value, false));
    CHECK(check_value(v, s->as.for_in.next));
    close_hole(v, s->as.for_in.hole);
    CHECK(check_round(v, s, ty_wrapped(v->cx, s->as.for_in.next->ty)));
    leave_scope(v, mark);
    return true;
}

static bool check_clause(Verifier *v, const TtClause *c, const Ty *subject) {
    uint32_t mark = v->scope.count, first = v->patterns + 1;
    if (!c->pat_count && !c->is_default) return bad(v, "a clause has no pattern");
    for (uint32_t i = 0; i < c->pat_count; i++) {
        v->clause = (Clause){first, ++v->patterns, 0};
        CHECK(check_pat(v, c->pats[i], false));
        if (i && v->clause.bound != v->scope.count - mark) return bad(v, other_variables);
        v->clause = (Clause){0};
        CHECK(same(v, c->pats[i]->ty, subject, "a pattern looks at another type"));
        if (c->wheres && c->wheres[i]) CHECK(check_bool(v, c->wheres[i]));
    }
    CHECK(check_stmts(v, c->body, c->body_count));
    leave_scope(v, mark);
    return true;
}

static bool check_switch(Verifier *v, const TtStmt *s) {
    Flow before = v->flow;
    CHECK(check_value(v, s->as.switch_.subject));
    v->flow.in_switch = s;
    v->flow.clause_count = s->as.switch_.clause_count;
    for (uint32_t i = 0; i < s->as.switch_.clause_count; i++) {
        v->flow.clause = i;
        CHECK(check_clause(v, &s->as.switch_.clauses[i], s->as.switch_.subject->ty));
    }
    v->flow = before;
    return true;
}

static bool check_do(Verifier *v, const TtStmt *s) {
    Flow before = v->flow;
    const Ty *thrown = s->as.do_.thrown;
    if (thrown) CHECK(good_type(v, thrown));
    if (s->as.do_.catch_count) {
        v->flow.can_throw = thrown != NULL;
        v->flow.thrown = thrown;
    } else if (s->as.do_.exhaustive) {
        return bad(v, "without a `catch` nothing is caught");
    }
    CHECK(check_stmts(v, s->as.do_.items, s->as.do_.count));
    v->flow = before;
    if (!s->as.do_.catch_count) return true;
    if (!thrown) return bad(v, "the type of the error is missing");
    if (!s->as.do_.exhaustive) CHECK(way_out(v, thrown));
    v->flow.in_switch = NULL;
    for (uint32_t i = 0; i < s->as.do_.catch_count; i++) CHECK(check_clause(v, &s->as.do_.catches[i], thrown));
    v->flow = before;
    return true;
}

/* Runs on every way out of the scope, so it may leave it on none. */
static bool check_defer(Verifier *v, const TtStmt *s) {
    Flow before = v->flow;
    v->flow.can_throw = false;
    v->flow.yielded = NULL;
    v->flow.in_switch = NULL;
    v->flow.jump_floor = v->depth;
    v->flow.in_defer = true;
    CHECK(check_stmts(v, s->as.block.items, s->as.block.count));
    v->flow = before;
    return true;
}

static bool check_let(Verifier *v, const TtStmt *s) {
    const TtExpr *init = s->as.let_var.init;
    if (init) CHECK(check_value(v, init));
    CHECK(check_pat(v, s->as.let_var.pat, !init));
    if (!always_matches(s->as.let_var.pat)) return bad(v, "the pattern can fail");
    const Ty *type = init ? init->ty : NULL;
    if (s->kind == TT_S_ASYNC_LET) {
        if (!init || init->kind != TT_E_CLOSURE || !init->as.closure->autoclosure || !init->ty->as.func.async)
            return bad(v, "the value is no async autoclosure");
        CHECK(effects(v, false, true));
        type = init->ty->as.func.result;
    }
    return !type || same(v, s->as.let_var.pat->ty, type, "pattern and value have different types");
}

static bool is_coroutine(const Dcl *d) {
    return d && d->kind == DCL_ACCESSOR && (d->acc == DCL_MODIFY || d->acc == DCL_READ);
}

static bool check_return(Verifier *v, const TtStmt *s) {
    const Ty *result = v->body->type->as.func.result;
    const Dcl *d = v->body->decl;
    if (v->flow.in_defer) return bad(v, "a defer cannot return");
    if (s->as.expr) {
        if (d && d->kind == DCL_ACCESSOR && d->acc == DCL_MUTATE) {
            CHECK(check_target(v, s->as.expr));
            const Ty *got = s->as.expr->ty;
            if (got->kind == TY_REF) got = got->as.ref.type;
            return same(v, got, result, "another type than that of the storage");
        }
        return value_of(v, s->as.expr, result, "the value has another type than the function gives");
    }
    return ty_is_void(result) || (d && d->kind == DCL_INIT) || is_coroutine(d) || bad(v, "the value is missing");
}

static bool check_throw(Verifier *v, const TtStmt *s) {
    CHECK(check_value(v, s->as.expr));
    CHECK(effects(v, true, false));
    return !v->flow.thrown || same(v, s->as.expr->ty, v->flow.thrown, "the error has another type than the place around");
}

static bool check_yield(Verifier *v, const TtStmt *s) {
    const Dcl *d = v->body->decl;
    if (!is_coroutine(d)) return bad(v, "only _modify and _read yield");
    if (d->acc == DCL_MODIFY) CHECK(check_target(v, s->as.expr));
    else CHECK(check_value(v, s->as.expr));
    const Ty *t = dcl_type(v->cx, d->parent);
    if (!ty_known(t)) return not_known(v, "the type of the storage");
    if (d->parent->kind == DCL_SUBSCRIPT && t->kind == TY_FUNC) t = t->as.func.result;
    const Ty *got = s->as.expr->ty;
    if (d->acc == DCL_MODIFY && got->kind == TY_REF) got = got->as.ref.type;
    return same(v, got, t, "another type than that of the storage");
}

static bool check_discard(Verifier *v, const TtStmt *s) {
    const Dcl *d = v->body->decl;
    const Dcl *type = d ? dcl_nominal(v->cx, d) : NULL;
    if (!d || d->kind != DCL_FUNC || !(d->flags & DCL_F_CONSUMING) ||
        !type || (type->kind != DCL_STRUCT && type->kind != DCL_ENUM))
        return bad(v, "only a consuming method of a value type can discard self");
    return check_target(v, s->as.expr);
}

static bool check_local_body(Verifier *v, const TtBody *b) {
    if (!b || !b->decl) return bad(v, "the function is missing");
    const Dcl *d = b->decl;
    if (d->kind != DCL_ACCESSOR) return d->kind == DCL_FUNC ? check_body(v, b) : bad(v, "this is no function");
    /* An accessor of a local variable. Without storage no LET_VAR has declared it. */
    if (d->parent && !tt_map_get(&v->locals, d->parent)) {
        CHECK(add_local(v, d->parent, dcl_type(v->cx, d->parent), true, false, TY_OWN_DEFAULT));
        ((Local *)tt_map_get(&v->locals, d->parent))->is_computed = true;
    }
    return check_body(v, b);
}

static bool check_stmt_fields(Verifier *v, const TtStmt *s) {
    switch (s->kind) {
    case TT_S_EXPR: return check_value(v, s->as.expr);
    case TT_S_LET_VAR: case TT_S_ASYNC_LET: return check_let(v, s);
    case TT_S_FUNC: return check_local_body(v, s->as.func);
    case TT_S_TYPE: return (s->as.decl && (dcl_is_type(s->as.decl) || s->as.decl->kind == DCL_PROTOCOL)) || bad(v, "this is no type");
    case TT_S_RETURN: return check_return(v, s);
    case TT_S_THROW: return check_throw(v, s);
    case TT_S_BREAK: case TT_S_CONTINUE: return check_jump(v, s);
    case TT_S_FALLTHROUGH:
        if (!v->flow.in_switch) return bad(v, "there is no switch around it");
        return (s->as.fall == v->flow.clause + 1 && s->as.fall < v->flow.clause_count) || bad(v, "this is not the next clause");
    case TT_S_DEFER: return check_defer(v, s);
    case TT_S_BLOCK: return check_stmts(v, s->as.block.items, s->as.block.count);
    case TT_S_IF: case TT_S_GUARD: return check_if(v, s);
    case TT_S_WHILE: case TT_S_REPEAT: return check_loop(v, s);
    case TT_S_FOR_IN: return check_for(v, s);
    case TT_S_SWITCH: return check_switch(v, s);
    case TT_S_DO: return check_do(v, s);
    case TT_S_YIELD_VALUE:
        if (!v->flow.yielded) return bad(v, "there is no STMT expression around it");
        return value_of(v, s->as.expr, v->flow.yielded, "another type than the expression around it");
    case TT_S_YIELD: return check_yield(v, s);
    case TT_S_DISCARD: return check_discard(v, s);
    case TT_S_NONE: case TT_S_COUNT: break;
    }
    return bad(v, "this kind of statement does not exist");
}

static bool check_stmt(Verifier *v, const TtStmt *s) {
    if (!s) return bad(v, "a statement is missing");
    if (!tt_stack_left()) return too_deep(v);
    const char *node = v->node;
    SrcLoc loc = v->loc;
    OneCap cap = v->cap;
    v->node = tt_stmt_name(s->kind);
    if (!v->node) v->node = "statement";
    if (s->loc.line) v->loc = s->loc;
    v->cap = tt_stmt_cap(s->kind);
    open_target(v, s);
    CHECK(check_stmt_fields(v, s));
    close_target(v, s);
    v->node = node;
    v->loc = loc;
    v->cap = cap;
    return true;
}

/* ---- Bodies ---- */

typedef struct Shadow { const Dcl *decl; Local before; } Shadow;

/* What a captured value is held as: the reference storage for weak and unowned ones. */
static const Ty *held_as(Verifier *v, const TtCapture *c) {
    switch (c->kind) {
    case TT_CAP_WEAK: return ty_ref(v->cx, TY_REF_WEAK, c->type);
    case TT_CAP_UNOWNED: return ty_ref(v->cx, TY_REF_UNOWNED, c->type);
    case TT_CAP_UNMANAGED: return ty_ref(v->cx, TY_REF_UNMANAGED, c->type);
    default: return c->type;
    }
}

/* The dynamic type of self, for a body that needs nothing else of it. `var` may say whose type that is. */
static bool check_captured_metatype(Verifier *v, const TtCapture *c) {
    bool of_self = !c->var || (c->var->kind == DCL_PARAM && c->var->sub == UINT32_MAX
                               && c->type == ty_metatype(v->cx, dcl_type(v->cx, c->var)));
    return (is_metatype(c->type) && of_self && c->inner == c->var && !c->init)
        || bad(v, "a captured metatype is only the type of self");
}

static bool cannot_be_copied(const Verifier *v, const Ty *t) {
    const Dcl *copyable = dcl_known(v->cx, DCL_K_COPYABLE);
    const Conf *conf;
    return copyable && ty_conforms(v->cx, t, copyable, v->sig, &conf) == TY_NO;
}

/* A variable keeps its declaration inside. One that can change is shared, and so is a constant of which there can be only
 * one; everything else is copied. */
static bool check_captured_var(Verifier *v, const TtCapture *c) {
    const Local *l = NULL;
    bool shared = c->kind == TT_CAP_BOX || c->kind == TT_CAP_ADDRESS;
    CHECK(visible_for_capture(v, c->var, &l));
    const Ty *t = l->type->kind == TY_REF ? l->type->as.ref.type : l->type;
    CHECK(same(v, c->type, t, "a capture has another type than the variable"));
    const bool only_one = c->kind == TT_CAP_BOX && !can_change(c->var, l) && cannot_be_copied(v, t);
    if (can_change(c->var, l) != shared && !only_one)
        return bad(v, shared ? "a constant is captured as a variable" : "a variable that can change is captured as a value");
    if (!shared) return same(v, held_as(v, c), l->type, "the variable is another kind of reference");
    if (c->kind == TT_CAP_BOX) return l->own != TY_OWN_INOUT || bad(v, "an inout parameter has no box");
    return true;                                             /* whether it can outlive the variable: ir_escape.c */
}

/* Seen from the body around. */
static bool check_capture(Verifier *v, const TtCapture *c) {
    CHECK(good_type(v, c->type));
    if (c->kind == TT_CAP_METATYPE) return check_captured_metatype(v, c);
    if (!c->inner) return bad(v, "a capture has no variable inside");
    if (c->inner == c->var) return !c->init ? check_captured_var(v, c) : bad(v, "a variable that keeps its declaration has a new value");
    if (c->kind == TT_CAP_BOX || c->kind == TT_CAP_ADDRESS) return bad(v, "a shared variable keeps its declaration");
    if (!c->init) return bad(v, "a capture has no value");
    if (c->var) CHECK(visible(v, c->var, NULL));
    return value_of(v, c->init, c->type, "the captured value has another type");    /* the closure makes the reference weak */
}

/* A capture that says it is the actor is what `[self]` names. A hole was filled just before. */
static bool check_actor(Verifier *v, const TtBody *b, const TtCapture *c) {
    if (!c->is_actor) return true;
    if (!b->outer || tt_actor_capture(b) == UINT32_MAX || &b->captures[tt_actor_capture(b)] != c ||
        (c->kind != TT_CAP_VALUE && c->kind != TT_CAP_UNOWNED && c->kind != TT_CAP_UNMANAGED))
        return bad(v, "a capture is no actor that the body runs on");
    const TtExpr *from = c->init ? bare_actor(c->init) : NULL;
    if (from && from->kind == TT_E_PLACEHOLDER) return true;
    const Dcl *var = !c->init ? c->var : from && from->kind == TT_E_VAR ? from->as.ref.decl : NULL;
    return (var && b->iso.kind == DCL_ISO_SELF && sv_eq_cstr(var->name, "self")) || bad(v, "a capture is no `self` that the body runs on");
}

/* The variable as the body inside sees it. What it was outside is kept in `list`. */
static bool enter_capture(Verifier *v, const TtBody *b, const TtCapture *c, Shadow *list) {
    if (c->kind == TT_CAP_METATYPE) return true;
    const Local *outer = c->inner == c->var ? tt_map_get(&v->locals, c->var) : NULL;
    if (c->inner == c->var && (!outer || !outer->live)) outer = tt_map_get(&v->future, c->var);
    DclStorage s = {0};
    Local inside = {.body = b, .type = held_as(v, c), .live = true};
    if (outer) inside = *outer;
    if (!outer && !dcl_storage(v->cx, c->inner, &s)) return not_known(v, "the storage of a captured variable");
    if (!outer && inside.type != (s.is_ref ? ty_ref(v->cx, s.ref, c->type) : c->type))
        return bad(v, "the variable inside is another kind of reference");
    inside.late = false;
    inside.body = b;
    void **slot = tt_map_at(&v->locals, c->inner);
    if (!*slot) *slot = ONE_NEW(v->cx->arena, Local);
    Local *l = *slot;
    if (l->live && l->body == b) return bad(v, "a variable is captured twice");
    *list = (Shadow){c->inner, *l};
    *l = inside;
    return true;
}

static const Ty *variable_type(Verifier *v, const TyParam *p, const Ty *declared) {
    if (!p->variadic) return p->type;
    return is_nominal(v, declared, DCL_K_ARRAY) && arg_of(declared, 0) == p->type ? declared : NULL;
}

/* How a function has its self: in memory that it changes, in memory of its own, or as a value. An object and a type are
 * always values. */
static bool self_own(Verifier *v, const Dcl *f, const Ty *self, TyOwn *own) {
    *own = TY_OWN_DEFAULT;
    if (is_metatype(self) || ty_is_class(v->cx, self, v->sig)) return true;
    if (f->kind == DCL_INIT || f->flags & DCL_F_CONSUMING) *own = TY_OWN_CONSUMING;
    else if (f->flags & DCL_F_MUTATING) *own = TY_OWN_INOUT;
    if (f->kind != DCL_ACCESSOR || *own != TY_OWN_DEFAULT) return true;
    DclStorage s = {0};
    if (!f->parent || !dcl_storage(v->cx, f->parent, &s)) return not_known(v, "the storage behind an accessor");
    bool reads = f->acc == DCL_GET || f->acc == DCL_READ || f->acc == DCL_BORROW || f->acc == DCL_ADDRESS;
    if (reads ? s.get_mutating : !s.set_nonmutating) *own = TY_OWN_INOUT;
    return true;
}

static bool check_params(Verifier *v, const TtBody *b) {
    const TyFunc *f = &b->type->as.func;
    if (b->param_count != f->param_count + (b->has_self ? 1 : 0)) return bad(v, "another number of parameters");
    for (uint32_t i = 0; i < b->param_count; i++) {
        const Dcl *d = b->params[i];
        bool self = b->has_self && i + 1 == b->param_count;
        if (!d || d->kind != DCL_PARAM) return bad(v, "a parameter has no declaration");
        const Ty *t = dcl_type(v->cx, d);
        if (!ty_known(t)) return not_known_of(v, d, "the type of a parameter");
        CHECK(good_type(v, t));
        if (!self) CHECK(same(v, t, variable_type(v, &f->params[i], t), "a parameter has another type than the function says"));
        TyOwn own = self ? TY_OWN_DEFAULT : f->params[i].own;
        if (self && !b->decl) return bad(v, "a body without a declaration has a self");
        if (self) CHECK(self_own(v, b->decl, t, &own));
        CHECK(add_local(v, d, t, false, true, own));
        ((Local *)tt_map_get(&v->locals, d))->is_self = self;
    }
    return true;
}

static bool check_body_fields(Verifier *v, const TtBody *b) {
    if (b->refused) return bad(v, "a part could not be built");
    if (b->iso.kind == DCL_ISO_UNKNOWN) return not_known_of(v, b->decl, "the isolation of the body");
    if (b->iso.kind == DCL_ISO_PARAM && !tt_isolated_param(b)) return bad(v, "there is no such isolated parameter");
    if (b->iso.kind == DCL_ISO_GLOBAL_ACTOR) CHECK(good_type(v, b->iso.actor));
    CHECK(check_params(v, b));
    return check_stmts(v, b->stmts, b->stmt_count);
}

static bool check_body(Verifier *v, const TtBody *b) {
    const TtBody *outer = v->body;
    const GenSig *outer_sig = v->sig;
    Flow before = v->flow;
    uint32_t mark = v->scope.count;
    if (b->outer != outer) return bad(v, "the body stands in another one than it says");
    if (!outer && b->capture_count) return bad(v, "there is nothing around it to capture");
    Shadow *shadows = ONE_NEW_N(v->cx->arena, Shadow, b->capture_count + 1);
    v->sig = b->sig;
    CHECK(good_type(v, b->type));
    if (b->type->kind != TY_FUNC) return bad(v, "the type of a body is a function type");
    v->sig = outer_sig;
    for (uint32_t i = 0; i < b->capture_count; i++) CHECK(check_capture(v, &b->captures[i]) && check_actor(v, b, &b->captures[i]));
    for (uint32_t i = 0; i < b->capture_count; i++) CHECK(enter_capture(v, b, &b->captures[i], &shadows[i]));
    v->body = b;
    v->sig = b->sig;
    uint32_t expansions = v->flow.expansions, pack_loops = v->flow.pack_loops, element = v->flow.element;
    v->flow = (Flow){.can_throw = b->type->as.func.thrown != NULL, .thrown = b->type->as.func.thrown,
                     .jump_floor = v->depth, .expansions = expansions, .pack_loops = pack_loops, .element = element};
    /* Placeholders and opened types are local to a body. A local function
     * and its C callback view can share statements with the same numbers. */
    TtMap outer_holes = v->holes, outer_opened = v->opened;
    v->holes = v->opened = (TtMap){.arena = v->cx->arena};
    CHECK(check_body_fields(v, b));
    v->holes = outer_holes;
    v->opened = outer_opened;
    leave_scope(v, mark);
    for (uint32_t i = b->capture_count; i-- > 0;)
        if (shadows[i].decl) *(Local *)tt_map_get(&v->locals, shadows[i].decl) = shadows[i].before;
    v->body = outer;
    v->sig = outer_sig;
    v->flow = before;
    return true;
}

static Verifier new_verifier(OneCx *cx, TtBody *top, const char *node, OneCap cap) {
    TtMap map = {cx->arena, NULL, 0, 0};
    return (Verifier){.cx = cx, .top = top, .node = node, .loc = top ? top->loc : one_no_loc(), .cap = cap, .locals = map, .future = map,
                      .holes = map, .opened = map, .targets = map, .types = map, .near = map, .rounds = map};
}

bool tt_verify_body(OneCx *cx, TtBody *body) {
    Verifier v = new_verifier(cx, body, "body", ONE_CAP_BASE);
    if (!body) return bad(&v, "a body is missing");
    return !body->refused && check_body(&v, body);          /* what is refused has been reported */
}

/* The pattern binds exactly the variables of the global, in their order. */
static bool binds_vars(const TtPat *p, const TtGlobal *g, uint32_t *at) {
    if (p->kind == TT_P_VAR && (*at >= g->var_count || g->vars[(*at)++] != p->decl)) return false;
    for (uint32_t i = 0; i < p->sub_count; i++)
        if (!binds_vars(p->subs[i], g, at)) return false;
    return true;
}

static bool verify_global(OneCx *cx, const TtGlobal *g) {
    uint32_t bound = 0;
    if (g->init && !tt_verify_body(cx, g->init)) return false;
    Verifier v = new_verifier(cx, g->init, "global", ONE_CAP_GLOBALS);
    v.body = g->init;
    v.sig = g->init ? g->init->sig : NULL;
    if (!g->init && !g->top_level) return bad(&v, "the initial value is missing");
    if (!g->pat || !always_matches(g->pat)) return bad(&v, "a pattern that always matches is wanted");
    CHECK(check_pat(&v, g->pat, false));
    if (!binds_vars(g->pat, g, &bound) || bound != g->var_count) return bad(&v, "the pattern binds other variables");
    return !g->init || same(&v, g->pat->ty, g->init->type->as.func.result, "pattern and initial value have different types");
}

/* ---- Warnings promoted with -warnings-as-errors ---- */

typedef struct UnusedScan {
    OneCx *cx;
    TtMap used;
    ONE_VEC(const Dcl *) lets;
} UnusedScan;

static void record_let_pat(UnusedScan *u, const TtPat *p) {
    if (!p) return;
    if (p->kind == TT_P_VAR && p->decl) {
        const Dcl *d = p->decl;
        if ((d->flags & DCL_F_LET) && !(d->flags & DCL_F_IMPLICIT) && d->loc.line && d->name.len &&
            !sv_eq_cstr(d->name, "_") && d->name.ptr[0] != '$' && !ty_is_void(p->ty) &&
            !dcl_is_known(u->cx, ty_decl(p->ty), DCL_K_NEVER))
            *ONE_PUSH(u->cx->arena, &u->lets) = d;
        return;
    }
    for (uint32_t i = 0; i < p->sub_count; i++) record_let_pat(u, p->subs[i]);
}

static bool unused_stmt(void *ctx, const TtStmt *s) {
    UnusedScan *u = ctx;
    if (s->kind == TT_S_LET_VAR && s->as.let_var.init) record_let_pat(u, s->as.let_var.pat);
    return true;
}

static bool unused_expr(void *ctx, const TtExpr *e) {
    UnusedScan *u = ctx;
    if (e->kind == TT_E_VAR && e->as.ref.decl) *tt_map_at(&u->used, e->as.ref.decl) = (void *)1;
    return true;
}

static bool unused_body(void *ctx, const TtBody *b) {
    UnusedScan *u = ctx;
    for (uint32_t i = 0; i < b->capture_count; i++)
        if (b->captures[i].var) *tt_map_at(&u->used, b->captures[i].var) = (void *)1;
    return true;
}

static bool check_unused_lets(OneCx *cx, const TtBody *body) {
    if (!body || body->refused) return true;
    UnusedScan u = {.cx = cx, .used = {cx->arena, NULL, 0, 0}};
    const TtVisit v = {.ctx = &u, .expr = unused_expr, .stmt = unused_stmt, .body = unused_body};
    tt_walk_body(&v, body);
    bool ok = true;
    for (uint32_t i = 0; i < u.lets.count; i++) {
        const Dcl *d = u.lets.items[i];
        if (tt_map_get(&u.used, d)) continue;
        ok = one_refuse(cx, ONE_CHECK, ONE_WHY_SOURCE, ONE_CAP_BASE, d->loc,
                        "initialization of immutable value '%.*s' was never used; consider replacing with assignment to '_' or removing it [NoUsage]",
                        (int)d->name.len, d->name.ptr);
    }
    return ok;
}

bool tt_verify_file(OneCx *cx, TtFile *file) {
    bool ok = true;
    for (uint32_t i = 0; i < file->types.count; i++) {
        Verifier v = new_verifier(cx, NULL, "types", ONE_CAP_BASE);
        const Dcl *d = file->types.items[i];
        if (!d || (!dcl_is_type(d) && d->kind != DCL_PROTOCOL)) ok = bad(&v, "this is no type");
    }
    for (uint32_t i = 0; i < file->globals.count; i++) ok &= verify_global(cx, &file->globals.items[i]);
    if (file->main) ok &= tt_verify_body(cx, file->main);
    for (uint32_t i = 0; i < file->bodies.count; i++) ok &= tt_verify_body(cx, file->bodies.items[i]);
    if (ok && cx->options->warnings_as_errors && !cx->options->suppress_warnings) {
        if (file->main) ok &= check_unused_lets(cx, file->main);
        for (uint32_t i = 0; i < file->bodies.count; i++) ok &= check_unused_lets(cx, file->bodies.items[i]);
    }
    return ok;
}
