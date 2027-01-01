/*
 * ty_subst.c: rebuilding types: replacing generic parameters, expanding packs, replacing opened types.
 */
#include "ty_table.h"

/* ---- Rebuilding ---- */

static void map_into(OneCx *cx, TyMapper *m, const Ty *t, TyVec *out) {
    if (t->kind == TY_PACK_EXPANSION && m->expand && (t->flags & m->mask)) m->expand(cx, m, t, out);
    else *ONE_PUSH(cx->scratch, out) = ty_map(cx, m, t);
}

static const Ty *map_nominal(OneCx *cx, TyMapper *m, const Ty *t) {
    TyVec args = {0};
    for (uint32_t i = 0; i < t->as.nominal.arg_count; i++)
        *ONE_PUSH(cx->scratch, &args) = ty_map(cx, m, t->as.nominal.args[i]);
    return ty_nominal(cx, t->as.nominal.decl, args.items, args.count);
}

/* The label of an expansion goes to the first of the elements that take its place. */
static const Ty *map_tuple(OneCx *cx, TyMapper *m, const Ty *t) {
    ONE_VEC(TyElem) elems = {0};
    for (uint32_t i = 0; i < t->as.tuple.count; i++) {
        TyVec types = {0};
        map_into(cx, m, t->as.tuple.elems[i].type, &types);
        for (uint32_t k = 0; k < types.count; k++) {
            TyElem e = {k ? sv_empty() : t->as.tuple.elems[i].label, types.items[k]};
            *ONE_PUSH(cx->scratch, &elems) = e;
        }
    }
    return ty_tuple(cx, elems.items, elems.count);
}

static const Ty *map_func(OneCx *cx, TyMapper *m, const Ty *t) {
    TyFunc f = t->as.func;
    ONE_VEC(TyParam) params = {0};
    for (uint32_t i = 0; i < f.param_count; i++) {
        TyVec types = {0};
        map_into(cx, m, f.params[i].type, &types);
        for (uint32_t k = 0; k < types.count; k++) {
            TyParam p = f.params[i];
            p.type = types.items[k];
            *ONE_PUSH(cx->scratch, &params) = p;
        }
    }
    f.params = params.items;
    f.param_count = params.count;
    f.result = ty_map(cx, m, f.result);
    if (f.thrown) f.thrown = ty_map(cx, m, f.thrown);
    if (f.global_actor) f.global_actor = ty_map(cx, m, f.global_actor);
    return ty_func(cx, &f);
}

static const IrSlotTy *map_slots(OneCx *cx, TyMapper *m, const IrSlotTy *slots, uint32_t count) {
    IrSlotTy *out = ONE_NEW_N(cx->scratch, IrSlotTy, count + 1);
    for (uint32_t i = 0; i < count; i++) {
        out[i] = slots[i];
        out[i].ty = ty_map(cx, m, slots[i].ty);
    }
    return out;
}

/* A function value: its parameters are bound outside, so they are replaced like all others. The conventions stay. One with
 * generics of its own binds every parameter in it: nothing from outside is to be done there. */
static const Ty *map_lfunc(OneCx *cx, TyMapper *m, const Ty *t) {
    IrSig s = *t->as.lfunc;
    if (s.generics && !m->inside_lfunc && (m->mask & (TY_HAS_PARAM | TY_HAS_ASSOC | TY_HAS_PACK))) return t;
    s.params = map_slots(cx, m, s.params, s.param_count);
    s.results = map_slots(cx, m, s.results, s.result_count);
    s.yields = map_slots(cx, m, s.yields, s.yield_count);
    if (s.error) s.error = map_slots(cx, m, s.error, 1);
    return ty_lfunc(cx, ir_sig(cx, &s));
}

static const Ty *map_exist(OneCx *cx, TyMapper *m, const Ty *t) {
    if (t->as.exist.inverses) return t;
    GenReq *reqs = ONE_NEW_N(cx->scratch, GenReq, t->as.exist.req_count + 1);
    for (uint32_t i = 0; i < t->as.exist.req_count; i++) {
        reqs[i] = t->as.exist.reqs[i];
        reqs[i].type = ty_map(cx, m, reqs[i].type);
        if (!ty_known(reqs[i].type)) return ty_unknown(cx);
    }
    const Ty *super = t->as.exist.superclass ? ty_map(cx, m, t->as.exist.superclass) : NULL;
    return ty_exist(cx, t->as.exist.protos, t->as.exist.proto_count, super, t->as.exist.any_object, reqs,
                    t->as.exist.req_count);
}

static const Ty *map_opaque(OneCx *cx, TyMapper *m, const Ty *t) {
    const Substs *old = t->as.opaque.subs;
    if (!old) return t;
    TyVec types = {0};
    for (uint32_t i = 0; i < old->sig->param_count; i++) *ONE_PUSH(cx->scratch, &types) = ty_map(cx, m, old->types[i]);
    if (!memcmp(types.items, old->types, types.count * sizeof *types.items)) return t;
    const Substs *subs = ty_substs_in(cx, old->sig, types.items, m->env);
    return subs ? ty_opaque(cx, t->as.opaque.owner, t->as.opaque.index, subs) : ty_unknown(cx);
}

static const Ty *map_pack(OneCx *cx, TyMapper *m, const Ty *t) {
    TyVec elems = {0};
    for (uint32_t i = 0; i < t->as.pack.count; i++) map_into(cx, m, t->as.pack.elems[i], &elems);
    return ty_pack(cx, elems.items, elems.count);
}

static const Ty *map_metatype(OneCx *cx, TyMapper *m, const Ty *t) {
    const Ty *inner = ty_map(cx, m, t->as.inner);
    const Ty *r = t->kind == TY_METATYPE ? ty_metatype_exact(cx, inner) : ty_metatype(cx, inner);
    return t->meta ? ty_metatype_as(cx, r, t->meta) : r;
}

const Ty *ty_map_parts(OneCx *cx, TyMapper *m, const Ty *t) {
    switch (t->kind) {
    case TY_NOMINAL: return map_nominal(cx, m, t);
    case TY_TUPLE: return map_tuple(cx, m, t);
    case TY_FUNC: return map_func(cx, m, t);
    case TY_LFUNC: return map_lfunc(cx, m, t);
    case TY_METATYPE: case TY_EXIST_META: return map_metatype(cx, m, t);
    case TY_EXIST: return map_exist(cx, m, t);
    case TY_ASSOC: {
        const Ty *base = ty_map(cx, m, t->as.assoc.base);
        return base == t->as.assoc.base ? t : ty_assoc_in(cx, base, t->as.assoc.assoc, m->env);
    }
    case TY_OPAQUE: return map_opaque(cx, m, t);
    case TY_OPENED: return ty_opened(cx, t->as.opened.id, ty_map(cx, m, t->as.opened.exist));
    case TY_PACK: return map_pack(cx, m, t);
    case TY_PACK_EXPANSION:
        return ty_pack_expansion_over(cx, ty_map(cx, m, t->as.inner), t->as.repeat_pack ? ty_map(cx, m, t->as.repeat_pack) : NULL);
    case TY_SELF: return ty_dynamic_self(cx, ty_map(cx, m, t->as.inner));
    case TY_REF: return ty_ref(cx, t->as.ref.kind, ty_map(cx, m, t->as.ref.type));
    case TY_ERROR_BOX: return ty_error_box(cx, ty_map(cx, m, t->as.inner));
    case TY_BLOCK_STORAGE: return ty_block_storage(cx, ty_map(cx, m, t->as.inner));
    case TY_UNKNOWN: case TY_BUILTIN: case TY_PARAM: case TY_INTEGER: case TY_PACK_ELEMENT: case TY_KIND_COUNT: break;
    }
    return t;
}

typedef struct Seen { const Ty *from, *to; } Seen;

const Ty *ty_map(OneCx *cx, TyMapper *m, const Ty *t) {
    /* The pack of a PACK_ELEMENT is not among its flags: the element is no parameter. */
    if (!(t->flags & m->mask)) return t;
    if (++m->steps > TY_MAP_KEEPS) {
        uint32_t at = 0;
        for (const Seen *s; (s = ty_map_next(&m->seen, t->id + 1u, &at)); )
            if (s->from == t) return s->to;
    }
    const Ty *r = m->leaf(cx, m, t);
    if (!r) r = ty_map_parts(cx, m, t);
    if (m->steps > TY_MAP_KEEPS) {
        Seen *s = ONE_NEW(cx->scratch, Seen);
        *s = (Seen){t, r};
        ty_map_add(cx->scratch, &m->seen, t->id + 1u, s);
    }
    return r;
}

/* ---- Replacing parameters ---- */

typedef struct SubstMapper {
    TyMapper map;
    const GenSig *sig;
    const Ty *const *types;
    const Substs *subs;             /* NULL: the conformances have to be looked up */
    bool in_pack;                   /* a pattern is being expanded: ... */
    uint32_t at;                    /* ... this element */
} SubstMapper;

static const Ty *replacement(const SubstMapper *s, const Ty *param) {
    uint32_t i = ty_param_index(s->sig, param->as.param.depth, param->as.param.index);
    return i == UINT32_MAX ? param : s->types[i];
}

/* The element of a pack that the expansion is at. An element that is an expansion itself gives its pattern. */
static const Ty *element(OneCx *cx, const Ty *pack, uint32_t at) {
    if (pack->kind != TY_PACK || at >= pack->as.pack.count) return pack->kind == TY_PACK ? ty_unknown(cx) : pack;
    const Ty *e = pack->as.pack.elems[at];
    return e->kind == TY_PACK_EXPANSION ? e->as.inner : e;
}

/* `base.Name` with the conformance that the substitutions carry for `base`, if they carry one. */
static const Ty *subst_assoc(OneCx *cx, SubstMapper *s, const Ty *t) {
    const Ty *old = t->as.assoc.base, *base = ty_map(cx, &s->map, old);
    const Dcl *assoc = t->as.assoc.assoc;
    if (base == old && s->map.env == NULL) return t;
    if (!ty_known(base)) return ty_unknown(cx);
    if (ty_is_param_like(base) || base->kind == TY_PACK || !s->subs || s->in_pack) return ty_assoc_in(cx, base, assoc, s->map.env);
    uint32_t conf = 0;
    for (uint32_t i = 0; i < s->sig->req_count; i++) {
        const GenReq *r = &s->sig->reqs[i];
        if (r->kind != GEN_CONFORMS) continue;
        const Conf *c = s->subs->confs[conf++];
        const TyProto *have = r->subject == old ? ty_proto_now(cx, r->proto) : NULL;
        const TyProto *want = have ? ty_proto_now(cx, assoc->parent) : NULL;
        if (want && ty_proto_inherits(have, want) && c->type == base)
            return ty_witness_type_in(cx, c, assoc, s->map.env);
    }
    return ty_assoc_in(cx, base, assoc, s->map.env);
}

static const Ty *subst_leaf(OneCx *cx, TyMapper *m, const Ty *t) {
    SubstMapper *s = (SubstMapper *)(void *)m;
    if (t->kind == TY_ASSOC) return subst_assoc(cx, s, t);
    if (t->kind == TY_PARAM) {
        const Ty *r = replacement(s, t);
        return s->in_pack && t->as.param.is_pack ? element(cx, r, s->at) : r;
    }
    if (t->kind != TY_PACK_ELEMENT) return NULL;
    const Ty *pack = replacement(s, t->as.pack_element.pack);
    if (pack->kind == TY_PACK && pack->as.pack.count == 1) pack = pack->as.pack.elems[0];
    if (pack->kind == TY_PACK_EXPANSION) pack = pack->as.inner;
    return ty_pack_element(cx, t->as.pack_element.id, pack);    /* unknown unless it is a parameter pack */
}

typedef struct PackFinder { TyMapper map; const SubstMapper *s; const Ty *found; bool unequal; } PackFinder;

static const Ty *find_pack(OneCx *cx, TyMapper *m, const Ty *t) {
    PackFinder *f = (PackFinder *)(void *)m;
    if (t->kind == TY_PACK_EXPANSION) return t;     /* has packs of its own */
    if (t->kind == TY_ASSOC) {
        find_pack(cx, m, ty_head(t));
        return t;
    }
    if (t->kind != TY_PARAM || !t->as.param.is_pack) return NULL;
    const Ty *r = replacement(f->s, t);
    if (r->kind != TY_PACK) return t;
    f->unequal |= f->found && f->found->as.pack.count != r->as.pack.count;
    f->found = r;
    return t;
}

static bool is_open_at(const Ty *pack, uint32_t at) {
    return pack->as.pack.elems[at]->kind == TY_PACK_EXPANSION;
}

static void subst_expansion(OneCx *cx, TyMapper *m, const Ty *t, TyVec *out) {
    SubstMapper inner = *(SubstMapper *)(void *)m;
    PackFinder f = {.map = {.leaf = find_pack, .mask = TY_HAS_PACK}, .s = &inner};
    ty_map(cx, &f.map, t->as.inner);
    if (t->as.repeat_pack) ty_map(cx, &f.map, t->as.repeat_pack);
    if (f.unequal) {
        *ONE_PUSH(cx->scratch, out) = ty_unknown(cx);
        return;
    }
    if (!f.found) {                                 /* the packs in it are not replaced */
        *ONE_PUSH(cx->scratch, out) = ty_map_parts(cx, m, t);
        return;
    }
    inner.in_pack = true;
    for (inner.at = 0; inner.at < f.found->as.pack.count; inner.at++) {
        inner.map.steps = 0;                        /* the next element gives other types */
        memset(&inner.map.seen, 0, sizeof inner.map.seen);
        const Ty *e = ty_map(cx, &inner.map, t->as.inner);
        const Ty *item = f.found->as.pack.elems[inner.at];
        *ONE_PUSH(cx->scratch, out) = is_open_at(f.found, inner.at)
            ? ty_pack_expansion_over(cx, e, item->as.repeat_pack ? item->as.repeat_pack : ty_first_pack(item->as.inner)) : e;
    }
}

enum { SUBST_MASK = TY_HAS_PARAM | TY_HAS_ASSOC | TY_HAS_PACK_ELEMENT };

static const Ty *subst_types(OneCx *cx, const Ty *t, const GenSig *sig, const Ty *const *types, const Substs *subs,
                             TyMachine *env) {
    SubstMapper s = {.map = {.leaf = subst_leaf, .expand = subst_expansion, .mask = SUBST_MASK, .env = env},
                     .sig = sig, .types = types, .subs = subs};
    return ty_map(cx, &s.map, t);
}

const Ty *ty_subst_types_in(OneCx *cx, const Ty *t, const GenSig *sig, const Ty *const *types, TyMachine *env) {
    return subst_types(cx, t, sig, types, NULL, env);
}

typedef struct Answer { const Ty *t; const void *how, *in; const Ty *result; } Answer;

/* Answers under a finished signature are kept; those in the middle of working one out are not. */
static const Ty *known_answer(const TyMap *map, uint64_t h, const Ty *t, const void *how, const void *in) {
    uint32_t at = 0;
    for (const Answer *a; (a = ty_map_next(map, h, &at)); )
        if (a->t == t && a->how == how && a->in == in) return a->result;
    return NULL;
}

static void keep_answer(OneCx *cx, TyMap *map, uint64_t h, Answer a) {
    if (!ty_known(a.result)) return;                /* it may be known later */
    Arena *arena = ty_table(cx)->arena;
    Answer *kept = ONE_NEW(arena, Answer);
    *kept = a;
    ty_map_add(arena, map, h, kept);
}

const Ty *ty_subst_in(OneCx *cx, const Ty *t, const Substs *subs, TyMachine *env) {
    if (!subs || !(t->flags & SUBST_MASK)) return t;
    if (env && !env->sig) return subst_types(cx, t, subs->sig, subs->types, subs, env);
    TyMap *map = &ty_table(cx)->substituted;
    const GenSig *in = env ? env->sig : NULL;
    uint64_t h = ty_mix_ptr(ty_mix_ptr(ty_mix_ptr(5, t), subs), in);
    const Ty *r = known_answer(map, h, t, subs, in);
    if (r) return r;
    r = subst_types(cx, t, subs->sig, subs->types, subs, env);
    keep_answer(cx, map, h, (Answer){t, subs, in, r});
    return r;
}

const Ty *ty_subst(OneCx *cx, const Ty *t, const Substs *subs, const GenSig *in) {
    return ty_subst_in(cx, t, subs, ty_machine(in));
}

const Ty *ty_reduce(OneCx *cx, const Ty *t, const GenSig *sig) {
    TyMachine *m = ty_machine(sig);
    if (!(t->flags & (TY_HAS_ASSOC | TY_HAS_PARAM))) return t;
    if (!(t->flags & TY_HAS_ASSOC) && (!m || m->reduces_nothing)) return t;
    TyMap *map = &ty_table(cx)->reduced;
    uint64_t h = ty_mix_ptr(ty_mix_ptr(6, t), sig);
    const Ty *r = known_answer(map, h, t, NULL, sig);
    if (r) return r;
    r = ty_reduce_in(cx, t, m);
    keep_answer(cx, map, h, (Answer){t, NULL, sig, r});
    return r;
}

/* ---- Opened types ---- */

typedef struct OpenedMapper { TyMapper map; uint32_t id; const Ty *by; } OpenedMapper;

static const Ty *replace_opened(OneCx *cx, TyMapper *m, const Ty *t) {
    const OpenedMapper *o = (const OpenedMapper *)(const void *)m;
    (void)cx;
    return t->kind == TY_OPENED && t->as.opened.id == o->id ? o->by : NULL;
}

const Ty *ty_replace_opened_in(OneCx *cx, const Ty *t, uint32_t opened_id, const Ty *by, const GenSig *in) {
    OpenedMapper m = {.map = {.leaf = replace_opened, .mask = TY_HAS_OPENED, .env = ty_machine(in)}, .id = opened_id, .by = by};
    return ty_map(cx, &m.map, t);
}

const Ty *ty_replace_opened(OneCx *cx, const Ty *t, uint32_t opened_id, const Ty *by) {
    return ty_replace_opened_in(cx, t, opened_id, by, NULL);
}

static const Ty *close_opened(OneCx *cx, TyMapper *m, const Ty *t) {
    const OpenedMapper *o = (const OpenedMapper *)(const void *)m;
    if (t->kind == TY_OPENED && t->as.opened.id == o->id) return t->as.opened.exist;
    if (t->kind == TY_ASSOC) {
        const Ty *head = ty_head(t);
        return head->kind == TY_OPENED && head->as.opened.id == o->id ? ty_unknown(cx) : NULL;
    }
    if (t->kind != TY_METATYPE || !(t->flags & TY_HAS_OPENED)) return NULL;
    const Ty *inner = close_opened(cx, m, t->as.inner);
    return inner ? ty_metatype(cx, inner) : NULL;
}

const Ty *ty_close_opened(OneCx *cx, const Ty *t, uint32_t opened_id) {
    OpenedMapper m = {.map = {.leaf = close_opened, .mask = TY_HAS_OPENED}, .id = opened_id};
    return ty_map(cx, &m.map, t);
}

/* ---- Substitutions ---- */

const Substs *ty_substs_in(OneCx *cx, const GenSig *sig, const Ty *const *types, TyMachine *env) {
    if (!sig) return NULL;
    const Ty **reduced = ONE_NEW_N(cx->scratch, const Ty *, sig->param_count + 1);
    const Conf **confs = ONE_NEW_N(cx->scratch, const Conf *, sig->conf_count + 1);
    uint32_t n = 0;
    for (uint32_t i = 0; i < sig->param_count; i++) {
        if (!types[i] || !ty_known(types[i])) return NULL;
        reduced[i] = ty_reduce_in(cx, types[i], env);
        if (!ty_known(reduced[i])) return NULL;
    }
    for (uint32_t i = 0; i < sig->req_count; i++) {
        const GenReq *r = &sig->reqs[i];
        if (r->kind != GEN_CONFORMS) continue;
        const Ty *t = ty_subst_types_in(cx, r->subject, sig, reduced, env);
        if (!ty_known(t)) return NULL;
        /* Without a witness table it makes no difference, and the checker lets some of them pass with a warning. */
        if (ty_conforms_in(cx, t, r->proto, env, &confs[n]) != TY_YES) {
            if (!(r->proto->flags & DCL_F_MARKER)) return NULL;
            confs[n] = ty_simple_conf(cx, CONF_MARKER, t, r->proto);
        }
        n++;
    }
    return ty_substs_with(cx, sig, reduced, confs);
}

const Substs *ty_substs(OneCx *cx, const GenSig *sig, const Ty *const *types, const GenSig *in) {
    return ty_substs_in(cx, sig, types, ty_machine(in));
}

const Substs *ty_substs_identity(OneCx *cx, const GenSig *sig) {
    if (!sig) return NULL;
    TyVec types = {0};
    for (uint32_t d = 0, p = 0; d < sig->depth_count; d++)
        for (uint32_t i = 0; i < sig->depth_counts[d]; i++, p++) {
            const Ty *t = ty_reduce(cx, ty_param(cx, d, i, sig->params[p].is_pack), sig);
            if (sig->params[p].is_pack && t->kind != TY_PACK) {
                t = ty_pack_expansion(cx, t);
                t = ty_pack(cx, &t, 1);
            }
            *ONE_PUSH(cx->scratch, &types) = t;
        }
    return ty_substs(cx, sig, types.items, sig);
}

const Substs *ty_substs_plain(OneCx *cx, const Ty *const *types, uint32_t count) {
    GenParam *params = ONE_NEW_N(cx->scratch, GenParam, count + 1);
    const GenSig *sig = ty_sig(cx, &count, 1, params, NULL, 0);
    return ty_substs_with(cx, sig, types, NULL);
}

const Substs *ty_substs_compose(OneCx *cx, const Substs *inner, const Substs *outer, const GenSig *in) {
    if (!inner || !outer) return inner;
    const Ty **types = ONE_NEW_N(cx->scratch, const Ty *, inner->sig->param_count + 1);
    const Conf **confs = ONE_NEW_N(cx->scratch, const Conf *, inner->sig->conf_count + 1);
    for (uint32_t i = 0; i < inner->sig->param_count; i++) types[i] = ty_subst(cx, inner->types[i], outer, in);
    for (uint32_t i = 0; i < inner->sig->conf_count; i++)
        if (!(confs[i] = ty_subst_conf(cx, inner->confs[i], outer, in))) return NULL;
    return ty_substs_with(cx, inner->sig, types, confs);
}

/* The witness is expressed in a different environment from the requirement.
 * Its outer parameters belong to the conformance, followed by the method's
 * own parameters. Self in the application is already bound by the conformance.
 * Preserve the exact tables supplied by both environments when composing. */
bool ty_witness_substs(OneCx *cx, const Conf *self, const DclWitness *w,
                       const Substs *application, const Substs **out) {
    *out = NULL;
    if (!self || self->kind != CONF_CONCRETE || !self->stated || !w || !w->decl) return false;
    const Substs *outer = self->subs;
    if ((outer ? outer->sig : NULL) != self->stated->sig) return false;
    if (application && (!application->sig || !application->sig->param_count ||
        !application->types || application->types[0] != self->type)) return false;
    const uint32_t prefix = outer ? outer->sig->param_count : 0;
    const uint32_t own = application ? application->sig->param_count - 1u : 0;
    const GenSig *sig = w->sig;
    if ((sig ? sig->param_count : 0) != prefix + own) return false;
    const Substs *inputs[] = {outer, application};
    for (uint32_t i = 0; i < 2; i++) {
        const Substs *s = inputs[i];
        if (!s) continue;
        if ((s->sig->param_count && !s->types) || (s->sig->conf_count && !s->confs)) return false;
        for (uint32_t j = 0; j < s->sig->conf_count; j++)
            if (!s->confs[j]) return false;
    }
    if (!w->subs) return true;
    if (!w->subs->sig || (w->subs->sig->param_count && !w->subs->types) ||
        (w->subs->sig->conf_count && !w->subs->confs)) return false;
    const Substs *bindings = NULL;
    if (sig) {
        const Ty **types = ONE_NEW_N(cx->scratch, const Ty *, sig->param_count + 1u);
        const Conf **confs = ONE_NEW_N(cx->scratch, const Conf *, sig->conf_count + 1u);
        for (uint32_t p = 0; p < sig->param_count; p++) {
            types[p] = p < prefix ? outer->types[p] : application->types[1u + p - prefix];
            if (!types[p] || !ty_known(types[p]) || ty_is_dependent(types[p])) return false;
        }
        uint32_t n = 0;
        for (uint32_t r = 0; r < sig->req_count; r++) {
            const GenReq *req = &sig->reqs[r];
            if (req->kind != GEN_CONFORMS) continue;
            if (n == sig->conf_count) return false;
            const Ty *subject = ty_subst_types_in(cx, req->subject, sig, types, NULL);
            if (!ty_known(subject)) return false;
            const Conf *found = NULL;
            for (uint32_t i = 0; i < 2; i++) {
                const Substs *s = inputs[i];
                for (uint32_t j = 0; s && j < s->sig->conf_count; j++) {
                    const Conf *c = s->confs[j];
                    if (c->type != subject || c->proto != req->proto) continue;
                    if (found && found != c) return false;
                    found = c;
                }
            }
            if (!found && ty_conforms(cx, subject, req->proto, NULL, &found) != TY_YES) return false;
            confs[n++] = found;
        }
        if (n != sig->conf_count || !(bindings = ty_substs_with(cx, sig, types, confs))) return false;
    }
    for (uint32_t i = 0; i < w->subs->sig->param_count; i++)
        if (!w->subs->types[i]) return false;
    for (uint32_t i = 0; i < w->subs->sig->conf_count; i++)
        if (!w->subs->confs[i]) return false;
    *out = ty_substs_compose(cx, w->subs, bindings, NULL);
    return *out != NULL;
}

/* The conformance that `subs` carry for the subject of a requirement, or one that this inherits. */
static const Conf *carried_conf(OneCx *cx, const Ty *subject, const Dcl *proto, const Substs *subs) {
    const TyProto *want = ty_proto_now(cx, proto);
    uint32_t conf = 0;
    for (uint32_t i = 0; want && i < subs->sig->req_count; i++) {
        const GenReq *r = &subs->sig->reqs[i];
        if (r->kind != GEN_CONFORMS) continue;
        const Conf *c = subs->confs[conf++];
        if (r->subject != subject) continue;
        if (r->proto == proto) return c;
        const TyProto *have = ty_proto_now(cx, r->proto);
        const Conf *base = have && ty_proto_inherits(have, want) ? ty_base_conf(cx, c, proto) : NULL;
        if (base) return base;
    }
    return NULL;
}

const Conf *ty_subst_conf(OneCx *cx, const Conf *c, const Substs *subs, const GenSig *in) {
    if (!subs || !(c->flags & SUBST_MASK)) return c;
    const Ty *t = ty_subst(cx, c->type, subs, in);
    if (!ty_known(t)) return NULL;
    if (c->kind == CONF_ABSTRACT) {
        const Conf *carried = carried_conf(cx, c->type, c->proto, subs);
        if (carried && carried->type == t) return carried;
    }
    if (c->kind == CONF_CONCRETE && c->subs && !((const TyConfNode *)(const void *)c)->plain) {
        Conf n = *c;
        n.type = t;
        n.subs = ty_substs_compose(cx, c->subs, subs, in);
        return n.subs ? ty_intern_conf(cx, &n) : NULL;
    }
    if (c->kind == CONF_MARKER) return ty_simple_conf(cx, CONF_MARKER, t, c->proto);
    const Conf *found;
    return ty_conforms(cx, t, c->proto, in, &found) == TY_YES ? found : NULL;
}
