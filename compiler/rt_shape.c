/*
 * rt_shape.c — shapes of existentials with constrained associated types (rt_type.h): `any P<Int>`, with & Q, AnyObject or
 * a superclass, and `any P<Int>.Type`.
 *
 * The runtime has no other name for these types. The record says how the type looks with parameters in place of its
 * arguments, and what has to hold for the value inside: a signature with the parameters at depth 0 and the type of the
 * value, Self, at depth 1. The arguments of a generic superclass are parameters too, and come first.
 */
#include "rt_record.h"
#include "rt_shape.h"

/* ---- Parameters for arguments ---- */

bool rt_has_shape(const RtType *t) {
    while (t->kind == RT_TY_EXIST_METATYPE) t = t->result;
    return t->kind == RT_TY_EXISTENTIAL && t->nconstraints;
}

static bool may_open_superclass(RtEmit *e, const RtType *c) {
    if (c->kind != RT_TY_NOMINAL) return rt_refuse(e, "superclass that is no class");
    const RtGenericSig *sig = &c->decl->sig;
    if (!c->nargs) return true;
    if (c->decl->origin == RT_ORIGIN_OBJC || c->nargs != rt_sig_param_count(sig))
        return rt_refuse(e, "superclass '%s' with %zu generic arguments in an existential", c->decl->name, c->nargs);
    for (size_t i = 0; i < sig->nreqs; i++)
        if (sig->reqs[i].kind != RT_REQ_ANY_OBJECT)     /* the shape does not repeat this one */
            return rt_refuse(e, "existential with arguments and the superclass '%s', which demands something of its own",
                             c->decl->name);
    for (size_t i = 0; sig->params && i < c->nargs; i++) {
        const RtGenericParam *p = &sig->params[i];
        if (p->is_pack || p->is_value || p->not_copyable || p->not_escapable)
            return rt_refuse(e, "existential with the superclass '%s', which has a special parameter", c->decl->name);
    }
    return true;
}

/* Numbered as in the text, each once, and no name twice: two protocols may mean different things by it.
 * Inverse constraints (~Copyable / ~Escapable) do not introduce shape parameters. */
static bool are_in_order(RtEmit *e, const RtType *t, size_t *same_out) {
    size_t same = 0;
    for (size_t i = 0; i < t->nconstraints; i++) {
        const RtRequirement *q = &t->constraints[i];
        if (q->kind == RT_REQ_INVERSE) {
            if (!q->proto || (strcmp(q->proto->name, "Copyable") != 0 && strcmp(q->proto->name, "Escapable") != 0))
                return rt_refuse(e, "constraint of an existential on something else than an associated type");
            continue;
        }
        if (q->kind != RT_REQ_SAME_TYPE || q->subject->kind != RT_TY_ASSOC || q->subject->result->kind != RT_TY_PARAM)
            return rt_refuse(e, "constraint of an existential on something else than an associated type");
        same++;
    }
    bool *taken = t->places && same ? ARENA_ALLOC_N(e->arena, bool, same) : NULL;
    const char *prev_name = NULL;
    for (size_t i = 0, si = 0; i < t->nconstraints; i++) {
        const RtRequirement *q = &t->constraints[i];
        if (q->kind == RT_REQ_INVERSE) continue;
        if (taken) {
            if (t->places[si] >= same || taken[t->places[si]])
                return rt_refuse(e, "existential whose arguments have no known order");
            taken[t->places[si]] = true;
        }
        /* they are sorted by name */
        if (prev_name && strcmp(q->subject->name, prev_name) == 0)
            return rt_refuse(e, "existential with arguments for the '%s' of two protocols", q->subject->name);
        prev_name = q->subject->name;
        si++;
    }
    *same_out = same;
    return true;
}

static RtReach reach_of(const RtEmit *e, const RtType *t) {
    RtReach least = t->superclass ? rt_reach(e, t->superclass->decl) : RT_REACH_ALL;
    for (size_t i = 0; i < t->nprotos; i++) {
        const RtReach reach = rt_reach(e, t->protos[i]);
        if (reach < least) least = reach;
    }
    return least;
}

RtOpenShape *rt_open_shape(RtEmit *e, const RtType *t) {
    unsigned metatypes = 0;
    size_t same = 0;
    for (; t->kind == RT_TY_EXIST_METATYPE; t = t->result) metatypes++;
    if (t->superclass && !may_open_superclass(e, t->superclass)) return NULL;
    if (!are_in_order(e, t, &same)) return NULL;

    const size_t first = t->superclass ? t->superclass->nargs : 0, n = first + same;
    if (n > UINT16_MAX / 2) return rt_refuse(e, "existential with %zu arguments", n), NULL;
    const RtType **args = n ? ARENA_ALLOC_N(e->arena, const RtType *, n) : NULL;
    const RtType **params = n ? ARENA_ALLOC_N(e->arena, const RtType *, n) : NULL;
    for (size_t i = 0; i < n; i++) params[i] = rt_type_param(e, 0, (unsigned)i);
    RtType *open = ARENA_ALLOC(e->arena, RtType);
    *open = *t;
    if (first) {
        RtType *superclass = ARENA_ALLOC(e->arena, RtType);
        *superclass = *t->superclass;
        superclass->args = params;
        open->superclass = superclass;
        memcpy(args, t->superclass->args, first * sizeof(*args));
    }
    RtRequirement *constraints = ARENA_ALLOC_N(e->arena, RtRequirement, t->nconstraints);
    for (size_t i = 0, si = 0; i < t->nconstraints; i++) {
        constraints[i] = t->constraints[i];
        if (t->constraints[i].kind == RT_REQ_INVERSE) continue;
        const size_t at = first + (t->places ? t->places[si] : si);
        args[at] = t->constraints[i].type;
        constraints[i].type = params[at];
        si++;
    }
    open->constraints = constraints;

    RtOpenShape *s = ARENA_ALLOC(e->arena, RtOpenShape);
    s->exist = s->open = open;
    s->metatypes = metatypes;
    for (unsigned i = 0; i < metatypes; i++) {
        RtType *outer = ARENA_ALLOC(e->arena, RtType);
        outer->kind = RT_TY_EXIST_METATYPE;
        outer->result = s->open;
        s->open = outer;
    }
    unsigned *per_depth = ARENA_ALLOC(e->arena, unsigned);
    *per_depth = (unsigned)n;
    s->sig = (RtGenericSig){ .params_per_depth = per_depth, .ndepths = 1 };
    s->reach = reach_of(e, t);
    s->is = (RtShape){ .shared = s->reach == RT_REACH_ALL, .args = args, .nargs = n };
    return s;
}

/* ---- What holds for the value ---- */

/* The protocol that `name` comes from; those below it only repeat it. Of several that do not know each other the first. */
static const RtDecl *declares(const RtDecl *p, const char *name) {
    const RtDecl *best = NULL;
    for (size_t i = 0; !best && i < p->nassoc; i++)
        if (strcmp(p->assoc_names[i], name) == 0) best = p;
    for (size_t i = 0; i < p->ninherited; i++) {
        const RtDecl *up = declares(p->inherited[i], name);
        if (up && (!best || rt_proto_order(up, best) < 0)) best = up;
    }
    return best;
}

/* The constraint for parameter `at`: `A == Self.X`. */
static bool put_equal(RtEmit *e, const RtOpenShape *s, size_t at, const RtType *self, RtRequirement *out) {
    const RtType *t = s->exist;
    size_t i = 0;
    while (t->constraints[i].kind != RT_REQ_SAME_TYPE || t->constraints[i].type->index != at) i++;
    const RtType *named = t->constraints[i].subject;
    const RtDecl *from = declares(named->proto, named->name);
    if (!from) return rt_refuse(e, "no protocol declares '%s' of '%s'", named->name, named->proto->name);
    RtType *member = ARENA_ALLOC(e->arena, RtType);
    *member = *named;
    member->result = self;
    member->proto = from;
    *out = (RtRequirement){ .kind = RT_REQ_SAME_TYPE, .subject = t->constraints[i].type, .type = member };
    return true;
}

static bool is_class_bound(const RtType *t) {
    if (t->superclass || t->any_object) return true;
    for (size_t i = 0; i < t->nprotos; i++)
        if (rt_class_bound(t->protos[i])) return true;
    return false;
}

/* In the order of a signature. Marker protocols are not said.
 * Inverse constraints (~Copyable / ~Escapable) are folded into `*inv_out`. */
static RtRequirement *demands(RtEmit *e, const RtOpenShape *s, size_t *count, unsigned *inv_out) {
    const RtType *t = s->exist, *self = rt_type_param(e, s->is.nargs ? 1u : 0u, 0);
    const size_t first = t->superclass ? t->superclass->nargs : 0;
    const size_t n_same = s->is.nargs - first;
    unsigned inv = 0;
    for (size_t i = 0; i < t->nconstraints; i++) {
        const RtRequirement *q = &t->constraints[i];
        if (q->kind != RT_REQ_INVERSE) continue;
        if (strcmp(q->proto->name, "Copyable") == 0) inv |= 1u;
        else if (strcmp(q->proto->name, "Escapable") == 0) inv |= 2u;
    }
    *inv_out = inv;
    RtRequirement *v = ARENA_ALLOC_N(e->arena, RtRequirement, n_same + t->nprotos + 1u);
    size_t n = 0;
    for (; n < n_same; n++)
        if (!put_equal(e, s, first + n, self, &v[n])) return NULL;
    if (t->superclass) v[n++] = (RtRequirement){ .kind = RT_REQ_SUPERCLASS, .subject = self, .type = t->superclass };
    else if (t->any_object) v[n++] = (RtRequirement){ .kind = RT_REQ_ANY_OBJECT, .subject = self };
    const size_t protos = n;
    for (size_t i = 0; i < t->nprotos; i++) {
        if (t->protos[i]->is_marker || rt_proto_is_implied(t, i)) continue;
        size_t k = n++;
        for (; k > protos && rt_proto_order(t->protos[i], v[k - 1u].proto) < 0; k--) v[k] = v[k - 1u];
        v[k] = (RtRequirement){ .kind = RT_REQ_CONFORMS, .subject = self, .proto = t->protos[i] };
    }
    *count = n;
    return v;
}

/* ---- The record ---- */

enum {
    SPECIAL_CLASS = 1, SPECIAL_METATYPE = 2,
    HAS_PARAMETERS = 0x100, HAS_TYPE = 0x200,
    INNER_ALL_KEY = 0x800, OUTER_ALL_KEY = 0x1000,      /* each parameter of the signature is an argument */
};

static const char *shared_text(RtEmit *e, const char *text) {
    const char *prefix = "_flat unique ";
    const size_t n = strlen(prefix) + strlen(text) + 1u;
    char *sym = (char *)arena_alloc(e->arena, n, 1);
    snprintf(sym, n, "%s%s", prefix, text);
    if (defined(e, sym)) return sym;
    MeBuilder *me = &e->mod->me;
    begin(e, me_sec(me, "__TEXT", "__swift5_typeref", 1, 0), 1, sym, LINK_SHARED);
    me_emit_cstr(me, me_sec(me, "__TEXT", "__swift5_typeref", 1, 0), text);
    return sym;
}

/* Where the runtime keeps the one shape of a process that this copy stands for. */
static const char *shape_cache(RtEmit *e, const char *symbol) {
    const size_t n = strlen(symbol) + 16u;
    char *sym = (char *)arena_alloc(e->arena, n, 1);
    snprintf(sym, n, "l_cache.%s", symbol);
    MeBuilder *me = &e->mod->me;
    me_align(me, e->mod->secs.bss, 3);
    me_def_here(me, sym, e->mod->secs.bss, false, false, false);
    me_emit(me, e->mod->secs.bss, NULL, 8);
    return sym;
}

/* T.Type as often as the type has it: how the value is found from the type inside. */
static const char *type_inside(RtEmit *e, unsigned metatypes) {
    const RtType *t = rt_type_param(e, 0, 0);
    for (unsigned i = 0; i < metatypes; i++) {
        RtType *outer = ARENA_ALLOC(e->arena, RtType);
        outer->kind = RT_TY_METATYPE;
        outer->result = t;
        t = outer;
    }
    return rt_typeref(e, t, NULL);
}

/* Classes get their arguments as any other type does, so these parameters are copyable and escapable, and the record says
 * so: "of all such protocols it lacks at most the others". */
static bool put_plain_params(Rec *r, const char *const *names, size_t n) {
    for (size_t i = 0; i < n; i++)
        for (unsigned which = 0; which < 2; which++) {
            put32(r, 5);
            put_ref(r, names[i], 0);
            put16(r, 0xFFFF);
            put16(r, 0xFFFFu & ~(1u << which));
        }
    return done(r->e);
}

static bool write_shape(RtEmit *e, const RtOpenShape *s) {
    const size_t given = s->exist->superclass ? s->exist->superclass->nargs : 0, n = s->is.nargs;
    size_t nreqs, tables = 0;
    unsigned inv_mask = 0;
    const RtRequirement *reqs = demands(e, s, &nreqs, &inv_mask);
    const char *text = reqs ? rt_shape_text(e, s) : NULL, *inside = s->metatypes ? type_inside(e, s->metatypes) : NULL;
    if (!text || (s->metatypes && !inside)) return false;
    text = shared_text(e, text);
    /* what the requirements refer to must not end up inside this record */
    for (size_t i = 0; i < nreqs; i++) {
        tables += reqs[i].kind == RT_REQ_CONFORMS && !reqs[i].proto->is_objc;
        if (reqs[i].type && !rt_typeref(e, reqs[i].type, NULL)) return false;
    }
    const char *inv_self = inv_mask ? rt_typeref(e, rt_type_param(e, n ? 1u : 0u, 0), NULL) : NULL;
    if (inv_mask && !inv_self) return false;
    const char **names = ARENA_ALLOC_N(e->arena, const char *, given + 1u);
    for (size_t i = 0; i < given; i++)
        if (!(names[i] = rt_typeref(e, rt_type_param(e, 0, (unsigned)i), NULL))) return false;
    const char *cache = s->is.shared ? shape_cache(e, s->is.symbol) : NULL;

    const unsigned kind = s->metatypes ? SPECIAL_METATYPE | HAS_TYPE : is_class_bound(s->exist) ? SPECIAL_CLASS : 0u;
    const size_t total_reqs = nreqs + (inv_mask ? 1u : 0u);
    Rec r = begin(e, e->mod->secs.text_const, 2, s->is.symbol, s->reach == RT_REACH_FILE ? LINK_LOCAL : LINK_SHARED);
    if (cache) put_ref(&r, cache, 0);
    put32(&r, kind | INNER_ALL_KEY | (n ? HAS_PARAMETERS | OUTER_ALL_KEY : 0u));
    put_ref(&r, text, 0);
    if (n) {
        const size_t head[] = { n + 1u, total_reqs, n + 1u + tables, 0, n, 2u * given, n, 0 };
        for (size_t i = 0; i < sizeof(head) / sizeof(*head); i++) put16(&r, head[i]);
    } else {
        const size_t head[] = { 1u, total_reqs, 1u + tables, 0 };
        for (size_t i = 0; i < sizeof(head) / sizeof(*head); i++) put16(&r, head[i]);
    }
    if (inside) put_ref(&r, inside, 0);
    if (!rt_emit_requirements(e, r.sec, r.sym, r.start, reqs, nreqs, NULL)) return false;
    if (inv_mask) {
        put32(&r, 5);
        put_ref(&r, inv_self, 0);
        put16(&r, (uint16_t)n);
        put16(&r, (uint16_t)inv_mask);
    }
    return put_plain_params(&r, names, given);
}

const RtShape *rt_shape(RtEmit *e, const RtType *t) {
    if (!rt_has_shape(t)) return rt_refuse(e, "shape of a type that is no existential with arguments"), NULL;
    if (!e->shapes) return rt_refuse(e, "metadata of an existential with arguments, for a system that does not know it"), NULL;
    RtOpenShape *s = rt_open_shape(e, t);
    if (!s || !(s->is.symbol = rt_shape_symbol(e, s))) return NULL;
    return defined(e, s->is.symbol) || write_shape(e, s) ? &s->is : NULL;
}
