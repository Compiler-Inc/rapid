#include "abi_internal.h"
#include "sym.h"

/* A key is named in the callee, but the corresponding hidden word is
 * materialized using the caller's types and conformances. */
typedef struct {
    AbiGeneric *keys;
    const Ty **types;
    const Conf **confs;
    const Conf *implied_self;
    uint32_t count;
    uint32_t method_depth;   /* generic depths supplied by the conforming type, zero outside a witness thunk */
    const uint32_t *base;    /* flattened index of the first parameter of each depth */
    uint32_t *length;        /* for a pack parameter, the key of the length of its shape */
} Environment;

typedef struct { uint32_t parent, rank, key; } Shape;

static uint32_t shape_root(Shape *shapes, uint32_t i) {
    while (shapes[i].parent != i) {
        shapes[i].parent = shapes[shapes[i].parent].parent;
        i = shapes[i].parent;
    }
    return i;
}

static bool pack_index(const GenSig *g, const uint32_t *base, const Ty *t, uint32_t *index) {
    if (!ty_is(t, TY_PARAM) || !t->as.param.is_pack || t->as.param.depth >= g->depth_count ||
        t->as.param.index >= g->depth_counts[t->as.param.depth]) return false;
    *index = base[t->as.param.depth] + t->as.param.index;
    return g->params[*index].is_pack;
}

static void add_key(Environment *env, AbiArgKind kind, uint32_t index, const Ty *type,
                    const Ty *actual, const Conf *conf) {
    uint32_t k = env->count++;
    env->keys[k] = (AbiGeneric){.kind = kind, .index = index, .type = type,
                                .proto = conf ? conf->proto : NULL, .arg = UINT32_MAX};
    env->types[k] = actual;
    env->confs[k] = conf;
}

/* GenSig already supplies canonical requirement order. The metadata of a
 * nominal holds the same sequence, before any call-site recovery. */
static bool environment(AbiBuild *b, const Substs *values, Environment *env) {
    if (!values || !values->sig) return false;
    const GenSig *g = values->sig;
    if ((g->param_count && (!values->types || !g->params)) ||
        (g->conf_count && !values->confs) || (g->depth_count && !g->depth_counts) ||
        (g->req_count && !g->reqs) || g->conf_count > g->req_count) return false;
    uint32_t n = g->param_count, total = 0, capacity;
    if (!abi_add_u32(n, g->conf_count, &capacity)) return false;
    uint32_t *base = ONE_NEW_N(b->arena, uint32_t, g->depth_count);
    for (uint32_t d = 0; d < g->depth_count; ++d) {
        base[d] = total;
        if (!abi_add_u32(total, g->depth_counts[d], &total)) return false;
    }
    if (total != n) return false;
    env->base = base;
    env->length = ONE_NEW_N(b->arena, uint32_t, n);
    Shape *shapes = ONE_NEW_N(b->arena, Shape, n);
    for (uint32_t i = 0; i < n; ++i) {
        shapes[i] = (Shape){.parent = i, .key = UINT32_MAX};
        if (!ty_known(values->types[i]) || ty_is(values->types[i], TY_UNKNOWN)) return false;
        if (g->params[i].is_pack && (g->params[i].is_value ||
            !abi_add_u32(capacity, 1, &capacity))) return false;
    }
    for (uint32_t i = 0; i < g->req_count; ++i) {
        const GenReq *r = &g->reqs[i];
        if (r->kind != GEN_SAME_SHAPE) continue;
        uint32_t x, y;
        if (!pack_index(g, base, r->subject, &x) || !pack_index(g, base, r->type, &y)) return false;
        x = shape_root(shapes, x);
        y = shape_root(shapes, y);
        if (x == y) continue;
        if (shapes[x].rank < shapes[y].rank) shapes[x].parent = y;
        else {
            shapes[y].parent = x;
            if (shapes[x].rank == shapes[y].rank) ++shapes[x].rank;
        }
    }
    env->keys = ONE_NEW_N(b->arena, AbiGeneric, capacity);
    env->types = ONE_NEW_N(b->arena, const Ty *, capacity);
    env->confs = ONE_NEW_N(b->arena, const Conf *, capacity);
    /* Each distinct shape contributes one length before all type and value keys. */
    for (unsigned pass = 0; pass < 2; ++pass) {
        for (uint32_t d = 0; d < g->depth_count; ++d) {
            for (uint32_t j = 0; j < g->depth_counts[d]; ++j) {
                uint32_t i = base[d] + j;
                GenParam p = g->params[i];
                if (!pass && !p.is_pack) continue;
                const Ty *t = ty_param(b->cx, d, j, p.is_pack);
                const Ty *reduced = ty_reduce(b->cx, t, g);
                if (!ty_is(t, TY_PARAM) || !ty_known(reduced)) return false;
                if (reduced != t) continue;
                AbiArgKind kind = p.is_pack ? ABI_ARG_METADATA_PACK :
                                  p.is_value ? ABI_ARG_GENERIC_VALUE : ABI_ARG_METADATA;
                if (!pass) {
                    Shape *shape = &shapes[shape_root(shapes, i)];
                    if (shape->key != UINT32_MAX) continue;
                    shape->key = env->count;
                    kind = ABI_ARG_PACK_LENGTH;
                }
                add_key(env, kind, i, t, values->types[i], NULL);
            }
        }
    }
    for (uint32_t i = 0; i < n; ++i) env->length[i] = shapes[shape_root(shapes, i)].key;
    for (uint32_t i = 0; i < env->count; ++i) {
        AbiGeneric *key = &env->keys[i];
        if (key->kind != ABI_ARG_METADATA_PACK) continue;
        key->length_key = env->length[key->index];
        if (key->length_key == UINT32_MAX) return false;
    }
    uint32_t c = 0;
    for (uint32_t i = 0; i < g->req_count; ++i) {
        const GenReq *r = &g->reqs[i];
        if (r->kind != GEN_CONFORMS) continue;
        if (c >= g->conf_count || !r->proto || r->proto->kind != DCL_PROTOCOL ||
            !ty_known(r->subject)) return false;
        const Conf *conf = values->confs[c++];
        if (!conf || conf->proto != r->proto || !ty_known(conf->type)) return false;
        /* Objective-C finds the methods of its protocols by name. */
        if ((r->proto->flags & (DCL_F_MARKER | DCL_F_OBJC)) || conf->kind == CONF_MARKER) continue;
        bool pack = (r->subject->flags & TY_HAS_PACK) != 0;
        add_key(env, pack ? ABI_ARG_WITNESS_PACK : ABI_ARG_WITNESS, i, r->subject, conf->type, conf);
    }
    return c == g->conf_count;
}

/* Interning makes (type, protocol) an exact lookup key. Nominal declarations
 * tag visited nodes. */
typedef struct {
    const Ty *type;
    const Dcl *decl;
    uint32_t index;
} Entry;
typedef struct { Entry *items; size_t count, capacity; } Index;

static Entry *lookup(Index *map, Entry k) {
    size_t hash = ((uintptr_t)k.type >> 3) * UINT64_C(0x9e3779b97f4a7c15);
    hash ^= ((uintptr_t)k.decl >> 3) * UINT64_C(0xbf58476d1ce4e5b9);
    hash ^= hash >> 32;
    for (size_t i = hash;; ++i) {
        Entry *e = &map->items[i & (map->capacity - 1)];
        if (!e->type || (e->type == k.type && e->decl == k.decl)) return e;
    }
}

static bool insert(Arena *arena, Index *map, Entry k) {
    if (map->count >= map->capacity / 2) {
        Index old = *map;
        map->capacity = old.capacity ? old.capacity * 2 : 8;
        map->items = ONE_NEW_N(arena, Entry, map->capacity);
        for (size_t i = 0; i < old.capacity; ++i)
            if (old.items[i].type) *lookup(map, old.items[i]) = old.items[i];
    }
    Entry *dst = lookup(map, k);
    if (dst->type) return false;
    *dst = k;
    ++map->count;
    return true;
}

/* What an object or a metatype is of. Dynamic Self has the arguments of its class. */
static const Ty *self_type(const Ty *t) {
    if (ty_is(t, TY_METATYPE)) t = t->as.inner;
    return ty_is(t, TY_SELF) ? t->as.inner : t;
}

typedef struct Origin {
    const Ty *type;
    const struct Origin *parent;
    uint32_t arg, depth, slot;
    bool instance;
} Origin;
typedef ONE_VEC(const Origin *) Sources;

static void save_path(AbiBuild *b, AbiGeneric *key, const Origin *source, uint32_t slot) {
    uint32_t count = source->depth + 1;
    AbiStep *steps = ONE_NEW_N(b->arena, AbiStep, count);
    key->arg = source->arg;
    key->of_instance = source->instance;
    key->step_count = count;
    key->steps = steps;
    AbiStepKind kind = key->proto ? ABI_STEP_CONF_ARG : ABI_STEP_TYPE_ARG;
    for (const Origin *s = source; s; s = s->parent) {
        steps[s->depth] = (AbiStep){kind, slot, s->type->as.nominal.decl, UINT32_MAX};
        slot = s->slot;
        kind = ABI_STEP_TYPE_ARG;
    }
}

/* The words of an argument for a pack parameter serve for a parameter of the
 * caller only if they repeat that one and hold nothing else. */
static const Ty *pack_pattern(const Ty *t) {
    if (!ty_is(t, TY_PACK)) return t;
    if (t->as.pack.count != 1 || !ty_is(t->as.pack.elems[0], TY_PACK_EXPANSION)) return NULL;
    return t->as.pack.elems[0]->as.inner;
}

/* T for T and for T.Item.Item, NULL for everything else. */
static const Ty *parameter_of(const Ty *t) {
    while (ty_is(t, TY_ASSOC)) t = t->as.assoc.base;
    return ty_is(t, TY_PARAM) ? t : NULL;
}

/* A same-type constraint can make the method parameter recoverable from Self. It is
 * still an argument of the requirement, which callers pass before Self metadata. */
static bool method_argument(const Environment *env, const Ty *param) {
    return env->method_depth && param && param->as.param.depth >= env->method_depth;
}

/* The key that a word of some metadata stands for, UINT32_MAX if none. A
 * length serves for every pack of its shape, whichever pack it comes from. */
static bool key_of(AbiBuild *b, const Environment *env, Index *map, AbiArgKind kind,
                   const Ty *subject, const Dcl *proto, uint32_t *key) {
    const Ty *param = parameter_of(subject);
    *key = UINT32_MAX;
    if (!param || method_argument(env, param)) return true;
    if (kind == ABI_ARG_PACK_LENGTH) {
        uint32_t i;
        if (!pack_index(b->call->sig->generics, env->base, param, &i)) return false;
        *key = env->length[i];
        return true;
    }
    const Entry *e = lookup(map, (Entry){.type = subject, .decl = proto});
    if (!e->type) return true;
    *key = e->index;
    return env->keys[e->index].kind == kind;
}

/* Metadata tells the arguments of a generic type. That of T: Base<U> starts
 * like that of its superclass and tells U. */
static bool add_source(AbiBuild *b, Sources *sources, Origin origin) {
    if (parameter_of(origin.type)) {
        origin.type = ty_superclass(b->cx, origin.type, b->call->sig->generics);
        if (!origin.type) return true;
        if (!ty_known(origin.type) || ty_is(origin.type, TY_UNKNOWN)) return false;
    }
    const Ty *t = origin.type;
    if (!ty_is(t, TY_NOMINAL) || !t->as.nominal.arg_count || !ty_is_dependent(t)) return true;
    if (sources->count == UINT32_MAX) return false;
    Origin *source = ONE_NEW(b->arena, Origin);
    *source = origin;
    *ONE_PUSH(b->arena, sources) = source;
    return true;
}

/* Search breadth first. Shared nested nominal types are expanded once;
 * only the selected recipes are copied into the call record. */
static bool recover(AbiBuild *b, Environment *env, Index *map, Sources *sources, bool *told) {
    for (uint32_t i = 0; i < sources->count; ++i) {
        const Origin *source = sources->items[i];
        const Ty *type = source->type;
        const Dcl *owner = type->as.nominal.decl;
        if (!owner || !dcl_is_type(owner)) return false;
        /* Objects of a class from a header do not know their type arguments. */
        if (dcl_foreign(b->cx, owner)) continue;
        if (!insert(b->arena, map, (Entry){.type = type, .decl = owner})) continue;
        const Substs *subs = ty_nominal_substs(b->cx, type, b->call->sig->generics);
        Environment words = {0};
        if (!environment(b, subs, &words) || subs->sig->param_count != type->as.nominal.arg_count)
            return false;
        for (uint32_t j = 0; j < words.count; ++j) {
            const Ty *subject = pack_pattern(words.types[j]);
            const AbiGeneric *word = &words.keys[j];
            uint32_t k;
            if (!key_of(b, env, map, word->kind, subject, word->proto, &k)) return false;
            if (parameter_of(subject)) *told = true;
            if (k != UINT32_MAX && env->keys[k].arg == UINT32_MAX)
                save_path(b, &env->keys[k], source, j);
            if (word->kind != ABI_ARG_METADATA) continue;
            Origin child = {subject, source, source->arg, source->depth + 1, j, source->instance};
            if (!add_source(b, sources, child)) return false;
        }
    }
    return true;
}

/* At equal depth, a value metatype needs only fixed loads. An object
 * needs its dynamic class and may also need a resilient metadata base. */
static bool sources_of(AbiBuild *b, Sources *sources, uint32_t count, bool value_metatypes) {
    const IrSig *sig = b->call->sig;
    for (uint32_t i = 0; i < count; ++i) {
        const AbiArg *arg = &b->args.items[i];
        if (arg->kind != ABI_ARG_VALUE || arg->ir_index == UINT32_MAX ||
            arg->index >= sig->param_count || !arg->count) continue;
        const IrSlotTy *slot = &sig->params[arg->index];
        if (ir_conv_is_addr(slot->conv)) continue;
        const Ty *t = slot->ty;
        bool instance = !ty_is(t, TY_METATYPE);
        if (instance || t->meta == TY_META_THICK) t = self_type(t);
        const Dcl *d = ty_is(t, TY_NOMINAL) ? t->as.nominal.decl : NULL;
        bool fixed = !instance && d && (d->kind == DCL_STRUCT || d->kind == DCL_ENUM);
        if (fixed != value_metatypes) continue;
        if (instance && !ty_is(t, TY_PARAM)) {
            /* An object of type T.Item is not looked at, a metatype is. */
            if (!d || (d->kind != DCL_CLASS && d->kind != DCL_ACTOR)) continue;
        }
        if (!add_source(b, sources, (Origin){.type = t, .arg = i, .instance = instance})) return false;
    }
    return true;
}

/* Self in memory, also because it needs too many registers. */
static bool self_in_memory(const AbiBuild *b, uint32_t self) {
    if (ir_conv_is_addr(b->call->sig->params[self].conv)) return true;
    for (uint32_t i = 0; i < b->args.count; ++i) {
        const AbiArg *arg = &b->args.items[i];
        if (arg->index == self && arg->kind == ABI_ARG_ADDRESS && arg->temporary) return true;
    }
    return false;
}

/* An indirect value-type method carries its bound nominal metadata, before
 * all others and only if that tells a parameter: that of Cell<(T, Int)> does
 * not. Free inout parameters do not have this privilege. */
static bool method_self(AbiBuild *b, Environment *env, Index *map) {
    const IrSig *sig = b->call->sig;
    uint32_t self = ir_sig_self(sig);
    if (sig->rep != IR_REP_METHOD || self == UINT32_MAX) return true;
    const IrSlotTy *slot = &sig->params[self];
    const Ty *t = slot->ty;
    if (!ty_is(t, TY_NOMINAL) || !self_in_memory(b, self)) return true;
    const Dcl *d = t->as.nominal.decl;
    if (!d) return false;
    if (d->kind != DCL_STRUCT && d->kind != DCL_ENUM) return true;
    const Ty *actual = b->call->applied->params[self].ty;
    if (!ty_is(actual, TY_NOMINAL) || actual->as.nominal.decl != d) return false;
    if (actual->flags & TY_HAS_LOWERED) {      /* (() -> Int)?: the callee takes its parameters from the formal type */
        actual = b->subs ? ty_subst(b->cx, t, b->subs, b->in) : NULL;
        if (!ty_known(actual) || actual->flags & TY_HAS_LOWERED) return false;
    }
    Sources source = {0};
    bool told = false;
    if (!add_source(b, &source, (Origin){.type = t, .arg = b->args.count}) ||
        !recover(b, env, map, &source, &told)) return false;
    return !told || abi_add_word(b, ABI_ARG_SELF_METADATA, UINT32_MAX, UINT32_MAX, actual, -1);
}

/* Places of the two words of Self until the number of those before is known. */
static const uint32_t metadata_place = UINT32_MAX - 1, witness_place = UINT32_MAX - 2;

/* The table of a conditional conformance holds those of its conditions in front, one for each: also for one that the
 * metadata of Self tells as well, U: Named for `extension Outer: Shown where T == Wrapped<U>, U: Named, V: Rated`. */
static bool conditions(AbiBuild *b, Environment *env, Index *map, const Ty *self) {
    const IrSig *sig = b->call->sig;
    if (ty_is(self, TY_PARAM)) self = ty_superclass(b->cx, self, sig->generics);
    if (!sig->generics || !self) return true;
    if (!ty_is(self, TY_NOMINAL)) return false;
    if (!self->as.nominal.arg_count) return true;
    const DclConf *conf;
    const SymCondition *all;
    uint32_t count;
    if (!dcl_find_conformance(b->cx, self->as.nominal.decl, sig->witness_proto, &conf) || !conf ||
        !sym_conditions(b->cx, conf, &all, &count)) return false;
    if (!count) return true;
    if (self->as.nominal.arg_count != conf->sig->param_count) return false;
    const Substs *subs = ty_substs(b->cx, conf->sig, self->as.nominal.args, sig->generics);
    if (!subs) return false;
    for (uint32_t i = 0; i < count; ++i) {
        const Conf *met = subs->confs[all[i].conf];
        const Ty *subject = met ? pack_pattern(met->type) : NULL;
        if (!subject) return false;
        if (method_argument(env, parameter_of(subject))) continue;
        const Entry *e = lookup(map, (Entry){.type = subject, .decl = all[i].req->proto});
        if (!e->type || env->keys[e->index].arg != UINT32_MAX) continue;
        AbiGeneric *key = &env->keys[e->index];
        AbiStep *step = ONE_NEW(b->arena, AbiStep);
        *step = (AbiStep){ABI_STEP_COND_CONF, i, sig->witness_proto, UINT32_MAX};
        key->arg = witness_place;
        key->steps = step;
        key->step_count = 1;
    }
    return true;
}

/* A witness gets the metadata of Self and the table of its conformance after
 * everything else. Callers know the requirement only. So the parameters of
 * the type that conforms come from these two words, and those of the method
 * are always passed, even if an argument tells them too. */
static bool witness_self(AbiBuild *b, Environment *env, Index *map) {
    const IrSig *sig = b->call->sig;
    uint32_t self = ir_sig_self(sig);
    if (self == UINT32_MAX || !sig->witness_proto) return false;
    const Ty *t = self_type(sig->params[self].ty);
    Sources source = {0};
    bool told = false, requirement = false;
    if (!add_source(b, &source, (Origin){.type = t, .arg = metadata_place})) return false;
    if (ty_is(t, TY_PARAM)) {
        if (!map->count) return false;
        const Entry *m = lookup(map, (Entry){.type = t});
        const Entry *c = lookup(map, (Entry){.type = t, .decl = sig->witness_proto});
        if (!m->type || env->keys[m->index].kind != ABI_ARG_METADATA) return false;
        env->keys[m->index].arg = metadata_place;
        requirement = c->type != NULL;
        if (requirement) env->keys[c->index].arg = witness_place;
        /* An implied conformance has no generic argument of its own. A call through
         * the requirement still passes the table in the trailing witness position. */
        else if (!t->as.param.depth && !t->as.param.index && sig->generics) {
            const Conf *proof = NULL;
            if (ty_conforms(b->cx, t, sig->witness_proto, sig->generics, &proof) == TY_YES && proof->kind == CONF_ABSTRACT) {
                env->implied_self = ty_subst_conf(b->cx, proof, b->subs, b->in);
                if (!env->implied_self) return false;
                requirement = true;
            }
        }
        /* Without a table this is the witness of an open class, T: Base<U>. */
        if (!requirement && !source.count && !ty_is_class(b->cx, t, sig->generics)) return false;
        if (c->type && env->keys[c->index].kind != ABI_ARG_WITNESS) return false;
    }
    if (!requirement && source.count) {
        const GenSig *outer;
        if (!dcl_sig(b->cx, ty_decl(source.items[0]->type), &outer) || !outer) return false;
        /* An open class has a leading parameter for the subclass. */
        env->method_depth = outer->depth_count + (ty_is(t, TY_PARAM) ? 1u : 0u);
    }
    if (!recover(b, env, map, &source, &told)) return false;

    /* Who calls through the requirement knows nothing about conditions. */
    if (!requirement && !conditions(b, env, map, t)) return false;

    /* Only parameters of the method are passed; for one of the type both sides would count other words. */
    for (uint32_t i = 0; i < env->count; ++i) {
        const AbiGeneric *key = &env->keys[i];
        if (!key->proto || key->arg != UINT32_MAX) continue;
        const Entry *param = lookup(map, (Entry){.type = parameter_of(key->type)});
        if (param->type && env->keys[param->index].arg == metadata_place) return false;
    }
    return true;
}

static bool hidden(AbiBuild *b, Environment *env) {
    for (uint32_t i = 0; i < env->count; ++i) {
        AbiGeneric *key = &env->keys[i];
        if (key->arg != UINT32_MAX) continue;
        key->arg = b->args.count;
        AbiArg *arg = abi_add_word(b, key->kind, i, UINT32_MAX, env->types[i], -1);
        if (!arg) return false;
        arg->conf = env->confs[i];
    }
    return true;
}

static bool witness_words(AbiBuild *b, Environment *env) {
    uint32_t meta = b->args.count, self = ir_sig_self(b->call->sig);
    const Ty *actual = self_type(b->call->applied->params[self].ty);
    const Conf *conf = env->implied_self;
    for (uint32_t i = 0; i < env->count; ++i) {
        AbiGeneric *key = &env->keys[i];
        if (key->arg == metadata_place) key->arg = meta;
        if (key->arg != witness_place) continue;
        key->arg = meta + 1;
        if (!key->step_count) conf = env->confs[i];
    }
    if (!abi_add_word(b, ABI_ARG_SELF_METADATA, UINT32_MAX, UINT32_MAX, actual, -1)) return false;
    AbiArg *table = abi_add_word(b, ABI_ARG_SELF_WITNESS, UINT32_MAX, UINT32_MAX, actual, -1);
    if (table) table->conf = conf;
    return table != NULL;
}

/* What the function has to know, and nothing yet of where it finds it. */
static bool wanted_keys(AbiBuild *b, Environment *env, Index *map) {
    const IrSig *sig = b->call->sig;
    if (sig->pseudogeneric) return false;
    if (sig->generics) {
        const Substs *subs = b->subs ? b->subs : ty_substs_identity(b->cx, sig->generics);
        if (!subs || subs->sig != sig->generics || !environment(b, subs, env)) return false;
    }
    for (uint32_t i = 0; i < env->count; ++i) {
        const AbiGeneric *key = &env->keys[i];
        if (key->kind == ABI_ARG_PACK_LENGTH) continue;
        if (!insert(b->arena, map, (Entry){key->type, key->proto, i})) return false;
    }
    return true;
}

/* Objective-C passes no words beside the arguments, so the class of self has to tell everything. */
bool abi_add_self_generics(AbiBuild *b) {
    const IrSig *sig = b->call->sig;
    const uint32_t self = ir_sig_self(sig);
    Environment env = {0};
    Index map = {0};
    Sources sources = {0};
    bool told = false;
    if (self == UINT32_MAX || !wanted_keys(b, &env, &map)) return false;
    for (uint32_t i = 0; i < b->args.count; ++i) {
        const AbiArg *arg = &b->args.items[i];
        if (arg->kind != ABI_ARG_VALUE || arg->ir_index == UINT32_MAX || arg->index != self) continue;
        const Ty *t = sig->params[self].ty;
        const Origin origin = {.type = self_type(t), .arg = i, .instance = !ty_is(t, TY_METATYPE)};
        if (!add_source(b, &sources, origin)) return false;
    }
    if (!recover(b, &env, &map, &sources, &told)) return false;
    for (uint32_t i = 0; i < env.count; ++i) if (env.keys[i].arg == UINT32_MAX) return false;
    b->call->generics = env.keys;
    b->call->generic_count = env.count;
    return true;
}

/* For a witness it also adds the buffer of the error, which stands in front of the words about Self. */
bool abi_add_generics(AbiBuild *b) {
    const IrSig *sig = b->call->sig;
    bool witness = sig->rep == IR_REP_WITNESS;
    Environment env = {0};
    Index map = {0};
    if (!wanted_keys(b, &env, &map)) return false;
    if (witness) {
        if (!witness_self(b, &env, &map) || !hidden(b, &env) || !abi_add_error_buffer(b) ||
            !witness_words(b, &env)) return false;
    } else if (env.count) {
        Sources sources = {0};
        bool told = false;
        uint32_t values = b->args.count;
        if (!method_self(b, &env, &map) ||
            !sources_of(b, &sources, values, true) || !sources_of(b, &sources, values, false) ||
            !recover(b, &env, &map, &sources, &told) || !hidden(b, &env)) return false;
    }
    b->call->generics = env.keys;
    b->call->generic_count = env.count;
    return true;
}
