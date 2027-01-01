/*
 * ty_table.c: the table of all types, signatures, substitutions and conformances of a module, and the functions that
 * make types.
 */
#include "ty_table.h"

/* ---- Hash maps ---- */

uint64_t ty_mix_sv(uint64_t h, StrView s) {
    for (uint32_t i = 0; i < s.len; i++) h = (h ^ (unsigned char)s.ptr[i]) * 0x100000001b3u;
    return ty_mix(h, s.len);
}

static uint64_t hash_key(uint64_t hash) { return hash ? hash : 1; }

const void *ty_map_next(const TyMap *m, uint64_t hash, uint32_t *at) {
    if (!m->cap) return NULL;
    hash = hash_key(hash);
    for (; *at < m->cap; ) {
        uint32_t i = (uint32_t)((hash + *at) & (m->cap - 1));
        ++*at;
        if (!m->hashes[i]) return NULL;
        if (m->hashes[i] == hash) return m->values[i];
    }
    return NULL;
}

static void map_put(TyMap *m, uint64_t hash, const void *value) {
    uint32_t i = (uint32_t)(hash & (m->cap - 1));
    while (m->hashes[i]) i = (i + 1) & (m->cap - 1);
    m->hashes[i] = hash;
    m->values[i] = value;
}

void ty_map_add(Arena *arena, TyMap *m, uint64_t hash, const void *value) {
    if ((m->count + 1) * 4 > m->cap * 3) {
        TyMap old = *m;
        m->cap = old.cap ? old.cap * 2 : 16;
        m->hashes = ONE_NEW_N(arena, uint64_t, m->cap);
        m->values = ONE_NEW_N(arena, const void *, m->cap);
        for (uint32_t i = 0; i < old.cap; i++)
            if (old.hashes[i]) map_put(m, old.hashes[i], old.values[i]);
    }
    map_put(m, hash_key(hash), value);
    m->count++;
}

/* ---- The table ---- */

TyTable *ty_table_new(Arena *arena) {
    TyTable *t = ONE_NEW(arena, TyTable);
    t->arena = arena;
    t->rules = ty_rules_new(arena);
    return t;
}

static void *copy_items(Arena *arena, const void *items, size_t size) {
    if (!size) return NULL;
    void *to = one_alloc(arena, size);
    memcpy(to, items, size);
    return to;
}
#define COPY(arena, items, n) copy_items((arena), (items), sizeof(*(items)) * (size_t)(n))

/* ---- Names ---- */

static bool is_type_level(const Dcl *d) {
    return dcl_is_type(d) || d->kind == DCL_PROTOCOL || d->kind == DCL_TYPEALIAS || d->kind == DCL_ASSOC;
}

static uint32_t own_param_count(const Dcl *d) {
    if (!d->ast) return 0;
    switch (d->ast->kind) {
    case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM: return d->ast->as.type_decl.generics.param_count;
    default: return 0;
    }
}

/* The next declaration outwards; an extension stands for the type it extends. NULL: neither a type nor a module. */
static const Dcl *outer_type(OneCx *cx, const Dcl *d) {
    const Dcl *p = d->parent;
    if (p && p->kind == DCL_EXTENSION) p = dcl_nominal(cx, p);
    return p && (p->kind == DCL_MODULE || is_type_level(p)) ? p : NULL;
}

static void name_parts(OneCx *cx, TyName *n, const Dcl *d) {
    Arena *arena = ty_table(cx)->arena;
    uint32_t count = 1;
    const Dcl *top = d;
    if (!is_type_level(d)) {
        const char *full = dcl_full_name(cx, d);
        n->full = full ? arena_copy_cstr(arena, full) : "<unknown>";
        return;
    }
    while (top->kind != DCL_MODULE) {
        top = outer_type(cx, top);
        if (!top) {
            const char *full = dcl_full_name(cx, d);
            n->full = full ? arena_copy_cstr(arena, full) : "<unknown>";
            return;
        }
        count++;
    }
    TyNamePart *parts = ONE_NEW_N(arena, TyNamePart, count);
    for (uint32_t i = count; i--; d = i ? outer_type(cx, d) : NULL) {
        parts[i].name = d->name;
        parts[i].own_params = own_param_count(d);
        n->param_count += parts[i].own_params;
    }
    n->parts = parts;
    n->part_count = count;
}

const TyName *ty_name_known(const TyTable *table, const Dcl *d) {
    uint64_t h = ty_mix_ptr(1, d);
    uint32_t at = 0;
    for (const TyName *n; (n = ty_map_next(&table->names, h, &at)); )
        if (n->decl == d) return n;
    return NULL;
}

const TyName *ty_name(OneCx *cx, const Dcl *d) {
    TyTable *table = ty_table(cx);
    const TyName *known = ty_name_known(table, d);
    if (known) return known;
    TyName *n = ONE_NEW(table->arena, TyName);
    n->decl = d;
    name_parts(cx, n, d);
    if (d->kind == DCL_PROTOCOL && d->ast && d->ast->kind == DECL_PROTOCOL) {
        const AstGenericClause *g = &d->ast->as.type_decl.generics;
        StrView *primary = ONE_NEW_N(table->arena, StrView, g->param_count + 1);
        for (uint32_t i = 0; i < g->param_count; i++) primary[i] = g->params[i].name.name;
        n->primary = primary;
        n->primary_count = g->param_count;
    }
    ty_map_add(table->arena, &table->names, ty_mix_ptr(1, d), n);
    return n;
}

static const Dcl *own_assoc(OneCx *cx, const Dcl *proto, StrView name, bool *known) {
    DclList members;
    if (!dcl_member_types(cx, proto, &members)) return *known = false, NULL;
    for (uint32_t i = 0; i < members.count; i++)
        if (members.items[i]->kind == DCL_ASSOC && sv_eq(members.items[i]->name, name)) return members.items[i];
    return NULL;
}

/* The declaration that stands for an associated type: of those that do not repeat an inherited one, the first. */
static const Dcl *assoc_root(OneCx *cx, DclList family, StrView name) {
    const Dcl *best = NULL;
    bool known = true, class_bound;
    for (uint32_t i = 0; i < family.count; i++) {
        const Dcl *own = own_assoc(cx, family.items[i], name, &known);
        DclList above;
        if (!own || (best && ty_decl_compare(cx, best->parent, own->parent) < 0)) continue;
        if (!dcl_proto_family(cx, family.items[i], &above, &class_bound)) return NULL;
        bool repeats = false;
        for (uint32_t k = 1; k < above.count && !repeats; k++) repeats = own_assoc(cx, above.items[k], name, &known) != NULL;
        if (!repeats) best = own;
    }
    return known ? best : NULL;
}

/* Asks only what the clauses of the protocol say. Its rules can depend on the very type that is being made. */
bool ty_name_facts(OneCx *cx, const Dcl *proto) {
    TyName *n = (TyName *)(uintptr_t)ty_name(cx, proto);
    if (n->primary_roots) return true;
    DclList family;
    bool class_bound;
    if (proto->kind != DCL_PROTOCOL || !dcl_proto_family(cx, proto, &family, &class_bound)) return false;
    const Dcl **roots = ONE_NEW_N(ty_table(cx)->arena, const Dcl *, n->primary_count + 1);
    for (uint32_t i = 0; i < n->primary_count; i++)
        if (!(roots[i] = assoc_root(cx, family, n->primary[i]))) return false;
    n->primary_roots = roots;
    n->family = family;
    n->class_bound = class_bound;
    return true;
}

/* ---- What occurs in a type ---- */

uint32_t ty_depth(const Ty *t) { return ((const TyNode *)(const void *)t)->depth; }

typedef struct Inside { uint32_t flags, depth; } Inside;

static void see(Inside *in, const Ty *t) {
    if (!t) return;
    uint32_t depth = ((const TyNode *)(const void *)t)->depth;
    in->flags |= t->flags;
    if (depth > in->depth) in->depth = depth;
}

static void see_types(Inside *in, const Ty *const *types, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) see(in, types[i]);
}

static void see_slots(Inside *in, const IrSlotTy *slots, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) see(in, slots[i].ty);
}

static void see_lfunc(Inside *in, const IrSig *s) {
    see_slots(in, s->params, s->param_count);
    see_slots(in, s->results, s->result_count);
    see_slots(in, s->yields, s->yield_count);
    if (s->error) see(in, s->error->ty);
}

static void see_func(Inside *in, const TyFunc *f) {
    see(in, f->result);
    for (uint32_t i = 0; i < f->param_count; i++) see(in, f->params[i].type);
    see(in, f->thrown);
    see(in, f->global_actor);
}

static void see_exist(Inside *in, const Ty *t) {
    see(in, t->as.exist.superclass);
    for (uint32_t i = 0; i < t->as.exist.req_count; i++) see(in, t->as.exist.reqs[i].type);
}

static void see_substs(Inside *in, const Substs *subs) {
    if (subs) see_types(in, subs->types, subs->sig->param_count);
}

/* What the parts of a type have. */
static Inside inside(const Ty *t) {
    Inside in = {0, 0};
    switch (t->kind) {
    case TY_NOMINAL: see_types(&in, t->as.nominal.args, t->as.nominal.arg_count); break;
    case TY_TUPLE:
        for (uint32_t i = 0; i < t->as.tuple.count; i++) see(&in, t->as.tuple.elems[i].type);
        break;
    case TY_FUNC: see_func(&in, &t->as.func); break;
    case TY_LFUNC: see_lfunc(&in, t->as.lfunc); break;
    case TY_EXIST: see_exist(&in, t); break;
    case TY_ASSOC: see(&in, t->as.assoc.base); break;
    case TY_OPAQUE: see_substs(&in, t->as.opaque.subs); break;
    case TY_OPENED: see(&in, t->as.opened.exist); break;
    case TY_PACK: see_types(&in, t->as.pack.elems, t->as.pack.count); break;
    case TY_REF: see(&in, t->as.ref.type); break;
    case TY_METATYPE: case TY_EXIST_META: case TY_PACK_EXPANSION: case TY_SELF: case TY_ERROR_BOX: case TY_BLOCK_STORAGE:
        see(&in, t->as.inner);
        if (t->kind == TY_PACK_EXPANSION) see(&in, t->as.repeat_pack);
        break;
    /* The pack of an element is left out: the element is no parameter. */
    case TY_UNKNOWN: case TY_BUILTIN: case TY_PARAM: case TY_PACK_ELEMENT: case TY_INTEGER: case TY_KIND_COUNT: break;
    }
    return in;
}

/* What a type has by itself. */
static uint32_t own_flags(const Ty *t) {
    switch (t->kind) {
    case TY_UNKNOWN: return TY_HAS_UNKNOWN;
    case TY_LFUNC: case TY_BLOCK_STORAGE: return TY_HAS_LOWERED;
    case TY_METATYPE: return t->meta ? TY_HAS_LOWERED : 0;
    case TY_EXIST_META: return TY_HAS_EXIST | (t->meta ? TY_HAS_LOWERED : 0);
    case TY_EXIST: return TY_HAS_EXIST;
    case TY_PARAM: return TY_HAS_PARAM | (t->as.param.is_pack ? TY_HAS_PACK : 0);
    case TY_ASSOC: return TY_HAS_ASSOC;
    case TY_OPAQUE: return TY_HAS_OPAQUE;
    case TY_OPENED: return TY_HAS_OPENED;
    case TY_PACK: case TY_PACK_EXPANSION: return TY_HAS_PACK;
    case TY_SELF: return TY_HAS_SELF;
    case TY_PACK_ELEMENT: return TY_HAS_PACK_ELEMENT;
    case TY_NOMINAL: case TY_TUPLE: case TY_FUNC: case TY_REF: case TY_ERROR_BOX: case TY_BUILTIN: case TY_INTEGER:
    case TY_KIND_COUNT: break;
    }
    return 0;
}

/* ---- Hash and equality of one level; what is below is interned already ---- */

static uint64_t hash_func(uint64_t h, const TyFunc *f) {
    for (uint32_t i = 0; i < f->param_count; i++) {
        const TyParam *p = &f->params[i];
        h = ty_mix_ptr(h, p->type);
        h = ty_mix(h, (uint64_t)p->own << 4 | (uint64_t)p->variadic << 3 | (uint64_t)p->autoclosure << 2 |
                          (uint64_t)p->isolated << 1 | (uint64_t)p->sending);
    }
    h = ty_mix_ptr(ty_mix_ptr(ty_mix_ptr(h, f->result), f->thrown), f->global_actor);
    return ty_mix(h, (uint64_t)f->iso << 8 | (uint64_t)f->rep << 4 | (uint64_t)f->async << 3 |
                         (uint64_t)f->sendable << 2 | (uint64_t)f->escaping << 1 | (uint64_t)f->sending_result);
}

static uint64_t hash_reqs(uint64_t h, const GenReq *reqs, uint32_t count) {
    for (uint32_t i = 0; i < count; i++)
        h = ty_mix_ptr(ty_mix_ptr(ty_mix_ptr(ty_mix(h, reqs[i].kind), reqs[i].subject), reqs[i].proto), reqs[i].type);
    return h;
}

static uint64_t hash_types(uint64_t h, const Ty *const *types, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) h = ty_mix_ptr(h, types[i]);
    return ty_mix(h, count);
}

static uint64_t hash_exist(uint64_t h, const Ty *t) {
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++) h = ty_mix_ptr(h, t->as.exist.protos[i]);
    h = ty_mix(ty_mix_ptr(h, t->as.exist.superclass), (uint64_t)t->as.exist.inverses << 1 | t->as.exist.any_object);
    return hash_reqs(h, t->as.exist.reqs, t->as.exist.req_count);
}

static uint64_t hash_type(const Ty *t) {
    uint64_t h = ty_mix(ty_mix(7, t->kind), t->meta);
    switch (t->kind) {
    case TY_BUILTIN: return ty_mix_sv(h, t->as.builtin);
    case TY_NOMINAL: return hash_types(ty_mix_ptr(h, t->as.nominal.decl), t->as.nominal.args, t->as.nominal.arg_count);
    case TY_TUPLE:
        for (uint32_t i = 0; i < t->as.tuple.count; i++)
            h = ty_mix_ptr(ty_mix_sv(h, t->as.tuple.elems[i].label), t->as.tuple.elems[i].type);
        return h;
    case TY_FUNC: return hash_func(h, &t->as.func);
    case TY_LFUNC: return ty_mix_ptr(h, t->as.lfunc);
    case TY_METATYPE: case TY_EXIST_META: case TY_PACK_EXPANSION: case TY_SELF: case TY_ERROR_BOX: case TY_BLOCK_STORAGE:
        if (t->kind == TY_PACK_EXPANSION && t->as.repeat_pack) h = ty_mix_ptr(h, t->as.repeat_pack);
        return ty_mix_ptr(h, t->as.inner);
    case TY_EXIST: return hash_exist(h, t);
    case TY_PARAM: return ty_mix(ty_mix(ty_mix(h, t->as.param.depth), t->as.param.index), t->as.param.is_pack);
    case TY_ASSOC: return ty_mix_ptr(ty_mix_ptr(h, t->as.assoc.base), t->as.assoc.assoc);
    case TY_OPAQUE: return ty_mix_ptr(ty_mix(ty_mix_ptr(h, t->as.opaque.owner), t->as.opaque.index), t->as.opaque.subs);
    case TY_OPENED: return ty_mix_ptr(ty_mix(h, t->as.opened.id), t->as.opened.exist);
    case TY_PACK: return hash_types(h, t->as.pack.elems, t->as.pack.count);
    case TY_REF: return ty_mix_ptr(ty_mix(h, t->as.ref.kind), t->as.ref.type);
    case TY_INTEGER: return ty_mix(h, (uint64_t)t->as.integer);
    case TY_PACK_ELEMENT: return ty_mix_ptr(ty_mix(h, t->as.pack_element.id), t->as.pack_element.pack);
    case TY_UNKNOWN: case TY_KIND_COUNT: break;
    }
    return h;
}

static bool same_types(const Ty *const *a, const Ty *const *b, uint32_t count) {
    return !count || !memcmp(a, b, count * sizeof *a);
}

static bool same_reqs(const GenReq *a, const GenReq *b, uint32_t count) {
    for (uint32_t i = 0; i < count; i++)
        if (a[i].kind != b[i].kind || a[i].subject != b[i].subject || a[i].proto != b[i].proto || a[i].type != b[i].type)
            return false;
    return true;
}

static bool same_func(const TyFunc *a, const TyFunc *b) {
    if (a->param_count != b->param_count || a->result != b->result || a->thrown != b->thrown ||
        a->global_actor != b->global_actor || a->iso != b->iso || a->rep != b->rep || a->async != b->async ||
        a->sendable != b->sendable || a->escaping != b->escaping || a->sending_result != b->sending_result)
        return false;
    for (uint32_t i = 0; i < a->param_count; i++) {
        const TyParam *p = &a->params[i], *q = &b->params[i];
        if (p->type != q->type || p->own != q->own || p->variadic != q->variadic || p->autoclosure != q->autoclosure ||
            p->isolated != q->isolated || p->sending != q->sending)
            return false;
    }
    return true;
}

static bool same_tuple(const Ty *a, const Ty *b) {
    if (a->as.tuple.count != b->as.tuple.count) return false;
    for (uint32_t i = 0; i < a->as.tuple.count; i++) {
        const TyElem *p = &a->as.tuple.elems[i], *q = &b->as.tuple.elems[i];
        if (p->type != q->type || !sv_eq(p->label, q->label)) return false;
    }
    return true;
}

static bool same_exist(const Ty *a, const Ty *b) {
    return a->as.exist.proto_count == b->as.exist.proto_count && a->as.exist.superclass == b->as.exist.superclass &&
           a->as.exist.any_object == b->as.exist.any_object && a->as.exist.req_count == b->as.exist.req_count &&
           a->as.exist.inverses == b->as.exist.inverses &&
           (!a->as.exist.proto_count ||
            !memcmp(a->as.exist.protos, b->as.exist.protos, a->as.exist.proto_count * sizeof *a->as.exist.protos)) &&
           same_reqs(a->as.exist.reqs, b->as.exist.reqs, a->as.exist.req_count);
}

static bool same_type(const Ty *a, const Ty *b) {
    if (a->kind != b->kind || a->meta != b->meta) return false;
    switch (a->kind) {
    case TY_BUILTIN: return sv_eq(a->as.builtin, b->as.builtin);
    case TY_NOMINAL:
        return a->as.nominal.decl == b->as.nominal.decl && a->as.nominal.arg_count == b->as.nominal.arg_count &&
               same_types(a->as.nominal.args, b->as.nominal.args, a->as.nominal.arg_count);
    case TY_TUPLE: return same_tuple(a, b);
    case TY_FUNC: return same_func(&a->as.func, &b->as.func);
    case TY_LFUNC: return a->as.lfunc == b->as.lfunc;
    case TY_METATYPE: case TY_EXIST_META: case TY_PACK_EXPANSION: case TY_SELF: case TY_ERROR_BOX: case TY_BLOCK_STORAGE:
        return a->as.inner == b->as.inner && (a->kind != TY_PACK_EXPANSION || a->as.repeat_pack == b->as.repeat_pack);
    case TY_EXIST: return same_exist(a, b);
    case TY_PARAM:
        return a->as.param.depth == b->as.param.depth && a->as.param.index == b->as.param.index &&
               a->as.param.is_pack == b->as.param.is_pack;
    case TY_ASSOC: return a->as.assoc.base == b->as.assoc.base && a->as.assoc.assoc == b->as.assoc.assoc;
    case TY_OPAQUE:
        return a->as.opaque.owner == b->as.opaque.owner && a->as.opaque.index == b->as.opaque.index &&
               a->as.opaque.subs == b->as.opaque.subs;
    case TY_OPENED: return a->as.opened.id == b->as.opened.id && a->as.opened.exist == b->as.opened.exist;
    case TY_PACK:
        return a->as.pack.count == b->as.pack.count && same_types(a->as.pack.elems, b->as.pack.elems, a->as.pack.count);
    case TY_REF: return a->as.ref.kind == b->as.ref.kind && a->as.ref.type == b->as.ref.type;
    case TY_INTEGER: return a->as.integer == b->as.integer;
    case TY_PACK_ELEMENT:
        return a->as.pack_element.id == b->as.pack_element.id && a->as.pack_element.pack == b->as.pack_element.pack;
    case TY_UNKNOWN: return true;
    case TY_KIND_COUNT: break;
    }
    return false;
}

/* The lists of a type that is new: they belong to the caller so far. */
static void own_lists(Arena *arena, Ty *t) {
    switch (t->kind) {
    case TY_BUILTIN: t->as.builtin = arena_copy_sv(arena, t->as.builtin); break;
    case TY_NOMINAL: t->as.nominal.args = COPY(arena, t->as.nominal.args, t->as.nominal.arg_count); break;
    case TY_TUPLE: {
        TyElem *elems = COPY(arena, t->as.tuple.elems, t->as.tuple.count);
        for (uint32_t i = 0; i < t->as.tuple.count; i++) elems[i].label = arena_copy_sv(arena, elems[i].label);
        t->as.tuple.elems = elems;
        break;
    }
    case TY_FUNC: t->as.func.params = COPY(arena, t->as.func.params, t->as.func.param_count); break;
    case TY_EXIST:
        t->as.exist.protos = COPY(arena, t->as.exist.protos, t->as.exist.proto_count);
        t->as.exist.reqs = COPY(arena, t->as.exist.reqs, t->as.exist.req_count);
        break;
    case TY_PACK: t->as.pack.elems = COPY(arena, t->as.pack.elems, t->as.pack.count); break;
    default: break;
    }
}

static const Ty *intern(OneCx *cx, const Ty *t) {
    TyTable *table = ty_table(cx);
    uint64_t h = hash_type(t);
    uint32_t at = 0;
    for (const Ty *old; (old = ty_map_next(&table->types, h, &at)); )
        if (same_type(old, t)) return old;
    Inside in = inside(t);
    if (in.depth >= TY_NESTED_MOST) return ty_unknown(cx);
    TyNode *n = ONE_NEW(table->arena, TyNode);
    n->ty = *t;
    n->table = table;
    own_lists(table->arena, &n->ty);
    n->ty.flags = in.flags | own_flags(t);
    n->depth = in.depth + 1;
    n->ty.id = table->type_count++;
    ty_map_add(table->arena, &table->types, h, &n->ty);
    return &n->ty;
}

/* ---- Making types ---- */

const Ty *ty_unknown(OneCx *cx) {
    Ty t = {.kind = TY_UNKNOWN};
    return intern(cx, &t);
}

/* An empty place in what a caller hands in is something it did not know. */
static const Ty *or_unknown(OneCx *cx, const Ty *t) { return t ? t : ty_unknown(cx); }

static const Ty *with_inner(OneCx *cx, TyKind kind, const Ty *inner) {
    Ty t = {.kind = kind};
    t.as.inner = or_unknown(cx, inner);
    return intern(cx, &t);
}

const Ty *ty_builtin(OneCx *cx, const char *name) {
    Ty t = {.kind = TY_BUILTIN};
    t.as.builtin = sv_from_cstr(name);
    return intern(cx, &t);
}

const Ty *ty_nominal(OneCx *cx, const Dcl *decl, const Ty *const *args, uint32_t arg_count) {
    if (!decl) return ty_unknown(cx);
    ty_name(cx, decl);
    for (uint32_t i = 0; i < arg_count; i++)
        if (!args[i]) return ty_unknown(cx);
    Ty t = {.kind = TY_NOMINAL};
    t.as.nominal.decl = decl;
    t.as.nominal.args = args;
    t.as.nominal.arg_count = arg_count;
    return intern(cx, &t);
}

const Ty *ty_tuple(OneCx *cx, const TyElem *elems, uint32_t count) {
    for (uint32_t i = 0; i < count; i++)
        if (!elems[i].type) return ty_unknown(cx);
    if (count == 1 && !elems[0].label.len && elems[0].type->kind != TY_PACK_EXPANSION) return elems[0].type;
    Ty t = {.kind = TY_TUPLE};
    t.as.tuple.elems = elems;
    t.as.tuple.count = count;
    return intern(cx, &t);
}

const Ty *ty_void(OneCx *cx) { return ty_tuple(cx, NULL, 0); }

static const Ty *bug(OneCx *cx, const char *text) {
    one_refuse(cx, ONE_CHECK, ONE_WHY_BUG, ONE_CAP_COUNT, one_no_loc(), "%s", text);
    return ty_unknown(cx);
}

const Ty *ty_func(OneCx *cx, const TyFunc *f) {
    Ty t = {.kind = TY_FUNC};
    t.as.func = *f;
    TyFunc *n = &t.as.func;
    n->result = or_unknown(cx, f->result);
    bool isolated = false;
    for (uint32_t i = 0; i < f->param_count; i++) {
        if (!f->params[i].type) return ty_unknown(cx);
        isolated |= f->params[i].isolated;
    }
    if (isolated && n->iso != TY_ISO_NONE && n->iso != TY_ISO_PARAM)
        return bug(cx, "a function type with an isolated parameter and another isolation");
    if (isolated) n->iso = TY_ISO_PARAM;
    else if (n->iso == TY_ISO_PARAM) return bug(cx, "a function type isolated to a parameter that it does not have");
    if (n->iso != TY_ISO_GLOBAL_ACTOR) n->global_actor = NULL;
    else if (!n->global_actor) return bug(cx, "a function type isolated to a global actor that is not given");
    if (n->thrown && ty_is_never(cx, n->thrown)) n->thrown = NULL;
    return intern(cx, &t);
}

const Ty *ty_lfunc(OneCx *cx, const struct IrSig *sig) {
    if (!sig) return ty_unknown(cx);
    Ty t = {.kind = TY_LFUNC};
    t.as.lfunc = sig;
    return intern(cx, &t);
}

const Ty *ty_metatype_exact(OneCx *cx, const Ty *instance) { return with_inner(cx, TY_METATYPE, instance); }

const Ty *ty_metatype(OneCx *cx, const Ty *instance) {
    const bool open = ty_is(instance, TY_EXIST) || ty_is(instance, TY_EXIST_META);
    return with_inner(cx, open ? TY_EXIST_META : TY_METATYPE, instance);
}

const Ty *ty_metatype_as(OneCx *cx, const Ty *metatype, TyMetaRep rep) {
    if (!ty_is(metatype, TY_METATYPE) && !ty_is(metatype, TY_EXIST_META))
        return bug(cx, "a metatype representation for a type that is no metatype");
    if (metatype->kind == TY_EXIST_META && rep == TY_META_THIN) return bug(cx, "a thin metatype of an existential");
    Ty t = {.kind = metatype->kind, .meta = rep};
    t.as.inner = metatype->as.inner;
    return intern(cx, &t);
}

const Ty *ty_param(OneCx *cx, uint32_t depth, uint32_t index, bool is_pack) {
    Ty t = {.kind = TY_PARAM};
    t.as.param.depth = depth;
    t.as.param.index = index;
    t.as.param.is_pack = is_pack;
    return intern(cx, &t);
}

const Ty *ty_assoc_raw(OneCx *cx, const Ty *base, const Dcl *assoc) {
    if (!base || !assoc || !ty_known(base) || !ty_is_param_like(base)) return ty_unknown(cx);
    ty_name(cx, assoc->parent);
    Ty t = {.kind = TY_ASSOC};
    t.as.assoc.base = base;
    t.as.assoc.assoc = assoc;
    return intern(cx, &t);
}

const Ty *ty_opaque(OneCx *cx, const Dcl *owner, uint32_t index, const Substs *subs) {
    if (!owner) return ty_unknown(cx);
    ty_name(cx, owner);
    Ty t = {.kind = TY_OPAQUE};
    t.as.opaque.owner = owner;
    t.as.opaque.index = index;
    t.as.opaque.subs = subs;
    return intern(cx, &t);
}

const Ty *ty_opened(OneCx *cx, uint32_t id, const Ty *exist) {
    if (!ty_is(exist, TY_EXIST)) return ty_unknown(cx);
    Ty t = {.kind = TY_OPENED};
    t.as.opened.id = id;
    t.as.opened.exist = exist;
    return intern(cx, &t);
}

const Ty *ty_pack(OneCx *cx, const Ty *const *elems, uint32_t count) {
    for (uint32_t i = 0; i < count; i++)
        if (!elems[i]) return ty_unknown(cx);
    Ty t = {.kind = TY_PACK};
    t.as.pack.elems = elems;
    t.as.pack.count = count;
    return intern(cx, &t);
}

const Ty *ty_pack_expansion(OneCx *cx, const Ty *pattern) { return with_inner(cx, TY_PACK_EXPANSION, pattern); }

const Ty *ty_pack_expansion_over(OneCx *cx, const Ty *pattern, const Ty *pack) {
    if (!pack || ty_first_pack(pattern)) return ty_pack_expansion(cx, pattern);
    if (!ty_is(pack, TY_PARAM) || !pack->as.param.is_pack) return ty_unknown(cx);
    Ty t = {.kind = TY_PACK_EXPANSION};
    t.as.inner = or_unknown(cx, pattern);
    t.as.repeat_pack = pack;
    return intern(cx, &t);
}

const Ty *ty_dynamic_self(OneCx *cx, const Ty *cls) {
    return ty_is(cls, TY_SELF) ? cls : with_inner(cx, TY_SELF, cls);
}

const Ty *ty_ref(OneCx *cx, TyRefKind kind, const Ty *type) {
    Ty t = {.kind = TY_REF};
    t.as.ref.kind = kind;
    t.as.ref.type = or_unknown(cx, type);
    return intern(cx, &t);
}

const Ty *ty_integer(OneCx *cx, int64_t value) {
    Ty t = {.kind = TY_INTEGER};
    t.as.integer = value;
    return intern(cx, &t);
}

/* The number that a generic argument is, written as any integer literal. False: none, or none that fits an Int. */
static bool written_number(StrView text, int64_t *out) {
    const bool minus = text.len && text.ptr[0] == '-';
    uint32_t i = minus, base = 10, digits = 0;
    uint64_t value = 0;
    if (text.len > i + 2 && text.ptr[i] == '0' && (text.ptr[i + 1] == 'x' || text.ptr[i + 1] == 'o' || text.ptr[i + 1] == 'b')) {
        base = text.ptr[i + 1] == 'x' ? 16 : text.ptr[i + 1] == 'o' ? 8 : 2;
        i += 2;
    }
    for (; i < text.len; i++) {
        const char c = text.ptr[i];
        if (c == '_' && digits) continue;
        const uint32_t digit = c >= '0' && c <= '9' ? (uint32_t)(c - '0') : (c | 0x20) >= 'a' && (c | 0x20) <= 'f' ? (uint32_t)((c | 0x20) - 'a' + 10) : 99;
        if (digit >= base || value > (UINT64_MAX - digit) / base) return false;
        value = value * base + digit;
        digits++;
    }
    if (!digits || value > (uint64_t)INT64_MAX + minus) return false;
    *out = minus ? (int64_t)(0 - value) : (int64_t)value;
    return true;
}

const Ty *ty_number(OneCx *cx, StrView text) {
    int64_t value;
    return written_number(text, &value) ? ty_integer(cx, value) : NULL;
}

const Ty *ty_optional(OneCx *cx, const Ty *wrapped) {
    const Dcl *optional = dcl_known(cx, DCL_K_OPTIONAL);
    return optional && wrapped ? ty_nominal(cx, optional, &wrapped, 1) : ty_unknown(cx);
}

const Ty *ty_error_box(OneCx *cx, const Ty *type) { return with_inner(cx, TY_ERROR_BOX, type); }

const Ty *ty_pack_element(OneCx *cx, uint32_t id, const Ty *pack) {
    if (!ty_is(pack, TY_PARAM) || !pack->as.param.is_pack) return ty_unknown(cx);
    Ty t = {.kind = TY_PACK_ELEMENT};
    t.as.pack_element.id = id;
    t.as.pack_element.pack = pack;
    return intern(cx, &t);
}

const Ty *ty_block_storage(OneCx *cx, const Ty *lowered_capture) {
    return with_inner(cx, TY_BLOCK_STORAGE, lowered_capture);
}

/* ---- Existentials ---- */

static bool inherits(OneCx *cx, const TyName *q, const Dcl *p) {
    if (dcl_is_known(cx, p, DCL_K_COPYABLE) || dcl_is_known(cx, p, DCL_K_ESCAPABLE)) return false;     /* say nothing */
    for (uint32_t i = 0; i < q->family.count; i++)
        if (q->family.items[i] == p) return true;
    return false;
}

/* Sorted, each once, and without those that another one inherits. False: a protocol is not known. */
static bool minimal_protocols(OneCx *cx, const Dcl *const *protos, uint32_t count, const Dcl **out, uint32_t *out_count,
                              bool *class_bound) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; i++)
        if (!ty_name_facts(cx, protos[i])) return false;
    for (uint32_t i = 0; i < count; i++) {
        *class_bound = *class_bound || ty_name(cx, protos[i])->class_bound;
        bool needed = true;
        for (uint32_t j = 0; j < count && needed; j++) {
            if (protos[j] == protos[i]) needed = j >= i;
            else needed = !inherits(cx, ty_name(cx, protos[j]), protos[i]);
        }
        if (!needed) continue;
        uint32_t at = n++;
        for (; at && ty_decl_compare(cx, protos[i], out[at - 1]) < 0; at--) out[at] = out[at - 1];
        out[at] = protos[i];
    }
    *out_count = n;
    return true;
}

static int compare_reqs(OneCx *cx, const GenReq *a, const GenReq *b) {
    int c = ty_dependent_compare(cx, a->subject, b->subject);
    return c ? c : (int)a->kind - (int)b->kind;
}

const Ty *ty_exist(OneCx *cx, const Dcl *const *protos, uint32_t proto_count, const Ty *superclass, bool any_object,
                   const GenReq *reqs, uint32_t req_count) {
    if (superclass && !proto_count) return superclass;
    const Dcl **sorted = ONE_NEW_N(cx->scratch, const Dcl *, proto_count + 1);
    GenReq *ordered = ONE_NEW_N(cx->scratch, GenReq, req_count + 1);
    uint32_t count = 0, kept = 0;
    any_object |= superclass != NULL;
    if (!minimal_protocols(cx, protos, proto_count, sorted, &count, &any_object)) return ty_unknown(cx);
    for (uint32_t i = 0; i < req_count; i++) {
        if (reqs[i].kind != GEN_SAME_TYPE || !ty_is(reqs[i].subject, TY_ASSOC) || !reqs[i].type) return ty_unknown(cx);
        uint32_t at = kept;
        while (at && compare_reqs(cx, &reqs[i], &ordered[at - 1]) < 0) at--;
        if (at && !compare_reqs(cx, &reqs[i], &ordered[at - 1])) {
            if (ordered[at - 1].type != reqs[i].type) return ty_unknown(cx);
            continue;
        }
        memmove(&ordered[at + 1], &ordered[at], (kept++ - at) * sizeof *ordered);
        ordered[at] = reqs[i];
    }
    Ty t = {.kind = TY_EXIST};
    t.as.exist.protos = sorted;
    t.as.exist.proto_count = count;
    t.as.exist.superclass = superclass;
    t.as.exist.any_object = any_object;
    t.as.exist.reqs = ordered;
    t.as.exist.req_count = kept;
    return intern(cx, &t);
}

const Ty *ty_exist_inverse(OneCx *cx, uint32_t inverses) {
    Ty t = {.kind = TY_EXIST};
    t.as.exist.inverses = (uint8_t)(inverses & (TY_NOT_COPYABLE | TY_NOT_ESCAPABLE));
    return intern(cx, &t);
}

/* ---- Signatures, substitutions, conformances ---- */

static uint64_t hash_sig(const GenSig *s) {
    uint64_t h = 11;
    for (uint32_t i = 0; i < s->depth_count; i++) h = ty_mix(h, s->depth_counts[i]);
    for (uint32_t i = 0; i < s->param_count; i++) {
        const GenParam *p = &s->params[i];
        h = ty_mix(h, (uint64_t)p->is_pack << 3 | (uint64_t)p->is_value << 2 | (uint64_t)p->not_copyable << 1 |
                          (uint64_t)p->not_escapable);
    }
    return hash_reqs(h, s->reqs, s->req_count);
}

static bool same_params(const GenParam *a, const GenParam *b, uint32_t count) {
    for (uint32_t i = 0; i < count; i++)
        if (a[i].is_pack != b[i].is_pack || a[i].is_value != b[i].is_value || a[i].not_copyable != b[i].not_copyable ||
            a[i].not_escapable != b[i].not_escapable)
            return false;
    return true;
}

static bool same_sig(const GenSig *a, const GenSig *b) {
    return a->depth_count == b->depth_count && a->param_count == b->param_count && a->req_count == b->req_count &&
           (!a->depth_count || !memcmp(a->depth_counts, b->depth_counts, a->depth_count * sizeof *a->depth_counts)) &&
           same_params(a->params, b->params, a->param_count) && same_reqs(a->reqs, b->reqs, a->req_count);
}

const GenSig *ty_find_sig(OneCx *cx, const GenSig *sig) {
    uint64_t h = hash_sig(sig);
    uint32_t at = 0;
    for (const GenSig *old; (old = ty_map_next(&ty_table(cx)->sigs, h, &at)); )
        if (same_sig(old, sig)) return old;
    return NULL;
}

const GenSig *ty_intern_sig(OneCx *cx, const GenSig *sig) {
    TyTable *table = ty_table(cx);
    uint64_t h = hash_sig(sig);
    const GenSig *known = ty_find_sig(cx, sig);
    if (known) return known;
    TySigNode *n = ONE_NEW(table->arena, TySigNode);
    n->sig = *sig;
    n->table = table;
    n->sig.depth_counts = COPY(table->arena, sig->depth_counts, sig->depth_count);
    n->sig.params = COPY(table->arena, sig->params, sig->param_count);
    n->sig.reqs = COPY(table->arena, sig->reqs, sig->req_count);
    n->sig.conf_count = 0;
    for (uint32_t i = 0; i < sig->req_count; i++) {
        n->sig.conf_count += sig->reqs[i].kind == GEN_CONFORMS;
        if (sig->reqs[i].proto) ty_name(cx, sig->reqs[i].proto);
    }
    n->sig.id = table->sig_count++;
    ty_map_add(table->arena, &table->sigs, h, &n->sig);
    return &n->sig;
}

const Substs *ty_substs_with(OneCx *cx, const GenSig *sig, const Ty *const *types, const Conf *const *confs) {
    if (!sig) return NULL;
    TyTable *table = ty_table(cx);
    uint64_t h = hash_types(ty_mix_ptr(13, sig), types, sig->param_count);
    for (uint32_t i = 0; i < sig->param_count; i++)
        if (!types[i] || !ty_known(types[i])) return NULL;
    for (uint32_t i = 0; i < sig->conf_count; i++) {
        if (!confs[i]) return NULL;
        h = ty_mix_ptr(h, confs[i]);
    }
    uint32_t at = 0;
    for (const Substs *old; (old = ty_map_next(&table->substs, h, &at)); )
        if (old->sig == sig && same_types(old->types, types, sig->param_count) &&
            (!sig->conf_count || !memcmp(old->confs, confs, sig->conf_count * sizeof *confs)))
            return old;
    TySubstsNode *n = ONE_NEW(table->arena, TySubstsNode);
    n->table = table;
    n->subs.sig = sig;
    n->subs.types = COPY(table->arena, types, sig->param_count);
    n->subs.confs = COPY(table->arena, confs, sig->conf_count);
    n->subs.id = table->substs_count++;
    ty_map_add(table->arena, &table->substs, h, &n->subs);
    return &n->subs;
}

static bool conf_is_plain(OneCx *cx, const Conf *c) {
    if (c->kind == CONF_INHERITED) return ((const TyConfNode *)(const void *)c->base)->plain;
    if (c->kind == CONF_PACK) {
        for (uint32_t i = 0; i < c->elem_count; i++)
            if (!((const TyConfNode *)(const void *)c->elems[i])->plain) return false;
        return true;
    }
    if (c->kind != CONF_CONCRETE) return true;
    const DclConf *found = NULL;
    const Dcl *d = ty_decl(c->type);
    for (uint32_t i = 0; c->subs && i < c->subs->sig->conf_count; i++)
        if (!((const TyConfNode *)(const void *)c->subs->confs[i])->plain) return false;
    return d && dcl_find_conformance(cx, d, c->proto, &found) && found == c->stated;
}

static bool same_conf(const Conf *a, const Conf *b) {
    return a->kind == b->kind && a->type == b->type && a->proto == b->proto && a->stated == b->stated &&
           a->subs == b->subs && a->base == b->base && a->elem_count == b->elem_count &&
           (!a->elem_count || !memcmp(a->elems, b->elems, a->elem_count * sizeof *a->elems));
}

const Conf *ty_intern_conf(OneCx *cx, const Conf *conf) {
    TyTable *table = ty_table(cx);
    uint64_t h = ty_mix_ptr(ty_mix_ptr(ty_mix(17, conf->kind), conf->type), conf->proto);
    h = ty_mix_ptr(ty_mix_ptr(ty_mix_ptr(h, conf->stated), conf->subs), conf->base);
    for (uint32_t i = 0; i < conf->elem_count; i++) h = ty_mix_ptr(h, conf->elems[i]);
    uint32_t at = 0;
    for (const Conf *old; (old = ty_map_next(&table->confs, h, &at)); )
        if (same_conf(old, conf)) return old;
    TyConfNode *n = ONE_NEW(table->arena, TyConfNode);
    n->conf = *conf;
    n->table = table;
    n->conf.elems = COPY(table->arena, conf->elems, conf->elem_count);
    n->conf.flags = conf->type->flags;
    Inside in = {0, 0};
    see_substs(&in, conf->subs);
    n->conf.flags |= in.flags;
    n->conf.id = table->conf_count++;
    n->plain = conf_is_plain(cx, &n->conf);
    ty_name(cx, conf->proto);
    ty_map_add(table->arena, &table->confs, h, &n->conf);
    return &n->conf;
}
