/*
 * dcl_lists.c: the store behind the ordered lists of dcl.h, stored properties and enum cases, and what the files
 * dcl_vtable.c to dcl_opaque.c have in common.
 */
#include "dcl_lists.h"
#include "dcl_in.h"
#include "sdk_image.h"

#include <stdlib.h>
#include <string.h>

/* ---- The store ---- */

typedef struct DlEntry { const void *a, *b; DlCell *cell; } DlEntry;

struct DclLists {
    DlEntry *entries;               /* open addressing, `cap` is a power of two */
    uint32_t cap, used;
    uint32_t depth;                 /* open questions */
    uint32_t cycle_to;              /* the outermost open question that was asked again; UINT32_MAX: none */
    bool complete;                  /* the members of all files are entered */
    ONE_VEC(DlCell *) too_early;    /* what was not known before that */
};

static struct DclLists *lists_of(OneCx *cx) {
    OneModule *m = cx->module;
    if (!m->lists) {
        m->lists = ONE_NEW(m->arena, struct DclLists);
        m->lists->cycle_to = UINT32_MAX;
    }
    return m->lists;
}

static uint32_t hash_pair(const void *a, const void *b) {
    uint64_t h = (uint64_t)(uintptr_t)a * 0x9e3779b97f4a7c15u;
    h = (h ^ (h >> 32) ^ (uint64_t)(uintptr_t)b) * 0xff51afd7ed558ccdu;
    return (uint32_t)(h >> 32);
}

static DlEntry *find_entry(DlEntry *entries, uint32_t cap, const void *a, const void *b) {
    uint32_t at = hash_pair(a, b) & (cap - 1u);
    while (entries[at].cell && (entries[at].a != a || entries[at].b != b)) at = (at + 1u) & (cap - 1u);
    return &entries[at];
}

static void grow_entries(OneCx *cx, struct DclLists *l) {
    const uint32_t cap = l->cap ? l->cap * 2u : 256u;
    DlEntry *entries = ONE_NEW_N(dl_arena(cx), DlEntry, cap);
    for (uint32_t i = 0; i < l->cap; i++) {
        const DlEntry *e = &l->entries[i];
        if (e->cell) *find_entry(entries, cap, e->a, e->b) = *e;
    }
    l->entries = entries;
    l->cap = cap;
}

DlCell *dl_cell_of(OneCx *cx, const void *a, const void *b) {
    struct DclLists *l = lists_of(cx);
    if (l->used >= l->cap / 2u) grow_entries(cx, l);
    DlEntry *e = find_entry(l->entries, l->cap, a, b);
    if (!e->cell) {
        *e = (DlEntry){a, b, ONE_NEW(dl_arena(cx), DlCell)};
        l->used++;
    }
    return e->cell;
}

DlCell *dl_cell(OneCx *cx, const void *a, DlTopic topic) {
    static const char topics[DL_TOPIC_COUNT];       /* addresses that are no declaration */
    return dl_cell_of(cx, a, &topics[topic]);
}

/* A type that was asked about while the module was opened gets another extension or its members. An answer that is being
 * worked out right now sees them. */
void dcl_lists_outdated(OneCx *cx, const Dcl *type) {
    static const DlTopic k_topics[] = {DL_STATED, DL_ALL_PROTOCOLS, DL_UNWRITTEN, DL_IMPLEMENTS, DL_IMPLEMENTS_TYPES};
    if (!cx->module->lists) return;
    for (size_t i = 0; i < sizeof(k_topics) / sizeof(k_topics[0]); i++) {
        DlCell *c = dl_cell(cx, type, k_topics[i]);
        if (c->state != DL_OPEN) c->state = DL_NEW;
    }
}

bool dl_open(OneCx *cx, DlCell *c) {
    struct DclLists *l = lists_of(cx);
    if (c->state == DL_OPEN && c->depth < l->cycle_to) l->cycle_to = c->depth;
    if (c->state != DL_NEW) return false;
    c->state = DL_OPEN;
    c->depth = l->depth++;
    return true;
}

bool dl_close(OneCx *cx, DlCell *c, bool known, const void *items, uint32_t count) {
    struct DclLists *l = lists_of(cx);
    l->depth = c->depth;
    const bool waits = l->cycle_to < c->depth;      /* for an answer further out */
    if (!waits) l->cycle_to = UINT32_MAX;
    c->state = known ? DL_KNOWN : waits ? DL_NEW : DL_NOT_KNOWN;
    c->items = known ? items : NULL;
    c->count = known ? count : 0;
    if (c->state == DL_NOT_KNOWN) dl_not_known(cx, c);
    return known;
}

void dl_not_known(OneCx *cx, DlCell *c) {
    struct DclLists *l = lists_of(cx);
    c->state = DL_NOT_KNOWN;
    if (!l->complete) *ONE_PUSH(dl_arena(cx), &l->too_early) = c;
}

void dl_ask_again(OneCx *cx, bool complete) {
    struct DclLists *l = lists_of(cx);
    l->complete = complete;
    for (uint32_t i = 0; i < l->too_early.count; i++) {
        if (l->too_early.items[i]->state == DL_NOT_KNOWN) l->too_early.items[i]->state = DL_NEW;
    }
    l->too_early.count = 0;
}

static uint32_t map_place(const DlMap *m, const Dcl *d) {
    uint32_t at = hash_pair(d, NULL) & (m->cap - 1u);
    while (m->keys[at] && m->keys[at] != d) at = (at + 1u) & (m->cap - 1u);
    return at;
}

uint32_t *dl_map_at(Arena *arena, DlMap *m, const Dcl *d) {
    if (m->count >= m->cap / 2u) {
        const DlMap old = *m;
        m->cap = old.cap ? old.cap * 2u : 16u;
        m->keys = ONE_NEW_N(arena, const Dcl *, m->cap);
        m->values = ONE_NEW_N(arena, uint32_t, m->cap);
        for (uint32_t i = 0; i < old.cap; i++) {
            if (!old.keys[i]) continue;
            const uint32_t at = map_place(m, old.keys[i]);
            m->keys[at] = old.keys[i];
            m->values[at] = old.values[i];
        }
    }
    const uint32_t at = map_place(m, d);
    if (!m->keys[at]) {
        m->keys[at] = d;
        m->count++;
    }
    return &m->values[at];
}

bool dl_add_once(Arena *arena, DlOnce *v, const Dcl *d) {
    uint32_t *seen = dl_map_at(arena, &v->seen, d);
    if (*seen) return false;
    *seen = 1;
    *ONE_PUSH(arena, &v->list) = d;
    return true;
}

bool dl_is_rooted(OneCx *cx, const Dcl *type) {
    if (!dl_is_class(type)) return true;
    DlCell *c = dl_cell(cx, type, DL_ROOTED);
    if (dl_open(cx, c)) {
        const Ty *super = NULL;
        bool known = dcl_superclass(cx, type, &super);
        if (known && super) known = ty_known(super) && ty_decl(super) && dl_is_rooted(cx, ty_decl(super));
        dl_close(cx, c, known, NULL, 0);
    }
    return c->state == DL_KNOWN;
}

/* ---- Fields and cases ---- */

static bool list_answer(const DlCell *c, DclList *out) {
    *out = (DclList){c->items, c->count};
    return c->state == DL_KNOWN;
}

/* The struct for a typedef of an Objective-C object that Swift bridges (String, Data, ...) holds that object, not the
 * bridged value, in a property that nobody can name. */
static bool add_hidden_object(OneCx *cx, const Dcl *type, const DclList *members, DlVec *out) {
    const Dcl *raw = NULL;
    for (uint32_t i = 0; i < members->count && !raw; i++) {
        const Dcl *d = members->items[i];
        if (d->kind == DCL_VAR && !(d->flags & DCL_F_STATIC) && sv_eq_cstr(d->name, "rawValue")) raw = d;
    }
    const Dcl *value = raw ? ty_decl(dcl_type(cx, raw)) : NULL;
    const Dcl *bridgeable = value ? dcl_known(cx, DCL_K_OBJC_BRIDGEABLE) : NULL;
    const DclConf *conf = NULL;
    const bool bridged = dcl_is_known(cx, value, DCL_K_STRING) ||
                         (value && bridgeable && dcl_find_conformance(cx, value, bridgeable, &conf) && conf && !conf->unavailable);
    if (!bridged) return true;
    DclList found;
    const Ty *object = NULL;
    if (dcl_lookup(cx, value, sv_from_cstr("_bridgeToObjectiveC"), &found) && found.count == 1) {
        const Ty *f = dcl_type(cx, found.items[0]);
        if (ty_is(f, TY_FUNC)) object = f->as.func.result;
    }
    if (!ty_known(object) || !ty_decl(object) || !dl_is_class(ty_decl(object)))
        return dcl_unknown(cx, type, "the object behind a bridged C type is not known");
    const Dcl like = {.kind = DCL_VAR, .flags = DCL_F_LET | DCL_F_IMPLICIT, .name = sv_from_cstr("_rawValue"), .parent = type,
                      .access = DCL_INTERNAL, .file = type->file, .image = type->image};
    *ONE_PUSH(dl_arena(cx), out) = dcl_add_fact(cx, &like, object, NULL, NULL, 0, NULL, (DclIso){0});
    return true;
}

typedef struct PlacedField { const Dcl *d; uint64_t bit; uint32_t at; } PlacedField;

static int by_place(const void *a, const void *b) {
    const PlacedField *x = a, *y = b;
    if (x->bit != y->bit) return x->bit < y->bit ? -1 : 1;
    return x->at < y->at ? -1 : x->at > y->at;
}

/* The image lists the fields of a struct that a macro spells by name, not as they lie in memory: the header knows where each
 * one is. */
static bool order_header_fields(OneCx *cx, const Dcl *type, DlVec *fields) {
    PlacedField *all = ONE_NEW_N(cx->scratch, PlacedField, fields->count + 1u);
    bool sorted = true;
    for (uint32_t i = 0; i < fields->count; i++) {
        const SdkForeign *c = dcl_foreign(cx, fields->items[i]);
        if (!c) return dcl_unknown(cx, type, "where a field of a C struct lies is not known");
        all[i] = (PlacedField){fields->items[i], c->flags & SDK_FOREIGN_BITFIELD ? c->offset : (uint64_t)c->offset * 8u, i};
        sorted &= !i || all[i - 1u].bit <= all[i].bit;
    }
    if (sorted) return true;
    qsort(all, fields->count, sizeof *all, by_place);
    for (uint32_t i = 0; i < fields->count; i++) fields->items[i] = all[i].d;
    return true;
}

/* Matches Swift's HasStorageRequest::evaluate for a source property when full dcl_storage is unavailable
 * (e.g., borrow/mutate accessors, tuple-pattern initializer calls, or re-entrant storage queries). */
static bool source_has_storage(OneCx *cx, const Dcl *d, bool *stored) {
    const AstAccessor *accs = NULL;
    uint32_t count = 0;
    bool block = false;
    if (!d->ast || !dcl_storage_ast(d, &accs, &count, NULL, &block)) return false;
    if (dcl_has_attr(dcl_attrs(d), "@_hasStorage")) {
        *stored = d->parent->kind == DCL_STRUCT || d->parent->kind == DCL_CLASS || d->parent->kind == DCL_ACTOR;
        return true;
    }
    if (d->parent->kind == DCL_PROTOCOL || (d->flags & DCL_F_LAZY) || dcl_has_attr(dcl_attrs(d), "@NSManaged")) {
        *stored = false;
        return true;
    }
    for (uint32_t i = 0; i < count; i++) {
        if (!sv_eq_cstr(accs[i].kind, "willSet") && !sv_eq_cstr(accs[i].kind, "didSet")) {
            *stored = false;
            return true;
        }
    }
    if (block && !count) {
        *stored = false;
        return true;
    }
    if (d->flags & DCL_F_OVERRIDE) {
        *stored = false;
        return true;
    }
    if (!dcl_storage_plain(cx, d)) return false;
    *stored = true;
    return true;
}

/* `$defaultActor`, which reflection lists first for an actor, is no declaration: DCL_F_DEFAULT_ACTOR says it. */
static bool collect_fields(OneCx *cx, const Dcl *type, DlVec *out) {
    DclList members;
    if (!dcl_is_type(type)) return dcl_unknown(cx, type, "only types have fields");
    if (type->kind == DCL_ENUM) return true;
    if (type->flags & DCL_F_RESILIENT) return dcl_unknown(cx, type, "its fields may change with the library");
    if (dl_is_class(type) && dcl_foreign(cx, type)) return dcl_unknown(cx, type, "the runtime places its fields");
    if (!dcl_members(cx, type, &members)) return dcl_unknown(cx, type, "its members are not known");
    for (uint32_t i = 0; i < members.count; i++) {
        const Dcl *d = members.items[i];
        DclStorage storage;
        if (d->kind != DCL_VAR || (d->flags & DCL_F_STATIC)) continue;
        if (!dcl_storage(cx, d, &storage)) {
            bool stored = false;
            if (!dcl_from_image(type) && !dcl_from_image(d) && source_has_storage(cx, d, &stored)) {
                if (stored) *ONE_PUSH(dl_arena(cx), out) = d;
                continue;
            }
            return dcl_unknown(cx, type, "whether a property is stored is not known");
        }
        if (storage.maybe_stored) return dcl_unknown(cx, type, "whether a property is stored is not known");
        if (storage.stored) *ONE_PUSH(dl_arena(cx), out) = d;
    }
    const SdkForeign *c = dcl_foreign(cx, type);
    if (c && c->kind == SDK_FOREIGN_STRUCT) return order_header_fields(cx, type, out);
    if (out->count) return true;
    return !c || c->kind != SDK_FOREIGN_NEWTYPE || add_hidden_object(cx, type, &members, out);
}

bool dcl_fields(OneCx *cx, const Dcl *type, DclList *out) {
    DlCell *c = dl_cell(cx, type, DL_FIELDS);
    if (dl_open(cx, c)) {
        DlVec fields = {0};
        const bool known = collect_fields(cx, type, &fields);
        dl_close(cx, c, known, fields.items, fields.count);
    }
    return list_answer(c, out);
}

bool dcl_init_fields(OneCx *cx, const Dcl *type, DclList *out) {
    DlCell *c = dl_cell(cx, type, DL_INIT_FIELDS);
    if (dl_open(cx, c)) {
        DlVec all = {0};
        DclList fields, members;
        const bool known = dcl_fields(cx, type, &fields) && dcl_members(cx, type, &members);
        uint32_t next = 0;
        for (uint32_t i = 0; known && i < members.count; i++) {
            const Dcl *d = members.items[i];
            const bool stored = next < fields.count && fields.items[next] == d;
            next += stored;
            if (stored || (!type->image && dcl_has_init_accessor(d))) *ONE_PUSH(dl_arena(cx), &all) = d;
        }
        const bool same = known && next == fields.count;
        dl_close(cx, c, known, same ? all.items : fields.items, same ? all.count : fields.count);
    }
    return list_answer(c, out);
}

/* In the order of the source. The numbers that the runtime gives them follow from the layout: tl.h. */
bool dcl_cases(OneCx *cx, const Dcl *type, DclList *out) {
    DlCell *c = dl_cell(cx, type, DL_CASES);
    if (dl_open(cx, c)) {
        DlVec cases = {0};
        DclList members = {0};
        const bool known = type->kind != DCL_ENUM || dcl_members(cx, type, &members);
        for (uint32_t i = 0; known && i < members.count; i++) {
            if (members.items[i]->kind == DCL_CASE) *ONE_PUSH(dl_arena(cx), &cases) = members.items[i];
        }
        dl_close(cx, c, known, cases.items, cases.count);
    }
    return list_answer(c, out);
}

/* ---- Facts ---- */

bool dl_has_attr(const Dcl *d, const char *name) {
    if (!d->ast) return false;
    for (uint32_t i = 0; i < d->ast->attrs.count; i++) {
        if (sv_eq_cstr(d->ast->attrs.items[i].name, name)) return true;
    }
    return false;
}

int dl_sv_compare(StrView a, StrView b) {
    const uint32_t shared = a.len < b.len ? a.len : b.len;
    const int c = shared ? memcmp(a.ptr, b.ptr, shared) : 0;
    return c ? c : (a.len > b.len) - (a.len < b.len);
}

int dl_decl_compare(const Dcl *a, const Dcl *b) {
    if (a == b) return 0;
    uint32_t da = 0, db = 0;
    for (const Dcl *d = a; d->parent; d = d->parent) da++;
    for (const Dcl *d = b; d->parent; d = d->parent) db++;
    if (!da || !db) return dl_sv_compare(a->name, b->name);
    const int module = dl_sv_compare(dcl_module_of(a)->name, dcl_module_of(b)->name);
    if (module) return module;
    if (da != db) return da < db ? -1 : 1;
    const int around = dl_decl_compare(a->parent, b->parent);
    return around ? around : dl_sv_compare(a->name, b->name);
}

bool dl_same_name(OneCx *cx, const Dcl *a, const Dcl *b, bool *known) {
    if (a->kind != b->kind || !sv_eq(a->name, b->name) || ((a->flags ^ b->flags) & DCL_F_STATIC)) return false;
    if (a->kind == DCL_VAR || a->kind == DCL_ASSOC || a->kind == DCL_TYPEALIAS) return true;
    const DclParam *pa, *pb;
    uint32_t na, nb;
    if (!dcl_params(cx, a, &pa, &na) || !dcl_params(cx, b, &pb, &nb)) {
        *known = false;
        return false;
    }
    if (na != nb) return false;
    for (uint32_t i = 0; i < na; i++) {
        if (!sv_eq(pa[i].label, pb[i].label)) return false;
    }
    return true;
}

/* A value that cannot be copied is lent by a coroutine, whatever the source says; others where it says `@_borrowed`. */
static bool is_lent(OneCx *cx, const Dcl *storage, bool *known) {
    if (dcl_has_attr(dcl_attrs(storage), "@_borrowed")) return true;
    const Ty *t = dcl_type(cx, storage);
    const GenSig *sig;
    if (storage->kind == DCL_SUBSCRIPT && ty_is(t, TY_FUNC)) t = t->as.func.result;
    if (ty_is(t, TY_NOMINAL) && !t->as.nominal.arg_count) return (t->as.nominal.decl->flags & DCL_F_NONCOPYABLE) != 0;
    const Dcl *copyable = dcl_known(cx, DCL_K_COPYABLE);
    if (!ty_known(t)) {
        if (!dcl_why(cx, storage)[0]) (void)dcl_unknown(cx, storage, "whether its value can be copied is not known");
        return *known = false;
    }
    if (!copyable) return *known = dcl_unknown(cx, storage, "whether its value can be copied is not known");
    if (!dcl_sig(cx, storage, &sig)) {
        if (!dcl_why(cx, storage)[0]) (void)dcl_unknown(cx, storage, "whether its value can be copied is not known");
        return *known = false;
    }
    const TyAnswer can = ty_conforms(cx, t, copyable, sig, NULL);
    if (can == TY_CANNOT_TELL) return *known = dcl_unknown(cx, storage, "whether its value can be copied is not known");
    return can == TY_NO;
}

bool dl_entry_accessors(OneCx *cx, const Dcl *storage, const Dcl *out[DCL_ACC_COUNT], uint32_t *count) {
    DclStorage s;
    bool known = true;
    *count = 0;
    if (!dcl_storage(cx, storage, &s)) return dcl_unknown(cx, storage, "how it is stored is not known");
    if (!s.entry_points) return true;
    if (s.written & (1u << DCL_ADDRESS | 1u << DCL_MUT_ADDRESS)) return dcl_unknown(cx, storage, "it has an addressor");
    const DclAcc order[] = {is_lent(cx, storage, &known) ? DCL_READ : DCL_GET, DCL_SET, DCL_MODIFY};
    if (!known) return false;
    for (uint32_t i = 0; i < sizeof order / sizeof order[0]; i++) {
        if (i && !(s.entry_points & (1u << order[i]))) continue;
        const Dcl *acc = dcl_accessor(cx, storage, order[i]);
        if (!acc) return dcl_unknown(cx, storage, "an accessor is missing");
        out[(*count)++] = acc;
    }
    return true;
}

/* ---- Types seen from another signature ---- */

uint32_t dl_param_index(const GenSig *sig, uint32_t depth, uint32_t index) {
    if (!sig || depth >= sig->depth_count || index >= sig->depth_counts[depth]) return UINT32_MAX;
    for (uint32_t i = 0; i < depth; i++) index += sig->depth_counts[i];
    return index;
}

const Ty *dl_without_self(const Ty *t) {
    return ty_is(t, TY_SELF) ? t->as.inner : t;
}

struct DlRepeat {
    uint32_t at, count;
    bool found;                     /* a pack in the pattern is replaced by a list of `count` */
    bool open, closed;              /* whether element `at` of it is a `repeat` itself */
};

typedef ONE_VEC(const Ty *) TyList;

/* One type for each element of the packs in the pattern, or a `repeat` where a pack only becomes another one. */
static bool put_repeat(const DlPut *p, const Ty *t, TyList *out) {
    DlRepeat r = {0};
    DlPut inner = *p;
    inner.repeat = &r;
    do {
        r.open = r.closed = false;
        const Ty *e = dl_put(&inner, t->as.inner);
        if (r.found && !r.count) return true;
        if (!e || r.open == (r.found && r.closed) || (e->flags & TY_HAS_LOWERED)) return false;
        *ONE_PUSH(p->cx->arena, out) = r.open ? ty_pack_expansion(p->cx, e) : e;
    } while (r.found && ++r.at < r.count);
    return true;
}

/* What stands for a pack inside of a `repeat`. */
static const Ty *put_repeated(DlRepeat *r, const Ty *pack) {
    if (!pack || pack->kind != TY_PACK) {
        r->open = pack != NULL;
        return pack;
    }
    if (r->found && r->count != pack->as.pack.count) return NULL;
    r->found = true;
    r->count = pack->as.pack.count;
    if (r->at >= r->count) return NULL;
    const Ty *e = pack->as.pack.elems[r->at];
    const bool open = e->kind == TY_PACK_EXPANSION;
    *(open ? &r->open : &r->closed) = true;
    return open ? e->as.inner : e;
}

static bool put_each(const DlPut *p, const Ty *t, TyList *out) {
    if (t->kind == TY_PACK_EXPANSION) return put_repeat(p, t, out);
    const Ty *to = dl_put(p, t);
    if (to) *ONE_PUSH(p->cx->arena, out) = to;
    return to != NULL;
}

static const Ty *put_pack(const DlPut *p, const Ty *t) {
    TyList each = {0};
    for (uint32_t i = 0; i < t->as.pack.count; i++)
        if (!put_each(p, t->as.pack.elems[i], &each)) return NULL;
    return ty_pack(p->cx, each.items, each.count);
}

static const Ty *put_list(const DlPut *p, const Ty *const *from, uint32_t count, const Ty ***out) {
    const Ty **to = ONE_NEW_N(p->cx->arena, const Ty *, count + 1u);
    for (uint32_t i = 0; i < count; i++) {
        if (!(to[i] = dl_put(p, from[i]))) return NULL;
    }
    *out = to;
    return ty_void(p->cx);
}

static const Ty *put_tuple(const DlPut *p, const Ty *t) {
    ONE_VEC(TyElem) elems = {0};
    for (uint32_t i = 0; i < t->as.tuple.count; i++) {
        const TyElem e = t->as.tuple.elems[i];
        TyList each = {0};
        if (!put_each(p, e.type, &each)) return NULL;
        for (uint32_t k = 0; k < each.count; k++)
            *ONE_PUSH(p->cx->arena, &elems) = (TyElem){k ? (StrView){0} : e.label, each.items[k]};
    }
    return ty_tuple(p->cx, elems.items, elems.count);
}

static const Ty *put_func(const DlPut *p, const Ty *t) {
    TyFunc f = t->as.func;
    ONE_VEC(TyParam) params = {0};
    for (uint32_t i = 0; i < f.param_count; i++) {
        TyList each = {0};
        if (!put_each(p, f.params[i].type, &each)) return NULL;
        for (uint32_t k = 0; k < each.count; k++) {
            TyParam *to = ONE_PUSH(p->cx->arena, &params);
            *to = f.params[i];
            to->type = each.items[k];
        }
    }
    f.params = params.items;
    f.param_count = params.count;
    if (!(f.result = dl_put(p, f.result))) return NULL;
    if (f.thrown && !(f.thrown = dl_put(p, f.thrown))) return NULL;
    if (f.global_actor && !(f.global_actor = dl_put(p, f.global_actor))) return NULL;
    return ty_func(p->cx, &f);
}

static const Ty *put_exist(const DlPut *p, const Ty *t) {
    if (t->as.exist.inverses) return t;
    const Ty *superclass = t->as.exist.superclass;
    GenReq *reqs = ONE_NEW_N(p->cx->arena, GenReq, t->as.exist.req_count + 1u);
    if (superclass && !(superclass = dl_put(p, superclass))) return NULL;
    for (uint32_t i = 0; i < t->as.exist.req_count; i++) {      /* the subject belongs to the existential */
        reqs[i] = t->as.exist.reqs[i];
        if (reqs[i].type && !(reqs[i].type = dl_put(p, reqs[i].type))) return NULL;
    }
    return ty_exist(p->cx, t->as.exist.protos, t->as.exist.proto_count, superclass, t->as.exist.any_object, reqs,
                    t->as.exist.req_count);
}

static const Ty *head_of(const Ty *t) {
    while (t->kind == TY_ASSOC) t = t->as.assoc.base;
    return t;
}

static const Ty *put_assoc(const DlPut *p, const Ty *t) {
    const Ty *base = dl_put(p, t->as.assoc.base);
    if (!base) return NULL;
    const Ty *head = head_of(base);
    const bool loose = head->kind == TY_PARAM && head->as.param.depth >= p->loose_depth;
    const Ty *r = ty_assoc(p->cx, dl_without_self(base), t->as.assoc.assoc, loose ? NULL : p->in);
    if (!ty_known(r)) return NULL;
    head = head_of(r);                                          /* an unresolved member of a concrete type */
    return r->kind == TY_ASSOC && head->kind == TY_NOMINAL ? NULL : r;
}

static const Ty *put_opaque(const DlPut *p, const Ty *t) {
    const Substs *s = t->as.opaque.subs;
    const Ty **types;
    if (!s || !put_list(p, s->types, s->sig->param_count, &types)) return NULL;
    const Substs *to = ty_substs(p->cx, s->sig, types, p->in);
    return to ? ty_opaque(p->cx, t->as.opaque.owner, t->as.opaque.index, to) : NULL;
}

static const Ty *put_param(const DlPut *p, const Ty *t) {
    const uint32_t at = dl_param_index(p->sig, t->as.param.depth, t->as.param.index);
    if (at == UINT32_MAX) return NULL;
    return p->repeat && t->as.param.is_pack ? put_repeated(p->repeat, p->types[at]) : p->types[at];
}

const Ty *dl_put(const DlPut *p, const Ty *t) {
    enum { DEPENDS = TY_HAS_PARAM | TY_HAS_ASSOC | TY_HAS_PACK };
    const Ty **types, *inner;
    if (!ty_known(t)) return NULL;
    if (!(t->flags & DEPENDS) && !(p->self && (t->flags & TY_HAS_SELF))) return t;
    switch (t->kind) {
    case TY_PARAM: return put_param(p, t);
    case TY_ASSOC: return put_assoc(p, t);
    case TY_NOMINAL:
        return put_list(p, t->as.nominal.args, t->as.nominal.arg_count, &types)
                   ? ty_nominal(p->cx, t->as.nominal.decl, types, t->as.nominal.arg_count) : NULL;
    case TY_TUPLE: return put_tuple(p, t);
    case TY_FUNC: return put_func(p, t);
    case TY_EXIST: return put_exist(p, t);
    case TY_OPAQUE: return put_opaque(p, t);
    case TY_METATYPE:
    case TY_EXIST_META: return (inner = dl_put(p, t->as.inner)) ? ty_metatype(p->cx, inner) : NULL;
    case TY_SELF:
        if (p->self) return p->self;
        return (inner = dl_put(p, t->as.inner)) ? ty_dynamic_self(p->cx, inner) : NULL;
    case TY_REF: return (inner = dl_put(p, t->as.ref.type)) ? ty_ref(p->cx, t->as.ref.kind, inner) : NULL;
    case TY_PACK: return put_pack(p, t);
    case TY_PACK_EXPANSION: {                                   /* alone it has to stay one type */
        TyList each = {0};
        return put_repeat(p, t, &each) && each.count == 1 ? each.items[0] : NULL;
    }
    default: return NULL;
    }
}

TyAnswer dl_is_subclass(OneCx *cx, const Ty *t, const Ty *base, const GenSig *in) {
    for (t = dl_without_self(t), base = dl_without_self(base); t; t = ty_superclass(cx, t, in)) {
        if (ty_known(t) && ty_decl(t) && !dl_is_rooted(cx, ty_decl(t))) return TY_CANNOT_TELL;
        if (!ty_known(t)) return TY_CANNOT_TELL;
        if (t == base) return TY_YES;
    }
    return TY_NO;
}

TyAnswer dl_meets(const DlPut *p, const GenReq *r) {
    const Ty *subject = dl_put(p, r->subject), *type = NULL;
    const Conf *conf;
    if (r->kind == GEN_INVERSE) return TY_YES;
    if (!subject || r->kind == GEN_SAME_SHAPE) return TY_CANNOT_TELL;
    if (r->type && !(type = dl_put(p, r->type))) return TY_CANNOT_TELL;
    switch (r->kind) {
    case GEN_CONFORMS: return ty_conforms(p->cx, dl_without_self(subject), r->proto, p->in, &conf);
    case GEN_SAME_TYPE: return dl_without_self(subject) == dl_without_self(type) ? TY_YES : TY_NO;
    case GEN_SUPERCLASS: return dl_is_subclass(p->cx, subject, type, p->in);
    case GEN_ANY_OBJECT: return ty_is_class(p->cx, subject, p->in) ? TY_YES : TY_NO;
    default: return TY_CANNOT_TELL;
    }
}

TyAnswer dl_meets_all(const DlPut *p, const GenSig *sig) {
    TyAnswer all = TY_YES;
    for (uint32_t i = 0; sig && i < sig->req_count; i++) {
        const TyAnswer one = dl_meets(p, &sig->reqs[i]);
        if (one == TY_NO) return TY_NO;
        if (one == TY_CANNOT_TELL) all = one;
    }
    return all;
}

/* ---- A signature with the parameters of a member added ---- */

static bool same_req(const GenReq *a, const GenReq *b) {
    return a->kind == b->kind && a->subject == b->subject && a->proto == b->proto && a->type == b->type;
}

static bool has_req(const GenSig *sig, const GenReq *r) {
    for (uint32_t i = 0; sig && i < sig->req_count; i++) {
        if (same_req(&sig->reqs[i], r)) return true;
    }
    return false;
}

static bool can_be_subject(const Ty *t) {
    return head_of(t)->kind == TY_PARAM;
}

/* Adds what a requirement says in the new signature. False: it cannot be said, or it does not hold. */
static bool add_put_req(const DlPut *p, const GenReq *r, DlReqs *out) {
    GenReq n = *r;
    if (!(n.subject = dl_put(p, r->subject))) return false;
    if (r->type && !(n.type = dl_put(p, r->type))) return false;
    if (!can_be_subject(n.subject)) {
        if (n.kind != GEN_SAME_TYPE) return true;               /* a concrete type: checked where it was declared */
        if (!can_be_subject(n.type)) return n.subject == n.type;
        const Ty *t = n.subject;
        n.subject = n.type;
        n.type = t;
    }
    *ONE_PUSH(p->cx->arena, out) = n;
    return true;
}

bool dl_extend_sig(OneCx *cx, const GenSig *outer, const GenSig *inner, const GenSig *around, const Ty *const *args,
                   uint32_t arg_count, const GenSig **out, const Ty *const **types) {
    *out = outer;
    *types = NULL;
    if (!inner) return true;
    if (inner->param_count < arg_count) return false;
    const uint32_t own = inner->param_count - arg_count, outer_params = outer ? outer->param_count : 0;
    const uint32_t depth = outer ? outer->depth_count : 0;
    if (own && (!inner->depth_count || inner->depth_counts[inner->depth_count - 1u] != own)) return false;

    const Ty **all = ONE_NEW_N(dl_arena(cx), const Ty *, inner->param_count + 1u);
    GenParam *params = ONE_NEW_N(cx->arena, GenParam, outer_params + own + 1u);
    uint32_t *counts = ONE_NEW_N(cx->arena, uint32_t, depth + 1u);
    if (outer_params) memcpy(params, outer->params, sizeof *params * outer_params);
    if (depth) memcpy(counts, outer->depth_counts, sizeof *counts * depth);
    counts[depth] = own;
    for (uint32_t i = 0; i < arg_count; i++) all[i] = dl_without_self(args[i]);
    for (uint32_t i = 0; i < own; i++) {
        params[outer_params + i] = inner->params[arg_count + i];
        all[arg_count + i] = ty_param(cx, depth, i, inner->params[arg_count + i].is_pack);
    }
    *types = all;

    DlPut put = {cx, inner, all, outer, depth, NULL, NULL};
    DlReqs reqs = {0};
    for (uint32_t i = 0; outer && i < outer->req_count; i++) *ONE_PUSH(cx->arena, &reqs) = outer->reqs[i];
    const uint32_t before = reqs.count;
    for (uint32_t i = 0; i < inner->req_count; i++) {
        if (!has_req(around, &inner->reqs[i]) && !add_put_req(&put, &inner->reqs[i], &reqs)) return false;
    }
    if (!own && reqs.count == before) return true;
    *out = ty_sig(cx, counts, depth + (own ? 1u : 0u), params, reqs.items, reqs.count);
    return *out != NULL;
}

/* ---- What stands behind the colon ---- */

static bool note_attr(OneCx *cx, const AstAttr *a, const Dcl *scope, DlStated *s) {
    static const char *const silent[] = {"@retroactive", "@unsafe", "@safe"};
    const Dcl *actor;
    if (sv_eq_cstr(a->name, "@unchecked")) return s->unchecked = true;
    if (sv_eq_cstr(a->name, "@preconcurrency")) return s->preconcurrency = true;
    for (uint32_t i = 0; i < sizeof silent / sizeof silent[0]; i++) {
        if (sv_eq_cstr(a->name, silent[i])) return true;
    }
    if (dcl_attr(cx, a, scope, scope->file, &actor) != DCL_ATTR_GLOBAL_ACTOR) return false;
    s->actor = dcl_type(cx, actor);
    return ty_known(s->actor);
}

static bool add_resolved(OneCx *cx, const Ty *t, const DlStated *with, DlHeritage *out) {
    Arena *arena = dl_arena(cx);
    if (!ty_known(t)) return false;
    if (t->kind != TY_EXIST) {
        if (t->kind != TY_NOMINAL && t->kind != TY_TUPLE) return false;
        if (!out->first_type) out->first_type = t;
        return true;
    }
    for (uint32_t i = 0; i < t->as.exist.proto_count; i++) {
        DlStated s = *with;
        s.proto = t->as.exist.protos[i];
        *ONE_PUSH(arena, &out->protos) = s;
    }
    for (uint32_t i = 0; i < t->as.exist.req_count; i++) *ONE_PUSH(arena, &out->reqs) = t->as.exist.reqs[i];
    if (t->as.exist.superclass && !out->first_type) out->first_type = t->as.exist.superclass;
    if (t->as.exist.any_object && !t->as.exist.proto_count) out->any_object = true;
    return true;
}

static bool add_bound(OneCx *cx, const AstType *t, const Dcl *scope, bool heritage, DlStated with, DlHeritage *out) {
    switch (t->kind) {
    case TYPE_ATTRIBUTED:
        for (uint32_t i = 0; i < t->as.attributed.attrs.count; i++) {
            if (!note_attr(cx, &t->as.attributed.attrs.items[i], scope, &with)) return false;
        }
        if (sv_eq_cstr(t->as.attributed.specifier, "nonisolated")) with.nonisolated = true;
        else if (t->as.attributed.specifier.len) return false;
        return add_bound(cx, t->as.attributed.inner, scope, heritage, with, out);
    case TYPE_COMPOSITION:
        for (uint32_t i = 0; i < t->as.comp.type_count; i++) {
            if (!add_bound(cx, t->as.comp.types[i], scope, heritage, with, out)) return false;
        }
        return true;
    case TYPE_SUPPRESSED:
        if (t->as.unary.inner->kind != TYPE_NAMED) return false;
        if (sv_eq_cstr(t->as.unary.inner->as.named.name.name, "Copyable")) return out->not_copyable = true;
        if (sv_eq_cstr(t->as.unary.inner->as.named.name.name, "Escapable")) return out->not_escapable = true;
        /* These only keep the compiler from deriving a conformance. */
        return sv_eq_cstr(t->as.unary.inner->as.named.name.name, "Sendable") ||
               sv_eq_cstr(t->as.unary.inner->as.named.name.name, "BitwiseCopyable");
    case TYPE_ANY: return true;
    case TYPE_NAMED:
        if (dcl_is_class_word(t)) return out->any_object = true;
        /* The type of a protocol needs its rules, and those can ask what `scope` conforms to. Its declaration does not. */
        if (!t->as.named.generic_arg_count && dcl_from_image(scope)) {
            const Dcl *named = NULL;
            if (!DCL_OPS(scope)->named(cx, DCL_OPS_CTX(scope), t, &named)) return false;
            if (named && named->kind == DCL_PROTOCOL) {
                with.proto = named;
                *ONE_PUSH(dl_arena(cx), &out->protos) = with;
                return true;
            }
        }
        break;
    default: break;
    }
    return add_resolved(cx, heritage ? dcl_resolve_clause(cx, t, scope) : dcl_resolve(cx, t, scope), &with, out);
}

bool dl_bound(OneCx *cx, const AstType *t, const Dcl *scope, DlHeritage *out) {
    return add_bound(cx, t, scope, false, (DlStated){0}, out);
}

const DlHeritage *dl_heritage(OneCx *cx, const Dcl *d) {
    DlCell *c = dl_cell(cx, d, DL_HERITAGE);
    if (dl_open(cx, c)) {
        DlHeritage *h = ONE_NEW(dl_arena(cx), DlHeritage);
        bool known = d->ast != NULL;
        for (uint32_t i = 0; known && i < d->ast->as.type_decl.inherit_count; i++) {
            known = add_bound(cx, d->ast->as.type_decl.inherits[i], d, true, (DlStated){0}, h);
        }
        if (!dl_close(cx, c, known, h, 1)) (void)dcl_unknown(cx, d, "what it inherits is not known");
    }
    return c->items;
}
