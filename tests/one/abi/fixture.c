/* Standalone test provider for layout and signature queries.
 * Link only with the ABI implementations and arena.c. */
#include "fixture.h"
#include "sym.h"

#include <stdarg.h>

typedef struct {
    Ty type;
    TlInfo info;
    const Ty *const *fields;
    const uint32_t *offsets;
    uint32_t count;
    const TlEnum *cases;
} FieldLayout;

typedef struct {
    Dcl decl;
    const GenSig *generics;
    const DclReq *requirements;
    uint32_t count;
    bool word, foreign;
    const Dcl *assoc;          /* what it is for this type, in terms of its parameters */
    const Ty *witness;
    const Ty *bound;           /* superclass, with $0_0 denoting an associated type's base */
    const GenSig *conditions;  /* of its conformances; NULL: none */
} Declaration;

typedef struct Interned {
    struct Interned *next;
    const Ty *type;
} Interned;

static unsigned next_id;
static Interned *interned[4096];
static Dcl builtin_error = {.kind = DCL_PROTOCOL};

#ifndef ABI_TEST_WITH_CORE
void *one_alloc(Arena *arena, size_t bytes) {
    return arena_alloc_zero(arena, bytes ? bytes : 1, 8);
}

void *one_grow(Arena *arena, void *items, uint32_t length, uint32_t *cap, size_t size) {
    if (length < *cap) return items;
    *cap = length ? length * 2 : 4;
    void *out = one_alloc(arena, *cap * size);
    if (length) memcpy(out, items, length * size);
    return out;
}

static void append_text(OneText *out, const char *fmt, va_list a) {
    va_list b;
    va_copy(b, a);
    int n = vsnprintf(NULL, 0, fmt, a);
    CHECK(n >= 0);
    uint32_t size = out->count + (uint32_t)n + 1;
    if (size > out->cap) {
        out->cap = 2 * size;
        char *next = one_alloc(out->arena, out->cap);
        if (out->count) memcpy(next, out->items, out->count);
        out->items = next;
    }
    CHECK(vsnprintf(out->items + out->count, out->cap - out->count, fmt, b) == n);
    va_end(b);
    out->count += (uint32_t)n;
}

void one_text(OneText *out, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    append_text(out, fmt, args);
    va_end(args);
}

char *one_printf(Arena *arena, const char *fmt, ...) {
    OneText out = {.arena = arena};
    va_list args;
    va_start(args, fmt);
    append_text(&out, fmt, args);
    va_end(args);
    return out.items;
}

/* No type here is an Optional. */
const Ty *ty_wrapped(OneCx *cx, const Ty *t) {
    (void)cx, (void)t;
    return NULL;
}

#endif

static void *duplicate(OneCx *cx, const void *p, uint32_t n, size_t bytes) {
    return p && n ? memcpy(one_alloc(cx->module->arena, n * bytes), p, n * bytes) : NULL;
}
#define COPY(p, n) duplicate(cx, p, n, sizeof(*(p)))

Dcl *fx_decl(OneCx *cx, DclKind kind, const char *name, uint32_t flags, const GenSig *gen) {
    Declaration *d = ONE_NEW(cx->module->arena, Declaration);
    d->decl = (Dcl){.kind = kind, .name = sv_from_cstr(name), .flags = flags, .id = ++next_id};
    d->generics = gen;
    return &d->decl;
}

bool dcl_sig(OneCx *cx, const Dcl *d, const GenSig **out) {
    (void)cx;
    *out = ((const Declaration *)d)->generics;
    return true;
}

void fx_generics(const Dcl *d, const GenSig *gen) { ((Declaration *)d)->generics = gen; }
void fx_word(const Dcl *d) { ((Declaration *)d)->word = true; }
void fx_foreign(const Dcl *d) { ((Declaration *)d)->foreign = true; }
void fx_one_word(const Ty *t) {
    TlInfo *info = &((FieldLayout *)t)->info;
    *info = fx_fixed(8, 8);
    info->is.single_ref = true;
}
void fx_bound(const Dcl *assoc, const Ty *type) { ((Declaration *)assoc)->bound = type; }
void fx_witness(const Dcl *d, const Dcl *assoc, const Ty *type) {
    ((Declaration *)d)->assoc = assoc;
    ((Declaration *)d)->witness = type;
}

/* Every type conforms, without conditions of its own. */
bool dcl_find_conformance(OneCx *cx, const Dcl *type, const Dcl *proto, const DclConf **out) {
    DclConf *c = ONE_NEW(cx->module->arena, DclConf);
    *c = (DclConf){.type = type, .proto = proto, .where = type, .sig = ((const Declaration *)type)->generics};
    const Declaration *d = (const Declaration *)type;
    if (d->conditions) { c->sig = d->conditions; c->conditional = true; }
    *out = c;
    return true;
}
void fx_conditions(const Dcl *type, const GenSig *sig) { ((Declaration *)type)->conditions = sig; }

/* A condition is what the type does not say in the same words. */
bool sym_conditions(OneCx *cx, const DclConf *conf, const SymCondition **out, uint32_t *count) {
    const GenSig *own = ((const Declaration *)conf->type)->generics, *sig = conf->sig;
    SymCondition *all = ONE_NEW_N(cx->module->arena, SymCondition, sig ? sig->req_count + 1 : 1);
    *out = all;
    *count = 0;
    for (uint32_t i = 0, place = 0; sig && own && i < sig->req_count; ++i) {
        const GenReq *r = &sig->reqs[i];
        bool holds = false;
        if (r->kind != GEN_CONFORMS) continue;
        for (uint32_t j = 0; j < own->req_count; ++j)
            holds |= own->reqs[j].subject == r->subject && own->reqs[j].proto == r->proto;
        if (!holds) all[(*count)++] = (SymCondition){r, place};
        ++place;
    }
    return true;
}

const struct SdkForeign *dcl_foreign(OneCx *cx, const Dcl *d) {
    (void)cx;
    return ((const Declaration *)d)->foreign ? (const struct SdkForeign *)(const void *)d : NULL;
}

static const Dcl *known_actor;
void fx_actor(const Dcl *d) { known_actor = d; }

const Dcl *dcl_known(OneCx *cx, DclKnown which) {
    (void)cx;
    return which == DCL_K_ERROR ? &builtin_error : which == DCL_K_ACTOR ? known_actor : NULL;
}

void fx_requirements(const Dcl *d, const DclReq *items, uint32_t count) {
    Declaration *decl = (Declaration *)d;
    decl->requirements = items;
    decl->count = count;
}

bool dcl_requirements(OneCx *cx, const Dcl *d, const DclReq **items, uint32_t *count) {
    (void)cx;
    const Declaration *decl = (const Declaration *)d;
    *items = decl->requirements;
    *count = decl->count;
    return true;
}

const Ty *fx_type(OneCx *cx, Ty value, TlInfo info) {
    FieldLayout *entry = ONE_NEW(cx->module->arena, FieldLayout);
    entry->type = value;
    entry->type.id = ++next_id;
    entry->info = info;
    return &entry->type;
}

const Ty *ty_builtin(OneCx *cx, const char *name) {
    uint32_t size = 8;
    if (!strncmp(name, "Int", 3)) size = ((uint32_t)atoi(name + 3) + 7) / 8;
    if (!strncmp(name, "FPIEEE", 6)) size = (uint32_t)atoi(name + 6) / 8;
    Ty t = {.kind = TY_BUILTIN, .as.builtin = sv_from_cstr(name)};
    return fx_type(cx, t, fx_fixed(size, size));
}

static TlInfo dependent(void) {
    return (TlInfo){.is = {.known = true, .address_only = true, .copyable = true}};
}

/* Types of the same content are one, as in the real table, except Builtin types and records with their own fields. */
static bool same_types(const Ty *const *a, const Ty *const *b, uint32_t n) {
    return !n || !memcmp(a, b, n * sizeof(*a));
}

static bool same(const Ty *a, const Ty *b) {
    if (a->kind != b->kind || a->meta != b->meta) return false;
    switch (a->kind) {
    case TY_BUILTIN: return sv_eq(a->as.builtin, b->as.builtin);
    case TY_PARAM:
        return a->as.param.depth == b->as.param.depth && a->as.param.index == b->as.param.index &&
               a->as.param.is_pack == b->as.param.is_pack;
    case TY_NOMINAL:
        return a->as.nominal.decl == b->as.nominal.decl && a->as.nominal.arg_count == b->as.nominal.arg_count &&
               same_types(a->as.nominal.args, b->as.nominal.args, a->as.nominal.arg_count);
    case TY_PACK:
        return a->as.pack.count == b->as.pack.count && same_types(a->as.pack.elems, b->as.pack.elems, a->as.pack.count);
    case TY_TUPLE:
        if (a->as.tuple.count != b->as.tuple.count) return false;
        for (uint32_t i = 0; i < a->as.tuple.count; ++i)
            if (a->as.tuple.elems[i].type != b->as.tuple.elems[i].type) return false;
        return true;
    case TY_ASSOC: return a->as.assoc.base == b->as.assoc.base && a->as.assoc.assoc == b->as.assoc.assoc;
    case TY_INTEGER: return a->as.integer == b->as.integer;
    default: return a->as.inner == b->as.inner;
    }
}

static const Ty *intern(OneCx *cx, Ty value, TlInfo info) {
    uint64_t hash = value.kind * 31u + (unsigned)value.meta;
    #define MIX(x) (hash = (hash ^ (uint64_t)(uintptr_t)(x)) * UINT64_C(0x9e3779b97f4a7c15), hash ^= hash >> 29)
    switch (value.kind) {
    case TY_BUILTIN: for (uint32_t i = 0; i < value.as.builtin.len; ++i) MIX(value.as.builtin.ptr[i]); break;
    case TY_PARAM: MIX(value.as.param.depth * 1024 + value.as.param.index); break;
    case TY_NOMINAL:
        MIX(value.as.nominal.decl);
        for (uint32_t i = 0; i < value.as.nominal.arg_count; ++i) MIX(value.as.nominal.args[i]);
        break;
    case TY_PACK: for (uint32_t i = 0; i < value.as.pack.count; ++i) MIX(value.as.pack.elems[i]); break;
    case TY_TUPLE: for (uint32_t i = 0; i < value.as.tuple.count; ++i) MIX(value.as.tuple.elems[i].type); break;
    case TY_ASSOC: MIX(value.as.assoc.base); MIX(value.as.assoc.assoc); break;
    case TY_INTEGER: MIX(value.as.integer); break;
    default: MIX(value.as.inner); break;
    }
    #undef MIX
    Interned **bucket = &interned[hash % (sizeof(interned) / sizeof(interned[0]))];
    for (Interned *i = *bucket; i; i = i->next) if (same(i->type, &value)) return i->type;
    Interned *node = ONE_NEW(cx->module->arena, Interned);
    *node = (Interned){*bucket, fx_type(cx, value, info)};
    *bucket = node;
    return node->type;
}

const Ty *ty_param(OneCx *cx, uint32_t depth, uint32_t index, bool pack) {
    Ty t = {.kind = TY_PARAM, .as.param = {depth, index, pack},
            .flags = TY_HAS_PARAM | (pack ? TY_HAS_PACK : 0)};
    return intern(cx, t, dependent());
}

/* A type that nothing looks into: a function, an existential. */
const Ty *fx_opaque(OneCx *cx, const char *text) {
    char *copy = duplicate(cx, text, (uint32_t)strlen(text) + 1, 1);
    Ty t = {.kind = TY_BUILTIN, .as.builtin = sv_from_cstr(copy), .flags = TY_HAS_PARAM};
    return intern(cx, t, (TlInfo){.size = 0});
}

const Ty *ty_integer(OneCx *cx, int64_t value) {
    return intern(cx, (Ty){.kind = TY_INTEGER, .as.integer = value}, (TlInfo){.size = 0});
}

const Ty *ty_pack(OneCx *cx, const Ty *const *elems, uint32_t count) {
    Ty t = {.kind = TY_PACK, .as.pack = {COPY(elems, count), count}, .flags = TY_HAS_PACK};
    for (uint32_t i = 0; i < count; ++i) t.flags |= elems[i]->flags;
    return intern(cx, t, (TlInfo){.size = 0});
}

const Ty *ty_tuple(OneCx *cx, const TyElem *elems, uint32_t count) {
    Ty t = {.kind = TY_TUPLE, .as.tuple = {COPY(elems, count), count}};
    for (uint32_t i = 0; i < count; ++i) t.flags |= elems[i].type->flags;
    return intern(cx, t, count ? dependent() : fx_fixed(0, 1));
}

static const Ty *wrapper(OneCx *cx, TyKind kind, TyMetaRep rep, const Ty *inner, uint32_t flags, TlInfo info) {
    return intern(cx, (Ty){.kind = kind, .meta = rep, .as.inner = inner, .flags = inner->flags | flags}, info);
}
const Ty *ty_pack_expansion(OneCx *cx, const Ty *pattern) {
    return wrapper(cx, TY_PACK_EXPANSION, TY_META_NONE, pattern, TY_HAS_PACK, (TlInfo){.size = 0});
}
const Ty *ty_dynamic_self(OneCx *cx, const Ty *cls) {
    return wrapper(cx, TY_SELF, TY_META_NONE, cls, TY_HAS_SELF, *tl_info(cx, cls, NULL));
}
const Ty *ty_metatype(OneCx *cx, const Ty *type) {
    return wrapper(cx, TY_METATYPE, TY_META_NONE, type, 0, (TlInfo){.size = 0});
}
const Ty *ty_metatype_as(OneCx *cx, const Ty *t, TyMetaRep rep) {
    TlInfo info = rep == TY_META_THIN ? fx_fixed(0, 1) : fx_fixed(8, 8);
    return wrapper(cx, TY_METATYPE, rep, t->as.inner, TY_HAS_LOWERED, info);
}

const Ty *ty_assoc(OneCx *cx, const Ty *base, const Dcl *assoc, const GenSig *in) {
    if (ty_is(base, TY_NOMINAL)) {
        const Declaration *d = (const Declaration *)base->as.nominal.decl;
        CHECK(d->assoc == assoc);
        return ty_reduce(cx, ty_subst(cx, d->witness, ty_nominal_substs(cx, base, in), in), in);
    }
    if (ty_is(base, TY_PACK)) {
        const Ty **elems = ONE_NEW_N(cx->module->arena, const Ty *, base->as.pack.count);
        for (uint32_t i = 0; i < base->as.pack.count; ++i) {
            const Ty *e = base->as.pack.elems[i];
            bool open = ty_is(e, TY_PACK_EXPANSION);
            elems[i] = ty_assoc(cx, open ? e->as.inner : e, assoc, in);
            if (open) elems[i] = ty_pack_expansion(cx, elems[i]);
        }
        return ty_pack(cx, elems, base->as.pack.count);
    }
    Ty t = {.kind = TY_ASSOC, .as.assoc = {base, assoc}, .flags = base->flags | TY_HAS_ASSOC};
    return ty_reduce(cx, intern(cx, t, dependent()), in);
}

static Ty nominal(OneCx *cx, const Dcl *d, const Ty *const *args, uint32_t count) {
    Ty t = {.kind = TY_NOMINAL, .as.nominal = {d, COPY(args, count), count}};
    for (uint32_t i = 0; i < count; ++i) t.flags |= args[i]->flags;
    return t;
}

const Ty *ty_nominal(OneCx *cx, const Dcl *d, const Ty *const *args, uint32_t count) {
    TlInfo info = dependent();
    if (d->kind == DCL_CLASS || d->kind == DCL_ACTOR || ((const Declaration *)d)->word) {
        info = fx_fixed(8, 8);
        info.is.trivial = false;
        info.is.single_ref = true;
    }
    return intern(cx, nominal(cx, d, args, count), info);
}

const Ty *fx_meta(OneCx *cx, const Ty *type, TyMetaRep rep) {
    return ty_metatype_as(cx, ty_metatype(cx, type), rep);
}

const Ty *fx_record(OneCx *cx, const Dcl *d, const Ty *const *args, uint32_t nargs,
                    const Ty *const *fields, const uint32_t *offsets, uint32_t count,
                    uint32_t size, uint32_t align) {
    Ty t = nominal(cx, d, args, nargs);
    FieldLayout *record = (FieldLayout *)fx_type(cx, t, fx_fixed(size, align));
    record->fields = COPY(fields, count);
    record->offsets = COPY(offsets, count);
    record->count = count;
    return &record->type;
}

const Ty *fx_enum(OneCx *cx, const Ty *payload, uint32_t cases, uint32_t size, uint32_t align) {
    Dcl *d = fx_decl(cx, DCL_ENUM, "Choice", 0, NULL);
    FieldLayout *record = (FieldLayout *)fx_type(cx, nominal(cx, d, NULL, 0), fx_fixed(size, align));
    TlEnum *layout = ONE_NEW(cx->module->arena, TlEnum);
    TlCase *tags = ONE_NEW_N(cx->module->arena, TlCase, cases);
    layout->case_count = cases;
    layout->cases = tags;
    if (cases && payload) {
        tags[0].payload = payload;
        layout->payload_size = tl_info(cx, payload, NULL)->size;
    }
    record->cases = layout;
    return &record->type;
}

const Ty *ty_superclass(OneCx *cx, const Ty *t, const GenSig *sig) {
    for (uint32_t i = 0; sig && i < sig->req_count; ++i)
        if (sig->reqs[i].kind == GEN_SUPERCLASS && sig->reqs[i].subject == t) return sig->reqs[i].type;
    if (ty_is(t, TY_SELF)) t = t->as.inner;
    if (ty_is(t, TY_NOMINAL) && t->as.nominal.decl && t->as.nominal.decl->kind == DCL_CLASS)
        return ((const Declaration *)t->as.nominal.decl)->bound;
    const Declaration *d = ty_is(t, TY_ASSOC) ? (const Declaration *)t->as.assoc.assoc : NULL;
    if (!d || !d->bound) return NULL;
    /* The bound of an associated type speaks of $0_0, its base. */
    GenSig one = {.param_count = 1, .depth_count = 1, .depth_counts = &(uint32_t){1}};
    return ty_subst(cx, d->bound, &(Substs){.sig = &one, .types = &t->as.assoc.base}, sig);
}

const TlInfo *tl_info(OneCx *cx, const Ty *t, const GenSig *in) {
    static TlInfo reference;
    reference = fx_fixed(8, 8);
    reference.is.single_ref = true;
    if (ty_is(t, TY_PARAM) || ty_is(t, TY_ASSOC)) {
        if (ty_superclass(cx, t, in)) return &reference;
        for (uint32_t i = 0; in && i < in->req_count; ++i) {
            const GenReq *r = &in->reqs[i];
            if (r->subject == t && (r->kind == GEN_ANY_OBJECT ||
                (r->kind == GEN_CONFORMS && (r->proto->flags & DCL_F_CLASS_BOUND)))) return &reference;
        }
    }
    return &((const FieldLayout *)t)->info;
}

const TlEnum *tl_enum(OneCx *cx, const Ty *t, const GenSig *in) {
    (void)cx; (void)in;
    return ((const FieldLayout *)t)->cases;
}

bool tl_parts(OneCx *cx, const Ty *t, const GenSig *in, const Ty *const **types, uint32_t *count) {
    (void)cx; (void)in;
    const FieldLayout *rec = (const FieldLayout *)t;
    *types = rec->fields;
    *count = rec->count;
    return true;
}

bool tl_field_offset(OneCx *cx, const Ty *t, const Dcl *field, uint32_t i, const GenSig *in,
                     uint32_t *offset) {
    (void)cx; (void)in; (void)field;
    const FieldLayout *rec = (const FieldLayout *)t;
    if (!rec->offsets || i >= rec->count) return false;
    *offset = rec->offsets[i];
    return true;
}

bool ty_is_class(OneCx *cx, const Ty *t, const GenSig *sig) {
    return tl_info(cx, t, sig)->is.single_ref;
}

const GenSig *fx_gen(OneCx *cx, const GenSig *g) {
    GenSig *sig = COPY(g, 1);
    sig->depth_counts = COPY(g->depth_counts, g->depth_count);
    sig->params = COPY(g->params, g->param_count);
    sig->reqs = COPY(g->reqs, g->req_count);
    sig->id = ++next_id;
    return sig;
}

const Ty *ty_reduce(OneCx *cx, const Ty *t, const GenSig *sig) {
    for (uint32_t i = 0; sig && i < sig->req_count; ++i)
        if (sig->reqs[i].kind == GEN_SAME_TYPE && sig->reqs[i].subject == t)
            return ty_reduce(cx, sig->reqs[i].type, sig);
    return t;
}

const Ty *ty_subst(OneCx *cx, const Ty *t, const Substs *subs, const GenSig *in) {
    if (!subs || !subs->sig || !ty_is_dependent(t)) return t;
    const GenSig *g = subs->sig;
    TyElem elems[32] = {{.type = NULL}};
    const Ty *types[32];
    switch (t->kind) {
    case TY_PARAM: {
        uint32_t i = t->as.param.index;
        if (t->as.param.depth >= g->depth_count) return t;
        for (uint32_t d = 0; d < t->as.param.depth; ++d) i += g->depth_counts[d];
        return i < g->param_count && subs->types ? subs->types[i] : t;
    }
    case TY_ASSOC: return ty_assoc(cx, ty_subst(cx, t->as.assoc.base, subs, in), t->as.assoc.assoc, in);
    case TY_NOMINAL:
        CHECK(t->as.nominal.arg_count <= 32);
        for (uint32_t i = 0; i < t->as.nominal.arg_count; ++i)
            types[i] = ty_subst(cx, t->as.nominal.args[i], subs, in);
        return ty_nominal(cx, t->as.nominal.decl, types, t->as.nominal.arg_count);
    case TY_TUPLE:
        CHECK(t->as.tuple.count <= 32);
        for (uint32_t i = 0; i < t->as.tuple.count; ++i)
            elems[i].type = ty_subst(cx, t->as.tuple.elems[i].type, subs, in);
        return ty_tuple(cx, elems, t->as.tuple.count);
    default: return t;
    }
}

static const Substs *substitutions(OneCx *cx, const GenSig *g, const Ty *const *types,
                                   const GenSig *in) {
    Substs *subs = ONE_NEW(cx->module->arena, Substs);
    const Conf **confs = ONE_NEW_N(cx->module->arena, const Conf *, g->conf_count);
    *subs = (Substs){.sig = g, .types = types, .confs = confs};
    for (uint32_t i = 0, j = 0; i < g->req_count; ++i) {
        const GenReq *r = g->reqs + i;
        if (r->kind != GEN_CONFORMS || j >= g->conf_count) continue;
        Conf *conf = ONE_NEW(cx->module->arena, Conf);
        conf->kind = (r->proto->flags & DCL_F_MARKER) ? CONF_MARKER : CONF_ABSTRACT;
        conf->type = ty_subst(cx, r->subject, subs, in);
        conf->proto = r->proto;
        confs[j++] = conf;
    }
    return subs;
}

const Substs *ty_substs(OneCx *cx, const GenSig *sig, const Ty *const *types, const GenSig *in) {
    return substitutions(cx, sig, types, in);
}

const Substs *ty_substs_identity(OneCx *cx, const GenSig *g) {
    const Ty **types = ONE_NEW_N(cx->module->arena, const Ty *, g->param_count);
    for (uint32_t d = 0, i = 0; d < g->depth_count; ++d)
        for (uint32_t j = 0; j < g->depth_counts[d] && i < g->param_count; ++j, ++i) {
            types[i] = ty_reduce(cx, ty_param(cx, d, j, g->params[i].is_pack), g);
            if (!g->params[i].is_pack || ty_is(types[i], TY_PACK)) continue;
            types[i] = ty_pack_expansion(cx, types[i]);
            types[i] = ty_pack(cx, &types[i], 1);
        }
    return substitutions(cx, g, types, g);
}

const Substs *ty_nominal_substs(OneCx *cx, const Ty *t, const GenSig *in) {
    const GenSig *g;
    if (!dcl_sig(cx, t->as.nominal.decl, &g) || !g || g->param_count != t->as.nominal.arg_count)
        return NULL;
    return substitutions(cx, g, t->as.nominal.args, in);
}

const IrSig *fx_sig(OneCx *cx, const IrSig *sig) {
    IrSig *r = COPY(sig, 1);
    r->params = COPY(sig->params, sig->param_count);
    r->results = COPY(sig->results, sig->result_count);
    r->yields = COPY(sig->yields, sig->yield_count);
    r->error = COPY(sig->error, 1);
    if (sig->foreign) {
        AbiForeign *f = COPY(sig->foreign, 1);
        AbiForeignSlot *args = COPY(f->params, sig->param_count);
        if (args) {
            for (uint32_t i = 0; i < sig->param_count; ++i)
                args[i].members = COPY(args[i].members, args[i].member_count);
        }
        f->params = args;
        f->result.members = COPY(f->result.members, f->result.member_count);
        r->foreign = f;
    }
    r->id = ++next_id;
    return r;
}

static void substitute_slots(OneCx *cx, const IrSlotTy *slots, uint32_t count,
                             const Substs *subs, const GenSig *in) {
    for (uint32_t i = 0; i < count; ++i) {
        IrSlotTy *slot = (IrSlotTy *)slots + i;
        slot->ty = ty_subst(cx, slot->ty, subs, in);
    }
}

const IrSig *ir_sig_subst(OneCx *cx, const IrSig *sig, const Substs *subs, const GenSig *in) {
    IrSig *result = (IrSig *)fx_sig(cx, sig);
    result->generics = NULL;
    substitute_slots(cx, result->params, result->param_count, subs, in);
    substitute_slots(cx, result->results, result->result_count, subs, in);
    substitute_slots(cx, result->yields, result->yield_count, subs, in);
    if (result->error) substitute_slots(cx, result->error, 1, subs, in);
    return result;
}
