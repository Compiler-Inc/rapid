/*
 * ty_sig.c: minimal generic signatures in the order that the ABI prescribes.
 *
 * All requirements go into a machine (ty_rules.c). What it knows about the parameters is read back as candidates, and
 * a candidate that follows from the others is left out: this is tried out, with a machine that does not have it.
 */
#include "ty_table.h"

typedef struct Cand {
    GenReq req;
    uint32_t island;                /* see find_islands */
    bool dropped;
    bool derived;                   /* nobody wrote it */
    bool undecided;                 /* there was no end to trying it out */
} Cand;

struct Group;

typedef struct Maker {
    OneCx *cx;
    const uint32_t *depth_counts;
    uint32_t depth_count, param_count;
    GenParam *params;
    struct Group *group;
    TyProto *self;                  /* the signature is what this protocol demands of its Self */
    TyProto *bare;                  /* the same, and only this protocol has the associated types that are named */
    ONE_VEC(Cand) cands;
    ONE_VEC(GenReq) inverses, out;
    TyMachine *solved;
    const GenReq *asked;            /* as it was written, without the inverses */
    uint32_t asked_count;
    bool gave_up;                   /* since this was cleared a machine was not finished */
} Maker;

/* The signatures of protocols that demand each other in a circle are made together. All others are alone. */
typedef struct Group { Maker *makers; uint32_t count; } Group;

/* ---- What has to be known before ---- */

typedef struct ProtoMapper { TyMapper map; bool known; } ProtoMapper;

static const Ty *open_protos(OneCx *cx, TyMapper *m, const Ty *t) {
    if (t->kind != TY_ASSOC) return NULL;
    ((ProtoMapper *)(void *)m)->known &= ty_proto(cx, t->as.assoc.assoc->parent) != NULL;
    open_protos(cx, m, t->as.assoc.base);
    return t;
}

static bool is_implicit(OneCx *cx, const Dcl *p) {
    return dcl_is_known(cx, p, DCL_K_COPYABLE) || dcl_is_known(cx, p, DCL_K_ESCAPABLE);
}

/* While a protocol is being opened, a signature that needs it cannot be told. */
static bool can_be_told(OneCx *cx, const GenReq *r) {
    ProtoMapper m = {.map = {.leaf = open_protos, .mask = TY_HAS_ASSOC}, .known = true};
    if (!r->subject || !ty_known(r->subject) || (r->type && !ty_known(r->type))) return false;
    if ((r->kind == GEN_CONFORMS || r->kind == GEN_INVERSE) != (r->proto != NULL)) return false;
    if (r->kind == GEN_CONFORMS && !is_implicit(cx, r->proto) && !ty_proto(cx, r->proto)) return false;
    ty_map(cx, &m.map, r->subject);
    if (r->type) ty_map(cx, &m.map, r->type);
    return m.known;
}

/* ---- Requirement signatures ---- */

static bool is_self(const Ty *t) { return t->kind == TY_PARAM && !t->as.param.depth && !t->as.param.index; }

/* The protocol of the first step of `$0_0.[P]A.[Q]B`, here P. */
static const Dcl *first_step(const Ty *t) {
    const Dcl *step = NULL;
    for (; t && t->kind == TY_ASSOC; t = t->as.assoc.base) step = t->as.assoc.assoc->parent;
    return step && is_self(t) ? step : NULL;
}

typedef struct StepMapper { TyMapper map; const TyProto *self; const GenReq *reqs; uint32_t count;
                            bool same_counts; const Dcl *missing; } StepMapper;

/* What a protocol says about its Self never makes that conform to the protocol itself. Without `s->self` it is not known
 * whose requirements these are, and `Self == Self.[P]A` may give Self a conformance or not (`same_counts`). */
static bool self_has(OneCx *cx, const StepMapper *s, const Dcl *proto) {
    if (s->self) return s->self->decl != proto;
    const TyProto *want = ty_proto(cx, proto);
    for (uint32_t i = 0; i < s->count; i++) {
        const GenReq *r = &s->reqs[i];
        const Conf *conf;
        if (r->kind == GEN_SAME_TYPE && is_self(r->type) && s->same_counts) return true;
        if (!is_self(r->subject)) continue;
        if (r->kind == GEN_CONFORMS && !is_implicit(cx, r->proto) && ty_proto_inherits(ty_proto(cx, r->proto), want))
            return true;
        if (r->kind == GEN_SAME_TYPE && (s->same_counts || !ty_is_param_like(r->type))) return true;
        if (r->kind == GEN_SUPERCLASS && ty_conforms(cx, r->type, proto, NULL, &conf) == TY_YES) return true;
    }
    return false;
}

static const Ty *find_missing(OneCx *cx, TyMapper *m, const Ty *t) {
    StepMapper *s = (StepMapper *)(void *)m;
    if (t->kind != TY_ASSOC) return NULL;
    const Dcl *step = first_step(t);
    if (step && !s->missing && !self_has(cx, s, step)) s->missing = step;
    return t;
}

/* `$0_0.[P]A: Q` without `$0_0: P`: that is how a protocol says what it demands. The requirements are then about a Self
 * that has the associated types of P and nothing else of it. */
static TyProto *bare_proto(Maker *k, const GenReq *reqs, uint32_t count, bool same_counts) {
    StepMapper m = {.map = {.leaf = find_missing, .mask = TY_HAS_ASSOC}, .self = k->self, .reqs = reqs, .count = count,
                    .same_counts = same_counts};
    if (k->param_count != 1) return NULL;
    for (uint32_t i = 0; i < count && !m.missing; i++) {
        if (!reqs[i].subject) return NULL;
        ty_map(k->cx, &m.map, reqs[i].subject);
        if (reqs[i].type) ty_map(k->cx, &m.map, reqs[i].type);
    }
    return m.missing ? ty_proto(k->cx, m.missing) : NULL;
}

static TyMachine *solve(Maker *k, Arena *arena, const GenSig *sig, const GenReq *reqs, uint32_t count) {
    TyMachine *m = sig ? ty_machine_new(arena, sig->depth_counts, sig->depth_count, sig->params, sig->param_count)
                       : ty_machine_new(arena, k->depth_counts, k->depth_count, k->params, k->param_count);
    m->bare = k->bare;
    bool done = ty_machine_solve(k->cx, m, reqs, count);
    k->gave_up |= m->gave_up;
    return done ? m : NULL;
}

/* For trying out whether something follows from `reqs`. */
static TyMachine *solve_stated(Maker *k, const GenReq *reqs, uint32_t count, bool trial) {
    TyMachine *m = ty_machine_new(k->cx->scratch, k->depth_counts, k->depth_count, k->params, k->param_count);
    m->bare = k->bare;
    m->stated_only = true;
    m->trial = trial;
    bool done = ty_machine_solve(k->cx, m, reqs, count);
    k->gave_up |= m->gave_up;
    return done ? m : NULL;
}

/* ---- Candidates ---- */

static bool same_req(const GenReq *a, const GenReq *b) {
    return a->kind == b->kind && a->subject == b->subject && a->proto == b->proto && a->type == b->type;
}

static void add_cand(Maker *k, GenReq r) {
    for (uint32_t i = 0; i < k->cands.count; i++)
        if (same_req(&k->cands.items[i].req, &r)) return;
    Cand c = {.req = r};
    *ONE_PUSH(k->cx->scratch, &k->cands) = c;
}

/* NULL: the string stands for a concrete type by now. */
static const Ty *subject_of(Maker *k, TyMachine *m, TyTerm key) {
    const Ty *t = ty_reduce_in(k->cx, ty_term_type(k->cx, m, key), m);
    return ty_known(t) && ty_is_param_like(t) ? t : NULL;
}

static void add_confs(Maker *k, TyMachine *m) {
    for (uint32_t i = 0; i < m->confs.count; i++) {
        const TyRawConf *c = &m->confs.items[i];
        const Ty *t = subject_of(k, m, ty_term_reduced(k->cx, m, c->key));
        GenReq r = {.kind = c->proto ? GEN_CONFORMS : GEN_ANY_OBJECT, .subject = t,
                    .proto = c->proto ? c->proto->decl : NULL};
        if (t) add_cand(k, r);
    }
}

/* `t` was said to be the same as another associated type or parameter. */
static bool was_equated(Maker *k, TyMachine *m, const Ty *t, const GenReq *reqs, uint32_t count) {
    for (uint32_t i = 0; i < count; i++)
        if (reqs[i].kind == GEN_SAME_TYPE && ty_is_param_like(reqs[i].type) && ty_reduce_in(k->cx, reqs[i].subject, m) == t)
            return true;
    return false;
}

/* `t` was said to conform to something that `heir` inherits. */
static bool has_ancestor(Maker *k, const Ty *t, const TyProto *heir, uint32_t stated) {
    for (uint32_t i = 0; i < stated; i++) {
        const GenReq *r = &k->cands.items[i].req;
        if (r->kind == GEN_CONFORMS && r->subject == t && r->proto != heir->decl &&
            ty_proto_inherits(heir, ty_proto(k->cx, r->proto)))
            return true;
    }
    return false;
}

/* What follows can take the place of what was written: `U == T.N` turns into `T == U.N` where N.N == Self, and needs
 * `U: P` then. `T: Q, T.A: P, T.A.A == T` needs what P says about its A if that inherits Q. */
static void add_derived_confs(Maker *k, TyMachine *m, const GenReq *reqs, uint32_t count) {
    const uint32_t stated = k->cands.count;
    for (uint32_t i = 0; i < m->rules.count; i++) {
        TyTerm key;
        TyProto *p;
        if (!ty_rule_conforms(k->cx, m, i, &key, &p)) continue;
        const Ty *t = subject_of(k, m, key);
        if (t && (has_ancestor(k, t, p, stated) || (!k->self && was_equated(k, m, t, reqs, count))))
            add_cand(k, (GenReq){.kind = GEN_CONFORMS, .subject = t, .proto = p->decl});
    }
    for (uint32_t i = stated; i < k->cands.count; i++) k->cands.items[i].derived = true;
}

/* Of an associated type that its protocol does not say to be copyable. */
static void add_copyable(Maker *k, const GenReq *r) {
    const Ty *t = ty_reduce_in(k->cx, r->subject, k->solved);
    if (t->kind == TY_ASSOC) add_cand(k, (GenReq){.kind = GEN_CONFORMS, .subject = t, .proto = r->proto});
}

static void add_props(Maker *k, TyMachine *m) {
    for (uint32_t i = 0; i < m->props.count; i++) {
        const TyProp *p = &m->props.items[i];
        if (p->dead) continue;
        GenReq r = {.kind = p->kind == TY_PROP_CONCRETE ? GEN_SAME_TYPE : GEN_SUPERCLASS,
                    .subject = ty_term_type(k->cx, m, p->key), .type = ty_reduce_in(k->cx, p->type, m)};
        add_cand(k, r);
    }
}

static void add_rules(Maker *k, TyMachine *m) {
    for (uint32_t i = 0; i < m->rules.count; i++) {
        const TyRule rule = m->rules.items[i];
        if (rule.dead || !ty_term_is_type(k->cx, rule.l)) continue;
        TyTerm right = ty_term_reduced(k->cx, m, rule.r);       /* rules that came later may apply to it */
        if (!ty_term_is_type(k->cx, right)) continue;
        GenReq r = {.kind = GEN_SAME_TYPE, .subject = ty_term_type(k->cx, m, right),
                    .type = ty_term_type(k->cx, m, rule.l)};
        if (r.subject != r.type) add_cand(k, r);        /* the same type under the names of two protocols */
    }
}

static const Ty *param_at(Maker *k, uint32_t number) {
    uint32_t depth = 0, index = number;
    while (index >= k->depth_counts[depth]) index -= k->depth_counts[depth++];
    return ty_param(k->cx, depth, index, k->params[number].is_pack);
}

static void add_shapes(Maker *k, TyMachine *m) {
    for (uint32_t i = 1; i < k->param_count; i++) {
        if (!k->params[i].is_pack) continue;
        for (uint32_t j = i; j--; ) {
            if (!k->params[j].is_pack || !ty_same_shape(m, i, j)) continue;
            GenReq r = {.kind = GEN_SAME_SHAPE, .subject = param_at(k, j), .type = param_at(k, i)};
            add_cand(k, r);
            break;
        }
    }
}

/* What a requirement rewrites: of two equal types the larger one. */
static const Ty *larger_side(const GenReq *r) {
    return r->kind == GEN_SAME_TYPE && ty_is_param_like(r->type) ? r->type : r->subject;
}

/* ---- Leaving out what follows from the rest ---- */

static bool holds(OneCx *cx, TyMachine *m, const GenReq *r) {
    if (r->kind == GEN_SAME_SHAPE)
        return ty_same_shape(m, ty_machine_param(m, r->subject), ty_machine_param(m, r->type));
    const Ty *t = ty_reduce_in(cx, r->subject, m), *other = r->type ? ty_reduce_in(cx, r->type, m) : NULL;
    const Conf *conf;
    if (!ty_known(t) || (other && !ty_known(other))) return false;
    switch (r->kind) {
    case GEN_CONFORMS: return ty_conforms_in(cx, t, r->proto, m, &conf) == TY_YES;
    case GEN_ANY_OBJECT: return ty_is_class_in(cx, t, m);
    case GEN_SAME_TYPE: return t == other;
    case GEN_SUPERCLASS:
        for (; t && ty_known(t); t = ty_superclass_in(cx, t, m))
            if (t == other) return true;
        return false;
    case GEN_SAME_SHAPE: case GEN_INVERSE: break;
    }
    return false;
}

static bool begins_with(const Ty *t, const Ty *start) {
    for (; t != start; t = t->as.assoc.base)
        if (t->kind != TY_ASSOC) return false;
    return true;
}

/* A quick no: nothing else is said about the subject or what it is an associated type of, and no types are equal. */
static bool may_follow(const Maker *k, uint32_t number) {
    const GenReq *r = &k->cands.items[number].req;
    for (uint32_t i = 0; i < k->cands.count; i++) {
        const Cand *c = &k->cands.items[i];
        if (i == number || c->dropped || c->island != k->cands.items[number].island) continue;
        if (c->req.kind == GEN_SAME_TYPE || c->req.kind == GEN_SUPERCLASS || c->req.kind == GEN_SAME_SHAPE) return true;
        if (begins_with(r->subject, c->req.subject)) return true;
        if (r->type) return true;
    }
    return false;
}

static bool makes_sense(OneCx *cx, TyMachine *m, const GenReq *r) {
    return ty_known(ty_reduce_in(cx, r->subject, m)) && (!r->type || ty_known(ty_reduce_in(cx, r->type, m)));
}

/* `T == T.[P]A` seems to give `T: P`, but needs it in order to mean anything. So the requirements are added step by step,
 * each when those before it have shown that its associated types are there. */
static bool stands_alone(Maker *k, const GenReq *reqs, uint32_t count) {
    GenReq *known = ONE_NEW_N(k->cx->scratch, GenReq, count + 1), *left = ONE_NEW_N(k->cx->scratch, GenReq, count + 1);
    uint32_t known_count = 0, left_count = count;
    memcpy(left, reqs, count * sizeof *left);
    for (;;) {
        TyMachine *m = solve(k, k->cx->scratch, NULL, known, known_count);
        if (!m) return false;
        uint32_t still = 0;
        for (uint32_t i = 0; i < left_count; i++) {
            GenReq r = left[i];
            if (r.kind == GEN_SAME_TYPE) {
                r.subject = ty_by_name(k->cx, r.subject, m);
                r.type = ty_by_name(k->cx, r.type, m);
            }
            if (makes_sense(k->cx, m, &r)) known[known_count++] = r;
            else left[still++] = left[i];
        }
        if (still == left_count) return !left_count;
        left_count = still;
    }
}

/* `associatedtype A: P` in the protocol P: what P demands holds for A too, and must not prove itself that way. */
static bool mentions_itself(const Maker *k) {
    if (k->group->count > 1) return true;
    for (uint32_t i = 0; k->self && i < k->cands.count; i++) {
        const GenReq *r = &k->cands.items[i].req;
        if (r->kind == GEN_CONFORMS && r->proto == k->self->decl) return true;
    }
    return false;
}

/* ---- Islands ---- */

static uint32_t root_of(uint32_t *roots, uint32_t p) {
    while (roots[p] != p) p = roots[p] = roots[roots[p]];
    return p;
}

typedef struct IslandMapper { TyMapper map; const Maker *maker; uint32_t *roots, first; } IslandMapper;

static const Ty *join_islands(OneCx *cx, TyMapper *m, const Ty *t) {
    IslandMapper *i = (IslandMapper *)(void *)m;
    (void)cx;
    if (!ty_is_param_like(t)) return NULL;
    const Ty *h = ty_head(t);
    uint32_t p = h->kind == TY_PARAM ? ty_machine_param(i->maker->solved, h) : UINT32_MAX;
    if (p == UINT32_MAX) return NULL;
    if (i->first == UINT32_MAX) i->first = p;
    i->roots[root_of(i->roots, p)] = root_of(i->roots, i->first);
    return t;
}

/* Parameters that no requirement mentions together have nothing to do with each other: whether a requirement follows
 * from the rest is decided on its island alone. */
static void find_islands(Maker *k) {
    uint32_t *roots = ONE_NEW_N(k->cx->scratch, uint32_t, k->param_count + 1);
    for (uint32_t i = 0; i < k->param_count; i++) roots[i] = i;
    for (uint32_t i = 0; i < k->cands.count; i++) {
        IslandMapper m = {.map = {.leaf = join_islands, .mask = TY_HAS_PARAM | TY_HAS_ASSOC}, .maker = k, .roots = roots,
                          .first = UINT32_MAX};
        ty_map(k->cx, &m.map, k->cands.items[i].req.subject);
        if (k->cands.items[i].req.type) ty_map(k->cx, &m.map, k->cands.items[i].req.type);
        k->cands.items[i].island = m.first == UINT32_MAX ? 0 : m.first;
    }
    for (uint32_t i = 0; i < k->cands.count; i++) k->cands.items[i].island = root_of(roots, k->cands.items[i].island);
}

/* What is left of the candidates of its island, without `but`. */
static GenReq *remaining(const Maker *k, const Cand *but, uint32_t *count) {
    GenReq *rest = ONE_NEW_N(k->cx->scratch, GenReq, k->cands.count + 1);
    *count = 0;
    for (uint32_t i = 0; i < k->cands.count; i++)
        if (&k->cands.items[i] != but && !k->cands.items[i].dropped && k->cands.items[i].island == but->island)
            rest[(*count)++] = k->cands.items[i].req;
    return rest;
}

static bool holds_without_itself(Maker *k, const GenReq *rest, uint32_t count, const Cand *wanted) {
    if (!mentions_itself(k)) return true;
    const Group *g = k->group;
    TyTrial *trials = ONE_NEW_N(k->cx->scratch, TyTrial, g->count);
    for (uint32_t i = 0; i < g->count; i++) {
        trials[i].proto = g->makers[i].self;
        trials[i].reqs = remaining(&g->makers[i], wanted, &trials[i].count);
    }
    bool yes = false;
    if (ty_trial_begin(k->cx, trials, g->count)) {
        TyMachine *m = solve_stated(k, rest, count, true);
        yes = m && holds(k->cx, m, &wanted->req);
    }
    ty_trial_end(k->cx);
    return yes;
}

/* The same associated type of the same type, maybe that of another protocol. */
static bool same_place(Maker *k, const Ty *a, const Ty *b) {
    if (a == b) return true;
    return a->kind == TY_ASSOC && b->kind == TY_ASSOC && sv_eq(a->as.assoc.assoc->name, b->as.assoc.assoc->name) &&
           ty_reduce_in(k->cx, a->as.assoc.base, k->solved) == ty_reduce_in(k->cx, b->as.assoc.base, k->solved);
}

static bool was_written(Maker *k, const GenReq *r) {
    for (uint32_t i = 0; i < k->asked_count; i++) {
        const GenReq *q = &k->asked[i];
        if (q->kind == r->kind && (same_place(k, q->subject, larger_side(r)) || same_place(k, q->type, larger_side(r))))
            return true;
    }
    return false;
}

/* A conformance that a superclass brings is no rule by itself. Said again it is one, and gives more: the associated types
 * of the same name in other protocols are then the same types. What was written about these stays nevertheless. */
static bool holds_said_again(Maker *k, TyMachine *m, const GenReq *rest, uint32_t count, const Cand *wanted) {
    if (holds(k->cx, m, &wanted->req)) return true;
    if (wanted->req.kind != GEN_SAME_TYPE || was_written(k, &wanted->req)) return false;
    GenReq *more = ONE_NEW_N(k->cx->scratch, GenReq, k->cands.count + 1);
    uint32_t n = count;
    memcpy(more, rest, count * sizeof *more);
    for (uint32_t i = 0; i < k->cands.count; i++) {
        const Cand *c = &k->cands.items[i];
        if (c->dropped && c->island == wanted->island && c->req.kind == GEN_CONFORMS && holds(k->cx, m, &c->req))
            more[n++] = c->req;
    }
    m = n > count ? solve_stated(k, more, n, false) : NULL;
    return m && holds(k->cx, m, &wanted->req);
}

/* `T.A: Q` names A through the protocol of T that inherits most, so it needs T to conform to that. */
static bool names_through(Maker *k, const Ty *t, const GenReq *conf) {
    for (; t->kind == TY_ASSOC; t = t->as.assoc.base)
        if (t->as.assoc.base == conf->subject) return ty_step_owner(k->cx, k->solved, t) == conf->proto;
    return false;
}

static bool needs(Maker *k, const GenReq *r, const GenReq *conf) {
    if (r->kind == GEN_SAME_SHAPE) return false;
    if (r->kind == GEN_SAME_TYPE) return ty_is_param_like(r->type) && names_through(k, r->type, conf);
    return names_through(k, r->subject, conf);
}

/* A conformance must not be proved by something that needs it. */
static bool holds_without_needing_it(Maker *k, const GenReq *rest, uint32_t count, const GenReq *wanted) {
    if (wanted->kind != GEN_CONFORMS) return true;
    GenReq *less = ONE_NEW_N(k->cx->scratch, GenReq, count + 1);
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; i++)
        if (!needs(k, &rest[i], wanted)) less[n++] = rest[i];
    if (n == count) return true;
    TyMachine *m = solve_stated(k, less, n, false);
    if (!m) {                           /* equal types that only followed from what was left out make no sense now */
        count = n;
        n = 0;
        for (uint32_t i = 0; i < count; i++)
            if (less[i].kind != GEN_SAME_TYPE || was_written(k, &less[i])) less[n++] = less[i];
        if (n < count) m = solve_stated(k, less, n, false);
    }
    return m && holds(k->cx, m, wanted);
}

/* What a protocol inherits follows only from other things said about Self. `protocol P: Q where Maker.Made == Self` says
 * with the demand `Made: Q` of Maker's protocol that Self is a Q too, but the way there leads through the table of the
 * very type that asks: P has the entry for Q in its own table. */
static bool holds_for_self(Maker *k, const GenReq *rest, uint32_t count, const GenReq *wanted) {
    if (!k->self || wanted->kind != GEN_CONFORMS || wanted->subject->kind != TY_PARAM) return true;
    GenReq *less = ONE_NEW_N(k->cx->scratch, GenReq, count + 1);
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; i++)
        if (rest[i].subject == wanted->subject && rest[i].kind != GEN_SAME_TYPE) less[n++] = rest[i];
    if (n == count) return true;
    TyMachine *m = solve_stated(k, less, n, false);
    return m && holds(k->cx, m, wanted);
}

static bool drop_if_implied(Maker *k, uint32_t number) {
    if (!may_follow(k, number)) return false;
    uint32_t n;
    GenReq *rest = remaining(k, &k->cands.items[number], &n);
    k->gave_up = false;
    TyMachine *m = solve_stated(k, rest, n, false);
    Cand *wanted = &k->cands.items[number];
    wanted->dropped = m && holds_said_again(k, m, rest, n, wanted) &&
                      holds_for_self(k, rest, n, &wanted->req) &&
                      holds_without_needing_it(k, rest, n, &wanted->req) && holds_without_itself(k, rest, n, wanted) &&
                      stands_alone(k, rest, n);
    wanted->undecided = !wanted->dropped && k->gave_up;
    return wanted->dropped;
}

/* ---- Order ---- */

static int rank(const GenReq *r) {
    switch (r->kind) {
    case GEN_SUPERCLASS: return 0;
    case GEN_ANY_OBJECT: return 1;
    case GEN_CONFORMS: case GEN_INVERSE: return 2;
    case GEN_SAME_SHAPE: return 3;
    case GEN_SAME_TYPE: break;
    }
    return 4;
}

static int compare_reqs(OneCx *cx, const GenReq *a, const GenReq *b) {
    int c = ty_dependent_compare(cx, a->subject, b->subject);
    if (!c) c = rank(a) - rank(b);
    if (!c && a->proto) c = ty_decl_compare(cx, a->proto, b->proto);
    if (!c && a->type && ty_is_param_like(a->type) && ty_is_param_like(b->type))
        c = ty_dependent_compare(cx, a->type, b->type);
    return c;
}

static void sort_reqs(OneCx *cx, GenReq *reqs, uint32_t count) {
    if (count < 2) return;
    uint32_t half = count / 2;
    sort_reqs(cx, reqs, half);
    sort_reqs(cx, reqs + half, count - half);
    GenReq *copy = ONE_NEW_N(cx->scratch, GenReq, half);
    memcpy(copy, reqs, half * sizeof *copy);
    for (uint32_t i = 0, j = half, n = 0; i < half; n++)
        reqs[n] = j < count && compare_reqs(cx, &reqs[j], &copy[i]) < 0 ? reqs[j++] : copy[i++];
}

/* The larger ones first; of the protocols of one type those first that nobody wrote, then those that inherit more. */
static int compare_for_dropping(OneCx *cx, const Cand *x, const Cand *y) {
    const GenReq *a = &x->req, *b = &y->req;
    int c = ty_dependent_compare(cx, larger_side(b), larger_side(a));
    if (!c && a->kind == GEN_CONFORMS && b->kind == GEN_CONFORMS && !is_implicit(cx, a->proto) && !is_implicit(cx, b->proto)) {
        uint32_t m = ty_proto(cx, a->proto)->bases.count, n = ty_proto(cx, b->proto)->bases.count;
        c = x->derived != y->derived ? (x->derived ? -1 : 1) : (m < n) - (m > n);
    }
    return c ? c : compare_reqs(cx, b, a);
}

/* Conformances are tried first, then equal types of which one is concrete anyway, then the other equal types. */
static int turn(Maker *k, TyMachine *m, const GenReq *r) {
    if (!r->type || r->kind == GEN_SAME_SHAPE) return 0;
    return ty_is_param_like(ty_reduce_in(k->cx, r->type, m)) ? 2 : 1;
}

typedef struct Turn { Maker *maker; uint32_t number; int turn; } Turn;

static int compare_turns(OneCx *cx, const Turn *a, const Turn *b) {
    if (a->turn != b->turn) return a->turn - b->turn;
    int c = compare_for_dropping(cx, &a->maker->cands.items[a->number], &b->maker->cands.items[b->number]);
    return c ? c : a->maker > b->maker ? -1 : a->maker < b->maker;
}

/* Tries those before `end` again until nothing changes. How many are still undecided. */
static uint32_t drop_undecided(const Turn *turns, uint32_t end) {
    uint32_t open;
    bool progress;
    do {
        open = 0;
        progress = false;
        for (uint32_t i = 0; i < end; i++) {
            if (!turns[i].maker->cands.items[turns[i].number].undecided) continue;
            if (drop_if_implied(turns[i].maker, turns[i].number)) progress = true;
            else open += turns[i].maker->cands.items[turns[i].number].undecided;
        }
    } while (open && progress);
    return open;
}

/* Largest first: of two that follow from each other the simpler one stays. What goes on for ever may come to an end once
 * others are left out, so these are tried again. False: some never can be told. */
static bool drop_implied(Group *g) {
    OneCx *cx = g->makers[0].cx;
    ONE_VEC(Turn) turns = {0};
    for (uint32_t i = 0; i < g->count; i++)
        for (uint32_t c = 0; c < g->makers[i].cands.count; c++) {
            Maker *k = &g->makers[i];
            /* A protocol's own Self conformance was excluded before these trials. Never put it back. */
            if (k->cands.items[c].dropped) continue;
            Turn t = {k, c, turn(k, k->solved, &k->cands.items[c].req)};
            uint32_t at = turns.count;
            *ONE_PUSH(cx->scratch, &turns) = t;
            for (; at && compare_turns(cx, &t, &turns.items[at - 1]) < 0; at--) turns.items[at] = turns.items[at - 1];
            turns.items[at] = t;
        }
    uint32_t open = 0;
    for (uint32_t i = 0; i < turns.count; i++)
        if (drop_if_implied(turns.items[i].maker, turns.items[i].number)) open = drop_undecided(turns.items, i);
        else open += turns.items[i].maker->cands.items[turns.items[i].number].undecided;
    return !open;
}

/* ---- Output ---- */

/* `A == B, A == C` is written as `A == B, B == C`; the subject is the representative of its class, so the members of a
 * class stand together after sorting. */
static void add_chains(Maker *k, const GenReq *reqs, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        GenReq r = reqs[i];
        bool linked = i && (r.kind == GEN_SAME_TYPE || r.kind == GEN_SAME_SHAPE) && reqs[i - 1].kind == r.kind &&
                      ty_is_param_like(r.type);
        if (linked && reqs[i - 1].subject == r.subject) r.subject = reqs[i - 1].type;
        *ONE_PUSH(k->cx->scratch, &k->out) = r;
    }
}

static void write_out(Maker *k) {
    TyMachine *m = k->solved;
    ONE_VEC(GenReq) list = {0};
    for (uint32_t i = 0; i < k->cands.count; i++) {
        GenReq r = k->cands.items[i].req;
        if (k->cands.items[i].dropped) continue;
        if (r.kind == GEN_SAME_TYPE && ty_is_param_like(r.type)) {
            const Ty *whole = ty_reduce_in(k->cx, r.subject, m);
            if (!ty_is_param_like(whole)) {             /* of a concrete class each member is said to be that type */
                r.subject = r.type;
                r.type = whole;
            }
        }
        *ONE_PUSH(k->cx->scratch, &list) = r;
    }
    /* Elsewhere than in a protocol they only repeat what the protocol says. */
    for (uint32_t i = 0; k->self && i < k->inverses.count; i++) *ONE_PUSH(k->cx->scratch, &list) = k->inverses.items[i];
    sort_reqs(k->cx, list.items, list.count);
    add_chains(k, list.items, list.count);
    sort_reqs(k->cx, k->out.items, k->out.count);
}

/* ---- ~Copyable and ~Escapable ---- */

/* The parameter is copyable after all, because of what it conforms to or is equal to. */
static bool regains(Maker *k, TyMachine *m, uint32_t number, bool escapable) {
    const Ty *t = ty_reduce_in(k->cx, param_at(k, number), m);
    /* A same-type requirement can name a concrete wrapper whose conformance
     * still depends on another parameter, as in Value == T? with T: ~Copyable. */
    if (!ty_is_param_like(t)) {
        const Dcl *marker = dcl_known(k->cx, escapable ? DCL_K_ESCAPABLE : DCL_K_COPYABLE);
        const Conf *conf;
        return marker && ty_conforms_in(k->cx, t, marker, m, &conf) == TY_YES;
    }
    if (ty_machine_copyable(k->cx, m, t, escapable)) return true;
    for (uint32_t i = 0; i < k->param_count; i++)
        if (!(escapable ? k->params[i].not_escapable : k->params[i].not_copyable) &&
            ty_reduce_in(k->cx, param_at(k, i), m) == t)
            return true;
    return false;
}

static void settle_params(Maker *k) {
    TyMachine *m = k->solved;
    GenParam *settled = ONE_NEW_N(k->cx->scratch, GenParam, k->param_count + 1);
    for (uint32_t i = 0; i < k->param_count; i++) {
        settled[i] = k->params[i];
        if (settled[i].not_copyable) settled[i].not_copyable = !regains(k, m, i, false);
        if (settled[i].not_escapable) settled[i].not_escapable = !regains(k, m, i, true);
    }
    k->params = settled;
}

/* ---- Everything ---- */

/* Takes the inverses out of the requirements: on parameters they are flags.
 * An explicit `: Copyable` or `: Escapable` on a parameter clears an inherited inverse. */
static bool split(Maker *k, const GenReq *reqs, uint32_t count, GenReq *rest, uint32_t *rest_count) {
    bool *regain_copy = k->param_count ? ONE_NEW_N(k->cx->scratch, bool, k->param_count) : NULL;
    bool *regain_esc = k->param_count ? ONE_NEW_N(k->cx->scratch, bool, k->param_count) : NULL;
    GenSig s = {.depth_counts = k->depth_counts, .depth_count = k->depth_count};
    for (uint32_t i = 0; i < count; i++) {
        const GenReq *r = &reqs[i];
        if (!can_be_told(k->cx, r)) return false;
        if (r->kind == GEN_CONFORMS && is_implicit(k->cx, r->proto) && r->subject->kind != TY_ASSOC) {
            if (r->subject->kind == TY_PARAM) {
                uint32_t p = ty_param_index(&s, r->subject->as.param.depth, r->subject->as.param.index);
                if (p != UINT32_MAX && p < k->param_count) {
                    regain_copy[p] |= dcl_is_known(k->cx, r->proto, DCL_K_COPYABLE);
                    regain_esc[p] |= dcl_is_known(k->cx, r->proto, DCL_K_ESCAPABLE);
                }
            }
            continue;
        }
        if (r->kind != GEN_INVERSE) {
            rest[(*rest_count)++] = *r;
        } else if (r->subject->kind != TY_PARAM) {
            *ONE_PUSH(k->cx->scratch, &k->inverses) = *r;
        } else {
            uint32_t p = ty_param_index(&s, r->subject->as.param.depth, r->subject->as.param.index);
            if (p == UINT32_MAX) return false;
            k->params[p].not_copyable |= dcl_is_known(k->cx, r->proto, DCL_K_COPYABLE);
            k->params[p].not_escapable |= dcl_is_known(k->cx, r->proto, DCL_K_ESCAPABLE);
        }
    }
    for (uint32_t p = 0; p < k->param_count; p++) {
        if (regain_copy[p]) k->params[p].not_copyable = false;
        if (regain_esc[p]) k->params[p].not_escapable = false;
    }
    return true;
}

static const GenSig *finish(Maker *k) {
    GenSig s = {.depth_counts = k->depth_counts, .depth_count = k->depth_count, .params = k->params,
                .param_count = k->param_count, .reqs = k->out.items, .req_count = k->out.count};
    const GenSig *sig = ty_intern_sig(k->cx, &s);
    TySigNode *n = (TySigNode *)(uintptr_t)sig;
    n->minimal |= !k->self || k->bare;
    if (n->machine) return sig;
    TyMachine *m = solve(k, ty_table(k->cx)->arena, sig, sig->reqs, sig->req_count);
    if (!m) return NULL;
    m->sig = sig;
    m->confs.count = 0;                 /* were for this file only */
    n->machine = m;
    return sig;
}

/* Sets up everything up to the candidates. */
static bool begin(Maker *k, const GenReq *reqs, uint32_t count) {
    const GenParam *given = k->params;
    k->params = ONE_NEW_N(k->cx->scratch, GenParam, k->param_count + 1);
    if (k->param_count) memcpy(k->params, given, k->param_count * sizeof *given);
    GenReq *rest = ONE_NEW_N(k->cx->scratch, GenReq, count + 1);
    uint32_t rest_count = 0;
    if (!split(k, reqs, count, rest, &rest_count)) return false;
    k->bare = bare_proto(k, reqs, count, true);
    k->solved = solve(k, k->cx->scratch, NULL, rest, rest_count);
    if (!k->solved && !k->bare && (k->bare = bare_proto(k, reqs, count, false)))
        k->solved = solve(k, k->cx->scratch, NULL, rest, rest_count);
    if (!k->self) k->self = k->bare;
    if (!k->solved) return false;
    k->asked = rest;
    k->asked_count = rest_count;
    add_confs(k, k->solved);
    add_derived_confs(k, k->solved, rest, rest_count);
    for (uint32_t i = 0; i < rest_count; i++)
        if (rest[i].kind == GEN_CONFORMS && is_implicit(k->cx, rest[i].proto)) add_copyable(k, &rest[i]);
    add_props(k, k->solved);
    add_rules(k, k->solved);
    add_shapes(k, k->solved);
    find_islands(k);
    return true;
}

static const GenSig *end(Maker *k) {
    settle_params(k);
    write_out(k);
    return finish(k);
}

const GenSig *ty_sig(OneCx *cx, const uint32_t *depth_counts, uint32_t depth_count, const GenParam *params,
                     const GenReq *reqs, uint32_t req_count) {
    Maker k = {.cx = cx, .depth_counts = depth_counts, .depth_count = depth_count};
    Group alone = {&k, 1};
    k.group = &alone;
    for (uint32_t i = 0; i < depth_count; i++) k.param_count += depth_counts[i];
    GenSig asked = {.depth_counts = depth_counts, .depth_count = depth_count, .params = params,
                    .param_count = k.param_count, .reqs = reqs, .req_count = req_count};
    const GenSig *known = ty_find_sig(cx, &asked);
    const TySigNode *node = (const TySigNode *)(const void *)known;
    if (known && node->machine && node->minimal) return known;
    k.params = (GenParam *)(uintptr_t)params;           /* copied before anything is changed */
    if (!begin(&k, reqs, req_count)) return NULL;
    return drop_implied(&alone) ? end(&k) : NULL;
}

/* `Self: P` says nothing in P. It comes up where P says that Self is the same as something that has to be a P. */
static void drop_itself(Maker *k, const Dcl *proto) {
    for (uint32_t i = 0; i < k->cands.count; i++) {
        const GenReq *r = &k->cands.items[i].req;
        if (r->kind == GEN_CONFORMS && r->proto == proto && r->subject->kind == TY_PARAM) k->cands.items[i].dropped = true;
    }
}

const GenSig *ty_req_sig(OneCx *cx, const Dcl *proto) {
    static const uint32_t one = 1;
    static GenParam copyable = {.is_pack = false};
    TyProto *p = ty_proto(cx, proto);
    if (!p || p->demands) return p ? p->demands : NULL;
    const TyGroup alone = {&proto, 1}, *circle = p->group ? p->group : &alone;
    Group g = {ONE_NEW_N(cx->scratch, Maker, circle->count), circle->count};
    for (uint32_t i = 0; i < g.count; i++) {
        TyProto *member = ty_proto(cx, circle->protos[i]);
        if (!member) return NULL;
        g.makers[i] = (Maker){.cx = cx, .group = &g, .depth_counts = &one, .depth_count = 1, .param_count = 1,
                              .params = &copyable, .self = member};
        if (!begin(&g.makers[i], member->reqs, member->req_count)) return NULL;
        drop_itself(&g.makers[i], circle->protos[i]);
    }
    if (!drop_implied(&g)) return NULL;
    for (uint32_t i = 0; i < g.count; i++) g.makers[i].self->demands = end(&g.makers[i]);
    return p->demands;
}

TyMachine *ty_machine(const GenSig *sig) { return sig ? ((const TySigNode *)(const void *)sig)->machine : NULL; }
