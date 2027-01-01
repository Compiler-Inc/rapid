/*
 * dcl_conformance.c: which protocols a type is stated to conform to, by whom, and on which actor.
 *
 * The order: the type itself, then its extensions in the order of the source. In each first what the compiler adds to an
 * enum or actor, then what is written, then what follows from that by inheritance, breadth first.
 * Of several places that imply a conformance one is its home, where its table and its record stand: see better_home.
 */
#include "dcl_lists.h"
#include "dcl_in.h"

#include <string.h>

/* ---- Places that state conformances ---- */

/* A protocol that a place implies, and which of its stated ones it follows from. */
typedef struct Way { const Dcl *proto; uint32_t through; } Way;

typedef struct Place {
    const Dcl *where;               /* the type or an extension */
    const DlHeritage *heritage;
    bool available;                 /* on every system that the module runs on */
    DlVec protos;                   /* here first: added and written ones, then the implied ones that are at home here */
    uint32_t added, stated;         /* the first `added` ones nobody wrote, `stated` includes them */
    ONE_VEC(Way) ways;              /* everything that this place implies, nearest first */
} Place;
typedef ONE_VEC(Place) Places;
typedef ONE_VEC(DclConf *) ConfVec;

typedef struct Home { uint32_t place, way; } Home;

typedef enum Written { WRITTEN_NOWHERE = 0, WRITTEN_FOR_NEWER, WRITTEN } Written;

typedef struct Gather {
    OneCx *cx;
    const Dcl *type;
    Places places;
    DlMap written, taken;           /* protocols that somebody wrote (see Written), and those that a place has already */
    ONE_VEC(Home) homes;            /* of the implied ones */
    DlMap home_number;              /* from 1 */
    ConfVec confs;
} Gather;

/* Only the first place gets it. */
static void take(Gather *g, Place *p, const Dcl *proto) {
    uint32_t *taken = dl_map_at(g->cx->arena, &g->taken, proto);
    if (!*taken) *ONE_PUSH(g->cx->arena, &p->protos) = proto;
    *taken = 1;
}

/* ---- What nobody writes ---- */

static bool add_known(OneCx *cx, DlVec *out, DclKnown which) {
    const Dcl *p = dcl_known(cx, which);
    if (p) *ONE_PUSH(dl_arena(cx), out) = p;
    return p != NULL;
}

/* Whether an enum has cases, and whether one of them carries something. The source says it as it is written, also while
 * the members are not entered yet: which members are derived is asked then. */
static bool look_at_cases(OneCx *cx, const Dcl *type, bool *any, bool *carries) {
    DclList cases;
    *any = *carries = false;
    if (type->ast && !type->image) {
        const AstDecl *d = type->ast;
        bool all = true;
        for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) {
            const AstDecl *m = d->as.type_decl.members[i];
            all &= m->kind != DECL_POUND_EXPR && m->kind != DECL_IF_CONFIG && m->kind != DECL_ERROR;
            if (m->kind != DECL_ENUM_CASE) continue;
            *any = true;
            for (uint32_t k = 0; k < m->as.enum_case.elem_count; k++) *carries |= m->as.enum_case.elems[k].assoc_count > 0;
        }
        return all || *carries || dcl_unknown(cx, type, "a part of the enum may have cases");
    }
    if (!dcl_cases(cx, type, &cases)) return false;
    *any = cases.count > 0;
    for (uint32_t i = 0; i < cases.count && !*carries; i++) {
        const DclParam *params;
        uint32_t count;
        if (!dcl_params(cx, cases.items[i], &params, &count)) return false;
        *carries = count > 0;
    }
    return true;
}

/* An enum whose cases carry nothing can be compared, hashed and, with a raw type, converted. */
static bool add_natural(OneCx *cx, const Dcl *type, DlVec *out) {
    bool raw, any, carries;
    if (type->kind == DCL_ACTOR) {
        if (type->ast && (type->ast->mods & MOD_DISTRIBUTED)) return false;
        return add_known(cx, out, DCL_K_ACTOR);
    }
    if (type->kind != DCL_ENUM || (type->flags & DCL_F_NONCOPYABLE)) return true;
    if (!look_at_cases(cx, type, &any, &carries)) return false;
    if (!any || carries) return true;
    return add_known(cx, out, DCL_K_EQUATABLE) && add_known(cx, out, DCL_K_HASHABLE) && dcl_has_raw_type(cx, type, &raw) &&
           (!raw || add_known(cx, out, DCL_K_RAW_REPRESENTABLE));
}

/* The protocols a type conforms to although nobody has to write it; if somebody does, that counts. The same for a type of
 * this module and for one whose module shows its source. An SDK image lists them itself, and what importing gives to a
 * type of a C header belongs to no module. False: not known. */
static bool unwritten(OneCx *cx, const Dcl *type, DclList *out) {
    DlCell *c = dl_cell(cx, type, DL_UNWRITTEN);
    if (dl_open(cx, c)) {
        DlVec all = {0};
        const bool elsewhere = type->image && (dcl_from_image(type) || dcl_foreign(cx, type));
        const bool known = elsewhere || (add_natural(cx, type, &all) && (!dcl_has_attr(dcl_attrs(type), "@globalActor") ||
                                                                         add_known(cx, &all, DCL_K_GLOBAL_ACTOR)));
        dl_close(cx, c, known, all.items, all.count);
    }
    *out = (DclList){c->items, c->count};
    return c->state == DL_KNOWN;
}

static bool is_available(OneCx *cx, const Dcl *where) {
    return where->kind != DCL_EXTENSION || !((where->flags & DCL_F_UNAVAILABLE) || dcl_needs_newer(cx, where));
}

static bool add_place(Gather *g, const Dcl *where) {
    const Place p = {.where = where, .heritage = dl_heritage(g->cx, where), .available = is_available(g->cx, where)};
    if (!p.heritage) return false;
    *ONE_PUSH(g->cx->arena, &g->places) = p;
    for (uint32_t i = 0; i < p.heritage->protos.count; i++) {
        uint32_t *written = dl_map_at(g->cx->arena, &g->written, p.heritage->protos.items[i].proto);
        if (*written != WRITTEN) *written = p.available ? WRITTEN : WRITTEN_FOR_NEWER;
    }
    return true;
}

static bool fill_place(Gather *g, Place *p) {
    DclList natural = {0};
    if (p->where == g->type && !unwritten(g->cx, g->type, &natural)) return false;
    for (uint32_t i = 0; i < natural.count; i++) {
        if (*dl_map_at(g->cx->arena, &g->written, natural.items[i]) != WRITTEN) take(g, p, natural.items[i]);
    }
    p->added = p->protos.count;
    for (uint32_t i = 0; i < p->heritage->protos.count; i++) take(g, p, p->heritage->protos.items[i].proto);
    p->stated = p->protos.count;
    return true;
}

/* ---- What follows by inheritance ---- */

/* Breadth first. A protocol that is written at some place is known from there with all that it inherits, so the walk ends
 * at it. What nobody writes ends nothing. */
static bool walk(Gather *g, Place *p) {
    Arena *arena = g->cx->arena;
    DlOnce seen = {0};
    ONE_VEC(uint32_t) through = {0};
    for (uint32_t i = 0; i < p->stated; i++) {
        if (dl_add_once(arena, &seen, p->protos.items[i])) *ONE_PUSH(arena, &through) = i;
    }
    for (uint32_t i = 0; i < seen.list.count; i++) {
        const DclVec *direct;
        const Ty *superclass;
        if (!dcl_heritage(g->cx, seen.list.items[i], &direct, &superclass)) return false;
        for (uint32_t k = 0; k < direct->count; k++) {
            const Dcl *d = direct->items[k];
            const uint32_t from = through.items[i];
            if (*dl_map_at(arena, &g->written, d) || !dl_add_once(arena, &seen, d)) continue;
            *ONE_PUSH(arena, &through) = from;
            *ONE_PUSH(arena, &p->ways) = (Way){d, from};
        }
    }
    return true;
}

static bool inherits(OneCx *cx, const Dcl *proto, const Dcl *from, bool *known) {
    DclList closure;
    if (!dl_closure(cx, proto, &closure)) *known = false;
    for (uint32_t i = 1; i < closure.count; i++) {
        if (closure.items[i] == from) return true;
    }
    return false;
}

static bool has_condition(const Dcl *where) {
    return where->kind == DCL_EXTENSION && where->ast && where->ast->as.type_decl.where_clause.req_count;
}

/* Whether `b` is a better home than `a`, which comes first in the order of the places. The order of the questions is that
 * of the stock compiler; no two places are equal at the end. The answers do not make an order of all places (the third
 * question is about two of them only), so it matters that the best one so far is compared with the next. */
static bool better_home(Gather *g, Home a, Home b, bool *known) {
    const Place *p = &g->places.items[a.place], *q = &g->places.items[b.place];
    const uint32_t from_p = p->ways.items[a.way].through, from_q = q->ways.items[b.way].through;
    const Dcl *x = p->protos.items[from_p], *y = q->protos.items[from_q];
    if (p->available != q->available) return q->available;
    if (from_p < p->added || from_q < q->added) return from_p >= p->added;      /* what follows from an unwritten one */
    if (inherits(g->cx, y, x, known)) return false;                             /* the more basic one implies less */
    if (inherits(g->cx, x, y, known)) return true;
    if (has_condition(p->where) != has_condition(q->where)) return has_condition(p->where);
    if (p->where->file == q->where->file) return q->where->loc.offset < p->where->loc.offset;
    if (p->where->file == g->type->file || q->where->file == g->type->file) return q->where->file == g->type->file;
    const Dcl *tmod = dcl_module_of(g->type), *pm = dcl_module_of(p->where), *qm = dcl_module_of(q->where);
    if ((pm == tmod) != (qm == tmod)) return qm == tmod;
    return q->where->file < p->where->file;
}

static bool settle_homes(Gather *g) {
    bool known = true;
    for (uint32_t i = 0; i < g->places.count; i++) {
        for (uint32_t k = 0; k < g->places.items[i].ways.count; k++) {
            const Home here = {i, k};
            uint32_t *number = dl_map_at(g->cx->arena, &g->home_number, g->places.items[i].ways.items[k].proto);
            if (!*number) {
                *ONE_PUSH(g->cx->arena, &g->homes) = here;
                *number = g->homes.count;
            } else if (better_home(g, g->homes.items[*number - 1u], here, &known)) {
                g->homes.items[*number - 1u] = here;
            }
        }
    }
    return known;
}

static void add_implied(Gather *g, uint32_t place) {
    Place *p = &g->places.items[place];
    for (uint32_t i = 0; i < p->ways.count; i++) {
        const Dcl *proto = p->ways.items[i].proto;
        if (g->homes.items[*dl_map_at(g->cx->arena, &g->home_number, proto) - 1u].place == place) take(g, p, proto);
    }
}

/* All places of one module and what is at home in each. */
static bool settle_places(Gather *g, const Dcl *const *extensions, uint32_t count, bool with_type) {
    if (with_type && !add_place(g, g->type)) return false;
    for (uint32_t i = 0; i < count; i++) {
        if (!add_place(g, extensions[i])) return false;
    }
    for (uint32_t i = 0; i < 2 * g->places.count; i++) {         /* what is written twice counts where it always holds */
        Place *p = &g->places.items[i % g->places.count];
        if (p->available == (i < g->places.count) && !fill_place(g, p)) return false;
    }
    for (uint32_t i = 0; i < g->places.count; i++) {
        if (!walk(g, &g->places.items[i])) return false;
    }
    if (!settle_homes(g)) return false;
    for (uint32_t i = 0; i < g->places.count; i++) add_implied(g, i);
    return true;
}

typedef struct AtHome { const Dcl *proto, *where; } AtHome;

/* Where `module`, a library written as source, has the conformance to a protocol that its type or its extensions of a type
 * imply. NULL: not there, or not known. */
static const Dcl *home_in_library(OneCx *cx, const Dcl *type, const Dcl *proto, const Dcl *module) {
    DlCell *c = dl_cell_of(cx, type, module);
    if (dl_open(cx, c)) {
        const DclBody *body = dcl_rec(type)->body;
        Gather g = {.cx = cx, .type = type};
        DlVec extensions = {0};
        ONE_VEC(AtHome) all = {0};
        for (uint32_t i = 0; body && i < body->extensions.count; i++) {
            const Dcl *ext = body->extensions.items[i];
            if (dcl_module_of(ext) == module) *ONE_PUSH(cx->arena, &extensions) = ext;
        }
        const bool known = settle_places(&g, extensions.items, extensions.count, dcl_module_of(type) == module);
        for (uint32_t i = 0; known && i < g.places.count; i++) {
            const Place *p = &g.places.items[i];
            for (uint32_t k = 0; k < p->protos.count; k++) *ONE_PUSH(dl_arena(cx), &all) = (AtHome){p->protos.items[k], p->where};
        }
        dl_close(cx, c, known, all.items, all.count);
    }
    for (uint32_t i = 0; i < c->count; i++) {
        const AtHome *a = (const AtHome *)c->items + i;
        if (a->proto == proto) return a->where;
    }
    return NULL;
}

/* A conformance of the superclass counts for the subclass: nothing implies it again, nor does it count when it is written
 * for newer systems only. *out also if it is only possible. */
static bool superclass_has(OneCx *cx, const Dcl *cls, const Dcl *proto, bool *out) {
    const GenSig *sig;
    *out = false;
    if (!dl_is_class(cls)) return true;
    if (!dl_is_rooted(cx, cls)) return false;
    if (!dcl_sig(cx, cls, &sig)) return false;
    const Ty *t = ty_superclass(cx, dl_without_self(dcl_type(cx, cls)), sig);
    for (; t && !*out; t = ty_superclass(cx, t, sig)) {
        const DclConf *c;
        if (!ty_known(t) || !ty_decl(t) || !dcl_find_conformance(cx, ty_decl(t), proto, &c)) return false;
        *out = c != NULL;
    }
    return true;
}

/* ---- Records ---- */

/* What is written about `proto` at this place, on itself or on a protocol that inherits it. */
static const DlStated *written_at(OneCx *cx, const DlHeritage *h, const Dcl *proto, bool *known) {
    const DlStated *through = NULL;
    for (uint32_t i = 0; i < h->protos.count; i++) {
        const DlStated *s = &h->protos.items[i];
        DclList closure;
        if (s->proto == proto) return s;
        if (through || (!s->actor && !s->nonisolated)) continue;
        if (!dl_closure(cx, s->proto, &closure)) *known = false;
        for (uint32_t k = 1; k < closure.count; k++) {
            if (closure.items[k] == proto) through = s;
        }
    }
    return through;
}

static bool fill_record(OneCx *cx, DclConf *c, bool implied, bool derived) {
    const DlHeritage *h = dl_heritage(cx, c->where);
    const GenSig *own;
    bool known = true;
    const Dcl *here = dcl_module_of(c->where);
    if (!h) return dcl_unknown(cx, c->type, "what is stated where a conformance is: %s", dcl_why(cx, c->where));
    if (!dcl_sig(cx, c->where, &c->sig)) return dcl_unknown(cx, c->type, "the condition of a conformance: %s", dcl_why(cx, c->where));
    if (!dcl_sig(cx, c->type, &own)) return false;
    c->conditional = c->sig != own;
    c->implied = implied;
    c->retroactive = here != dcl_module_of(c->type) && here != dcl_module_of(c->proto);
    c->unavailable = c->where->kind == DCL_EXTENSION && (c->where->flags & DCL_F_UNAVAILABLE);
    const DlStated *s = written_at(cx, h, c->proto, &known);
    c->derived = derived;
    if (s && s->actor) c->iso = (DclIso){.kind = DCL_ISO_GLOBAL_ACTOR, .actor = s->actor};
    c->preconcurrency = s && s->proto == c->proto && s->preconcurrency;
    c->unchecked = s && s->proto == c->proto && s->unchecked;
    return known || dcl_unknown(cx, c->type, "the attributes of a conformance: %s", dcl_why(cx, c->where));
}

/* One record for the pair, whoever asks first. It stays the same one if the list has to be made again: see
 * dcl_lists_outdated and dcl_ask_again. */
static DclConf *new_record(OneCx *cx, const Dcl *type, const Dcl *proto, const Dcl *where) {
    DlCell *cell = dl_cell_of(cx, type, proto);
    DclConf *c = cell->record ? cell->record : ONE_NEW(dl_arena(cx), DclConf);
    if (cell->record) dl_cell(cx, c, DL_ISO)->state = DL_NEW;
    *c = (DclConf){.type = type, .proto = proto, .where = where, .iso = {.kind = DCL_ISO_NONE}};
    cell->record = c;
    cell->state = DL_KNOWN;
    cell->items = c;
    cell->count = 1;
    return c;
}

typedef struct Elsewhere {
    const Dcl *where;               /* NULL: no other module states it */
    bool implied, unavailable, derived;
} Elsewhere;

/* What another module states: its image knows, or its source if the library is written as such. In the source what is
 * written comes first, then what nobody has to write, then what follows by inheritance. */
static bool stated_elsewhere(OneCx *cx, const Dcl *type, const Dcl *proto, Elsewhere *out) {
    DclList natural;
    *out = (Elsewhere){0};
    if (dcl_from_image(type)) {
        const bool known = dcl_image_conformance(cx, type, proto, &out->where, &out->implied, &out->unavailable);
        if (!known || out->where) return known;
        /* Another module of this build may extend a type of the SDK. Its extension is attached to the type, but
         * the SDK could not have recorded that conformance. */
        const DclBody *body = dcl_rec(type)->body;
        if (!body || !body->extensions.count) return true;
    }
    const bool known = dcl_library_conformance(cx, type, proto, &out->where, &out->implied);
    if (!out->where || out->implied) {
        if (!unwritten(cx, type, &natural)) return false;
        for (uint32_t i = 0; i < natural.count; i++) {
            if (natural.items[i] == proto) *out = (Elsewhere){.where = type, .derived = true};
        }
    }
    if (out->implied) {
        /* A library's subclass can refine a protocol whose table belongs to its superclass.
         * Apply the same rule as add_records before assigning the implied conformance a home. */
        bool inherited;
        if (!superclass_has(cx, type, proto, &inherited)) return false;
        if (inherited) {
            *out = (Elsewhere){0};
            return true;
        }
        out->where = home_in_library(cx, type, proto, dcl_module_of(out->where));
        if (!out->where) return false;
    }
    out->unavailable = out->where && (out->where->flags & DCL_F_UNAVAILABLE);
    return known || out->where;
}

static bool add_records(Gather *g, uint32_t place) {
    const Place *p = &g->places.items[place];
    for (uint32_t i = 0; i < p->protos.count; i++) {
        bool inherited = false;
        const bool implied = i >= p->stated;
        if ((implied || !p->available) && !superclass_has(g->cx, g->type, p->protos.items[i], &inherited)) return false;
        if (implied && !inherited && g->type->image) {      /* nor again what the module of the type states */
            Elsewhere other;
            if (!stated_elsewhere(g->cx, g->type, p->protos.items[i], &other)) return false;
            inherited = other.where != NULL;
        }
        if (inherited) continue;
        DclConf *c = new_record(g->cx, g->type, p->protos.items[i], p->where);
        if (!fill_record(g->cx, c, implied, i < p->added)) return false;
        *ONE_PUSH(dl_arena(g->cx), &g->confs) = c;
    }
    return true;
}

static bool gather(Gather *g) {
    DclList extensions;
    if (!dcl_extensions(g->cx, g->type, &extensions)) return false;
    if (!settle_places(g, extensions.items, extensions.count, !g->type->image)) return false;
    for (uint32_t i = 0; i < g->places.count; i++) {
        if (!add_records(g, i)) return false;
    }
    return true;
}

/* The records without inferred isolation: working that out needs them. */
static const DlCell *stated_here(OneCx *cx, const Dcl *type) {
    DlCell *c = dl_cell(cx, type, DL_STATED);
    if (dl_open(cx, c)) {
        Gather g = {.cx = cx, .type = type};
        const bool known = dcl_is_type(type) && gather(&g);
        if (!dl_close(cx, c, known, g.confs.items, g.confs.count)) {
            (void)dcl_unknown(cx, type, "its conformances are not known");
        }
    }
    return c;
}

/* ---- Isolation ----
 * Written, or inferred where the module asks for it: a type of a global actor conforms on that actor as soon as one
 * witness belongs to it. Not if the protocol has an actor itself or its values have to be sendable. */

static bool infers_isolation(const OneOptions *o) {
    return o && (o->default_main_actor || one_feature(o, "InferIsolatedConformances"));
}

static bool wants_sendable(OneCx *cx, const Dcl *proto, bool *known) {
    DclList closure;
    if (!dl_closure(cx, proto, &closure)) *known = false;
    for (uint32_t i = 0; i < closure.count; i++) {
        const Dcl *p = closure.items[i];
        if (dcl_is_known(cx, p, DCL_K_SENDABLE)) return true;
        if ((p->flags & DCL_F_MARKER) && sv_eq_cstr(p->name, "SendableMetatype")) return true;
    }
    return false;
}

static bool on_same_actor(const DclIso *a, const DclIso *b) {
    return a->kind == DCL_ISO_GLOBAL_ACTOR && b->kind == DCL_ISO_GLOBAL_ACTOR && a->actor == b->actor;
}

/* Members of the protocol, not the entries of its table: one of Objective-C has none. */
static DclIso infer_from_witnesses(OneCx *cx, const DclConf *c, const DclIso *of_type) {
    const DclIso none = {.kind = DCL_ISO_NONE}, unknown = {.kind = DCL_ISO_UNKNOWN};
    DclList members;
    bool open = false;
    if (!dcl_members(cx, c->proto, &members)) return unknown;
    for (uint32_t i = 0; i < members.count; i++) {
        const Dcl *d = members.items[i];
        DclWitness w;
        if (d->kind != DCL_FUNC && d->kind != DCL_INIT && !dl_is_storage(d)) continue;
        if (!dcl_witness(cx, c, d, &w)) {
            open = true;
            continue;
        }
        if (!w.decl) continue;
        const DclIso iso = dcl_isolation(cx, w.decl);
        if (on_same_actor(&iso, of_type) && !iso.maybe) return *of_type;
        open |= iso.kind == DCL_ISO_UNKNOWN || iso.maybe;
    }
    return open ? unknown : none;
}

static DclIso infer_isolation(OneCx *cx, const DclConf *c) {
    const DclIso none = {.kind = DCL_ISO_NONE}, unknown = {.kind = DCL_ISO_UNKNOWN};
    const DlHeritage *h = dl_heritage(cx, c->where);
    bool known = true;
    if (c->iso.kind == DCL_ISO_GLOBAL_ACTOR || !infers_isolation(dcl_options_of(cx, c->where))) return c->iso;
    const DlStated *s = h ? written_at(cx, h, c->proto, &known) : NULL;
    if (!h || !known) return unknown;
    if (s && (s->nonisolated || s->preconcurrency || s->unchecked)) return none;
    const DclIso of_type = dcl_isolation(cx, c->where), of_proto = dcl_isolation(cx, c->proto);
    if (of_type.kind == DCL_ISO_UNKNOWN) return unknown;
    if (of_type.kind != DCL_ISO_GLOBAL_ACTOR || of_proto.kind == DCL_ISO_GLOBAL_ACTOR) return none;
    if (of_proto.kind == DCL_ISO_UNKNOWN) return unknown;
    const bool sendable = wants_sendable(cx, c->proto, &known);
    if (!known) return unknown;
    return sendable ? none : infer_from_witnesses(cx, c, &of_type);
}

/* While a witness is being looked for, the record is out already and still says NONE; its reader waits for the outer call. */
static void isolate(OneCx *cx, const DclConf *c) {
    DlCell *cell = dl_cell(cx, c, DL_ISO);
    if (!dl_open(cx, cell)) return;
    const DclIso iso = infer_isolation(cx, c);
    ((DclConf *)(uintptr_t)c)->iso = iso;
    dl_close(cx, cell, iso.kind != DCL_ISO_UNKNOWN, c, 1);
}

/* ---- Answers ---- */

bool dcl_conformances(OneCx *cx, const Dcl *type, const DclConf *const **out, uint32_t *count) {
    const DlCell *c = stated_here(cx, type);
    *out = c->items;
    *count = c->count;
    for (uint32_t i = 0; i < *count; i++) isolate(cx, (*out)[i]);
    return c->state == DL_KNOWN;
}

/* An open list has records already, but not all: its answer is no more than "found". */
static bool find_here(OneCx *cx, const Dcl *type, const Dcl *proto, const DclConf **out) {
    const DlCell *pair = dl_cell_of(cx, type, proto), *all;
    if (pair->state != DL_NEW) {
        *out = pair->items;
        return pair->state == DL_KNOWN;
    }
    all = stated_here(cx, type);
    pair = dl_cell_of(cx, type, proto);
    *out = pair->state == DL_KNOWN ? pair->items : NULL;
    return *out || all->state == DL_KNOWN;
}

bool dcl_find_conformance_raw(OneCx *cx, const Dcl *type, const Dcl *proto, const DclConf **out) {
    Elsewhere other;
    *out = NULL;
    if (!dcl_is_type(type)) return true;
    if (!find_here(cx, type, proto, out)) return false;
    if (!*out && type->image) {
        if (!stated_elsewhere(cx, type, proto, &other)) return false;
        if (other.where) {
            DclConf *c = new_record(cx, type, proto, other.where);
            if (!fill_record(cx, c, other.implied, other.derived)) {
                c->iso.kind = DCL_ISO_UNKNOWN;
                dl_not_known(cx, dl_cell_of(cx, type, proto));
                return false;
            }
            c->unavailable = other.unavailable;
            *out = c;
        }
    }
    return true;
}

bool dcl_find_conformance(OneCx *cx, const Dcl *type, const Dcl *proto, const DclConf **out) {
    if (!dcl_find_conformance_raw(cx, type, proto, out)) return false;
    if (*out) isolate(cx, *out);
    return true;
}

const Ty *dl_conf_self(OneCx *cx, const DclConf *conf) {
    const Ty *t = dl_without_self(dcl_type(cx, conf->type));
    if (ty_known(t)) t = ty_reduce(cx, t, conf->sig);
    return ty_known(t) ? t : NULL;
}

/* Every protocol whose extensions may help out: stated, implied, or added by the import of a header. */
bool dl_all_protocols(OneCx *cx, const Dcl *type, DclList *out) {
    DlCell *c = dl_cell(cx, type, DL_ALL_PROTOCOLS);
    if (dl_open(cx, c)) {
        DlOnce all = {0};
        const GenSig *sig;
        bool known = dl_is_rooted(cx, type) && dcl_sig(cx, type, &sig);
        const Ty *t = known ? dl_without_self(dcl_type(cx, type)) : NULL;
        for (; known && t; t = ty_superclass(cx, t, sig)) {
            const Dcl *d = ty_known(t) ? ty_decl(t) : NULL;
            const DlCell *stated = d ? stated_here(cx, d) : NULL;
            const DlHeritage *h = d && d->image ? dl_heritage(cx, d) : NULL;
            known = stated && stated->state == DL_KNOWN && (!d->image || h);
            for (uint32_t i = 0; known && i < stated->count; i++) {
                dl_add_once(dl_arena(cx), &all, ((const DclConf *const *)stated->items)[i]->proto);
            }
            DclList natural = {0};
            known = known && (!d->image || unwritten(cx, d, &natural));
            for (uint32_t i = 0; known && i < natural.count; i++) dl_add_once(dl_arena(cx), &all, natural.items[i]);
            for (uint32_t i = 0; known && h && i < h->protos.count; i++) {
                DclList closure;
                known = dl_closure(cx, h->protos.items[i].proto, &closure);
                for (uint32_t k = 0; k < closure.count; k++) dl_add_once(dl_arena(cx), &all, closure.items[k]);
            }
            DclVec listed = {0};
            /* Close the protocols of source extensions before appending the already complete image list. */
            if (known && d->image) known = dcl_library_protocols(cx, d, &listed);
            if (known && dcl_from_image(d)) known = dcl_image_protocols(cx, d, &listed);
            for (uint32_t i = 0; known && i < listed.count; i++) dl_add_once(dl_arena(cx), &all, listed.items[i]);
        }
        dl_close(cx, c, known, all.list.items, all.list.count);
    }
    *out = (DclList){c->items, c->count};
    return c->state == DL_KNOWN;
}

bool dcl_protocols_in_build(OneCx *cx, const Dcl *type, DclList *out) {
    *out = (DclList){0};
    return !type->image || dcl_from_image(type) || dl_all_protocols(cx, type, out);
}

static bool is_bare_any_object(const Ty *t) {
    if (ty_is(t, TY_OPENED)) t = t->as.opened.exist;
    return ty_is(t, TY_EXIST) && t->as.exist.any_object && !t->as.exist.proto_count && !t->as.exist.superclass;
}

bool dcl_may_lack(OneCx *cx, const Dcl *member, const Ty *base, const GenSig *sig) {
    if (ty_is(base, TY_METATYPE) || (ty_is(base, TY_EXIST_META) && is_bare_any_object(base->as.inner)))
        base = base->as.inner;
    const Dcl *entity = member->kind == DCL_ACCESSOR ? member->parent : member;
    if (is_bare_any_object(base) && member->kind != DCL_INIT &&
        ((member->flags & (DCL_F_OBJC | DCL_F_DYNAMIC)) || dcl_foreign(cx, entity)))
        return true;
    if (!(member->flags & DCL_F_OPTIONAL)) return false;
    for (const Ty *t = base; ty_known(t); t = ty_superclass(cx, t, sig)) {
        const Dcl *cls = ty_decl(t);
        const DclConf *conf = NULL;
        if (cls && cls->kind == DCL_CLASS && dcl_foreign(cx, cls) && dcl_find_conformance(cx, cls, member->parent, &conf) && conf)
            return false;
    }
    return true;
}
