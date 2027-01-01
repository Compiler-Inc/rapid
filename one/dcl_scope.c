/* dcl_scope.c: names to declarations, and written types to Ty. */
#include "attr_words.h"
#include "dcl_in.h"
#include "dcl_lists.h"
#include "module_rank.h"
#include "parser.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* ---- Seeing ---- */

bool dcl_visible(const Dcl *d, const DclFile *from) {
    const DclRec *r = dcl_rec(d);
    if (!from || !r->mod) return true;
    if (r->mod == from->mod) return d->access > DCL_FILEPRIVATE || r->in == from || r->local;
    if (d->access >= DCL_PUBLIC ||
        (d->access == DCL_PACKAGE &&
         (dcl_in_package(d) || (from->mod->package_name && r->mod->package_name &&
                                !strcmp(from->mod->package_name, r->mod->package_name)))))
        return !dcl_is_foreign_spi(d, from);
    for (uint32_t i = 0; i < from->imports.count; i++) {
        if (from->imports.items[i].mod == r->mod && from->imports.items[i].testable) return d->access >= DCL_INTERNAL;
    }
    return false;
}

/* The type itself for a type and for an extension of it. */
static const Dcl *type_here(const Dcl *d) {
    return d->kind == DCL_EXTENSION ? dcl_rec(d)->body->nominal : d;
}

/* The type that `private` keeps `d` in: that of `d` itself or of the innermost declaration around it that says so. */
static const Dcl *private_to(const Dcl *d) {
    for (const Dcl *p = d; p && p->parent && p->parent->kind != DCL_MODULE; p = p->parent) {
        const bool own = p->kind != DCL_CASE && p->parent->kind != DCL_PROTOCOL;   /* those have the access of the type */
        if (own && dcl_rec(p)->formal == DCL_PRIVATE) return type_here(p->parent);
    }
    return NULL;
}

/* Does code at `scope`, in `file`, see `d`? NULL as `scope`: from anywhere in the file. `private` opens to the type around
 * it, to all that stands in that type, and to the extensions of the type in the same file. */
static bool sees(const Dcl *d, const Dcl *scope, const DclFile *file) {
    if (!dcl_visible(d, file)) return false;
    const Dcl *home = scope && d->access == DCL_PRIVATE ? private_to(d) : NULL;
    if (!home) return true;
    for (const Dcl *s = scope; s; s = s->parent) {
        s = type_here(s);
        if (!s || s == home) return s != NULL;
    }
    return false;
}

bool dcl_sees(const Dcl *d, const Dcl *from) {
    return sees(d, from, dcl_rec(from)->in);
}

bool dcl_in_package(const Dcl *d) {
    const DclMod *m = dcl_rec(d)->mod;
    return m && (!m->image || m->same_package);
}

static bool names_type(const Dcl *d) {
    return dcl_is_type(d) || d->kind == DCL_PROTOCOL || d->kind == DCL_TYPEALIAS || d->kind == DCL_ASSOC;
}

static void add_once(Arena *arena, DclVec *list, const Dcl *d) {
    for (uint32_t i = 0; i < list->count; i++) {
        if (list->items[i] == d) return;
    }
    *ONE_PUSH(arena, list) = d;
}

/* ---- The top level ---- */

/* Which declarations of a name count. */
typedef enum Want { WANT_ALL, WANT_TYPES, WANT_MACROS, WANT_OPERATORS, WANT_PRECEDENCE, WANT_OP_FUNCS } Want;

static bool is_wanted(const Dcl *d, Want want) {
    switch (want) {
        case WANT_TYPES: return names_type(d);
        case WANT_MACROS: return d->kind == DCL_MACRO;
        case WANT_OPERATORS: return d->kind == DCL_OPERATOR;
        case WANT_PRECEDENCE: return d->kind == DCL_PRECEDENCE;
        case WANT_OP_FUNCS: return d->kind == DCL_FUNC;
        default: return true;
    }
}

/* False: a declaration of that name cannot be read, so the others are not the whole answer. */
static bool names_in_mod(OneCx *cx, const DclMod *mod, const DclFile *file, StrView name, Want want, DclVec *out) {
    Arena *arena = dcl_table(cx)->arena;
    if (mod->ops) {
        DclVec found = {0};
        const bool known = !mod->ops->top || mod->ops->top(cx, mod->ops_ctx, mod->dcl, name, &found);
        for (uint32_t i = 0; i < found.count; i++) {
            if (is_wanted(found.items[i], want)) add_once(arena, out, found.items[i]);
        }
        return known;
    }
    for (uint32_t i = dcl_names_first(&mod->names, name); i; i = mod->names.entries.items[i - 1].next) {
        const Dcl *d = mod->names.entries.items[i - 1].d;
        if (is_wanted(d, want) && dcl_visible(d, file)) *ONE_PUSH(arena, out) = d;
    }
    return true;
}

typedef ONE_VEC(const DclMod *) ModVec;

static bool seen_mod(Arena *arena, ModVec *seen, const DclMod *mod) {
    for (uint32_t i = 0; i < seen->count; i++) {
        if (seen->items[i] == mod) return true;
    }
    *ONE_PUSH(arena, seen) = mod;
    return false;
}

static bool names_through(OneCx *cx, const DclMod *mod, const DclFile *file, StrView name, Want want, ModVec *seen,
                          DclVec *out) {
    if (!mod || seen_mod(dcl_table(cx)->arena, seen, mod)) return true;
    bool known = names_in_mod(cx, mod, file, name, want, out);
    for (uint32_t i = 0; i < mod->files.count; i++) {
        const DclFile *f = mod->files.items[i];
        for (uint32_t k = 0; k < f->imports.count; k++) {
            const DclImport *imp = &f->imports.items[k];
            if (!imp->exported) continue;
            if (imp->member.len && !sv_eq(imp->member, name)) continue;
            known &= names_through(cx, imp->mod, file, name, want, seen, out);
        }
    }
    return known;
}

/* The modules that pairs of imports add to what `file` sees; `of`: only those that this module declares, NULL: all. */
static bool names_in_overlays(OneCx *cx, const DclFile *file, const DclMod *of, StrView name, Want want, ModVec *seen,
                              DclVec *out) {
    bool known = true;
    if (!file) return true;
    if (file->overlays_for != file->imports.count) dcl_find_overlays(cx, (DclFile *)(uintptr_t)file);
    for (uint32_t i = 0; i < file->overlays.count; i++) {
        const DclOverlay *o = &file->overlays.items[i];
        if (of && o->of != of) continue;
        if (o->member.len && (want == WANT_MACROS || !sv_eq(o->member, name))) continue;
        known &= names_through(cx, o->mod, file, name, want, seen, out);
    }
    return known;
}

static const Dcl *renamed(OneCx *cx, const Dcl *alias);

/* Libraries give types of other libraries a second name that is the same one: an alias for a type that is found beside it
 * is no second type. */
static bool is_concrete_image_alias(const Dcl *d) {
    return d->kind == DCL_TYPEALIAS && dcl_from_image(d) &&
           (!d->ast || (d->ast->kind == DECL_TYPEALIAS && !d->ast->as.alias_decl.generics.param_count));
}

static void drop_renamings(OneCx *cx, DclVec *found) {
    uint32_t kept = 0;
    for (uint32_t i = 0; i < found->count && found->count > 1; i++) {
        const Dcl *d = found->items[i], *means = d->kind == DCL_TYPEALIAS ? renamed(cx, d) : NULL;
        const Ty *dt = !means && is_concrete_image_alias(d) ? dcl_type(cx, d) : NULL;
        if (dt && (!ty_known(dt) || (dt->flags & (TY_HAS_PARAM | TY_HAS_ASSOC)))) dt = NULL;
        bool again = false;
        for (uint32_t k = 0; k < found->count && (means || dt) && !again; k++) {
            const Dcl *o = found->items[k];
            if (means) again = o == means || (k < kept && o->kind == DCL_TYPEALIAS && renamed(cx, o) == means);
            else again = k < kept && is_concrete_image_alias(o) && dcl_type(cx, o) == dt;
        }
        if (!again) found->items[kept++] = d;
    }
    if (kept) found->count = kept;
}

/* Every file imports them without a word. */
static const char *const always[] = {"Swift", "_Concurrency", "_StringProcessing"};

static void drop_hidden_types(DclVec *found, const DclMod *named);

/* What `mod.name` means in `file`. `Swift.Task` and `Swift.Regex` are found too: the standard library stands for the
 * modules that come with it. */
static bool names_of_module(OneCx *cx, const DclMod *mod, const DclFile *file, StrView name, Want want, DclVec *out) {
    ModVec seen = {0};
    bool known = names_through(cx, mod, file, name, want, &seen, out);
    for (size_t i = 1; mod && mod == dcl_table(cx)->swift && !out->count && i < sizeof always / sizeof always[0]; i++) {
        known &= names_through(cx, dcl_mod_named(cx, sv_from_cstr(always[i]), false), file, name, want, &seen, out);
    }
    known = !mod || (names_in_overlays(cx, file, mod, name, want, &seen, out) && known);
    drop_renamings(cx, out);
    drop_hidden_types(out, mod);
    return known;
}

/* A name that a C header has and that was not understood: another module's declaration must not take its place. */
static bool is_left_out(OneCx *cx, const DclMod *own, const ModVec *seen, StrView name) {
    for (uint32_t i = 0; i < seen->count; i++) {
        const DclMod *mod = seen->items[i];
        const char *why = mod->left_out ? mod->left_out(mod->over_ctx, name) : NULL;
        if (!why) continue;
        dcl_unknown(cx, own->dcl, "`%.*s` of a C header: %s", (int)name.len, name.ptr, why);
        return true;
    }
    return false;
}

static unsigned type_rank(const Dcl *d, const DclMod *named) {
    if (!names_type(d)) return 0;
    const DclMod *mod = dcl_rec(d)->mod;
    /* A visible type in the named module hides same-named types it re-exports. */
    return mod == named ? UINT_MAX : module_rank(mod->name);
}

/* Leaves the types out that those of other modules hide. Functions of one name stay beside each other. */
static void drop_hidden_types(DclVec *found, const DclMod *named) {
    unsigned most = 0;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < found->count; i++) {
        const unsigned rank = type_rank(found->items[i], named);
        if (rank > most) most = rank;
    }
    for (uint32_t i = 0; i < found->count; i++) {
        const Dcl *d = found->items[i];
        if (!names_type(d) || type_rank(d, named) == most) found->items[kept++] = d;
    }
    found->count = kept;
}

/* Declarations of the module itself hide those of imported ones, and all others hide those of the standard library. */
static bool lookup_top(OneCx *cx, const DclFile *file, StrView name, Want want, DclVec *out) {
    const DclTable *t = dcl_table(cx);
    const DclMod *own = file ? file->mod : t->mods.items[0];
    if (!names_in_mod(cx, own, file, name, want, out)) return false;
    if (out->count && want != WANT_OPERATORS && want != WANT_OP_FUNCS) return true;   /* operators overload across modules */
    ModVec seen = {0};
    (void)seen_mod(t->arena, &seen, own);
    DclVec found = {0}, scoped = {0};
    bool known = true;
    /* Specific `import <kind> M.Name` imports shadow whole-module imports for `Name`. */
    if (want != WANT_MACROS && want < WANT_OPERATORS) {
        for (uint32_t i = 0; i < own->files.count; i++) {
            const DclFile *f = own->files.items[i];
            if (f != file && !f->has_exported) continue;
            for (uint32_t k = 0; k < f->imports.count; k++) {
                const DclImport *import = &f->imports.items[k];
                if (f != file && !import->exported) continue;
                if (!import->member.len || !sv_eq(import->member, name)) continue;
                known &= names_through(cx, import->mod, file, name, want, &seen, &scoped);
            }
        }
    }
    if (scoped.count) {
        found = scoped;
    } else {
        for (uint32_t i = 0; i < own->files.count; i++) {
            const DclFile *f = own->files.items[i];
            if (f != file && !f->has_exported) continue;
            for (uint32_t k = 0; k < f->imports.count; k++) {
                const DclImport *import = &f->imports.items[k];
                if (f != file && !import->exported) continue;
                /* `import struct M.S` brings the type S, and no macro of that name. */
                if (import->member.len && (want == WANT_MACROS || (want < WANT_OPERATORS && !sv_eq(import->member, name)))) continue;
                known &= names_through(cx, import->mod, file, name, want, &seen, &found);
            }
        }
    }
    known &= names_in_overlays(cx, file, NULL, name, want, &seen, &found);
    known &= names_through(cx, own->bridging, file, name, want, &seen, &found);
    for (size_t i = 0; i < sizeof always / sizeof always[0]; i++) {
        known &= names_through(cx, dcl_mod_named(cx, sv_from_cstr(always[i]), false), file, name, want, &seen, &found);
    }
    if (!known || (want != WANT_MACROS && is_left_out(cx, own, &seen, name))) return false;
    drop_renamings(cx, &found);
    drop_hidden_types(&found, NULL);
    bool other = false;
    for (uint32_t i = 0; i < found.count; i++) other |= dcl_rec(found.items[i])->mod != t->swift;
    for (uint32_t i = 0; i < found.count; i++) {
        if (!other || want == WANT_OPERATORS || want == WANT_OP_FUNCS || dcl_rec(found.items[i])->mod != t->swift) {
            *ONE_PUSH(t->arena, out) = found.items[i];
        }
    }
    return true;
}

bool dcl_lookup_top(OneCx *cx, const DclFile *file, StrView name, bool types, DclVec *out) {
    return lookup_top(cx, file, name, types ? WANT_TYPES : WANT_ALL, out);
}

bool dcl_lookup_top_operators(OneCx *cx, const DclFile *file, StrView name, DclVec *out) {
    return lookup_top(cx, file, name, WANT_OP_FUNCS, out);
}

bool dcl_operators(OneCx *cx, const DclFile *file, StrView name, bool groups, DclVec *out) {
    dcl_settle(cx);
    return lookup_top(cx, file, name, groups ? WANT_PRECEDENCE : WANT_OPERATORS, out);
}

static const DclFile *file_number(OneCx *cx, uint32_t file) {
    const DclMod *own = dcl_rec(dcl_this_module(cx))->mod;
    for (uint32_t i = 0; i < own->files.count; i++) {
        if (own->files.items[i]->index == file) return own->files.items[i];
    }
    return NULL;
}

bool dcl_top_named(OneCx *cx, uint32_t file, StrView name, DclList *out) {
    dcl_settle(cx);
    DclVec found = {0};
    const bool known = lookup_top(cx, file_number(cx, file), name, WANT_ALL, &found);
    *out = (DclList){found.items, found.count};
    return known;
}

static bool macros_in(OneCx *cx, const DclFile *from, StrView module, StrView name, bool freestanding, DclList *out) {
    dcl_settle(cx);
    DclVec found = {0};
    const bool known = module.len ? names_of_module(cx, dcl_mod_named(cx, module, false), from, name, WANT_MACROS, &found)
                                  : lookup_top(cx, from, name, WANT_MACROS, &found);
    /* Those of the named module itself hide what it passes on. Without a module all of them are overloads. */
    bool own = false;
    for (uint32_t i = 0; module.len && i < found.count; i++) own |= sv_eq(dcl_module_of(found.items[i])->name, module);
    uint32_t kept = 0;
    for (uint32_t i = 0; i < found.count; i++) {
        if (own && !sv_eq(dcl_module_of(found.items[i])->name, module)) continue;
        if (dcl_has_attr(dcl_attrs(found.items[i]), freestanding ? "@freestanding" : "@attached")) found.items[kept++] = found.items[i];
    }
    *out = (DclList){found.items, kept};
    return known;
}

bool dcl_macros_of(OneCx *cx, const Dcl *scope, StrView module, StrView name, bool freestanding, DclList *out) {
    return macros_in(cx, scope ? dcl_rec(scope)->in : NULL, module, name, freestanding, out);
}

bool dcl_macros(OneCx *cx, uint32_t file, StrView module, StrView name, bool freestanding, DclList *out) {
    return macros_in(cx, file_number(cx, file), module, name, freestanding, out);
}

/* ---- Members ---- */

static void members_named(const DclBody *body, StrView name, Arena *arena, DclVec *out) {
    if (!body) return;
    for (uint32_t i = dcl_names_first(&body->names, name); i; i = body->names.entries.items[i - 1].next) {
        *ONE_PUSH(arena, out) = body->names.entries.items[i - 1].d;
    }
}

static int by_id(const void *a, const void *b) {
    const uint32_t x = (*(const Dcl *const *)a)->id, y = (*(const Dcl *const *)b)->id;
    return x < y ? -1 : x > y;
}

/* In the order of the extensions, however their names were entered. */
static void extension_members_named(OneCx *cx, const DclBody *body, StrView name, DclVec *out) {
    Arena *arena = dcl_table(cx)->arena;
    DclVec places = {0};
    bool sorted = true;
    for (uint32_t i = dcl_names_first(&body->in_extensions, name); i; i = body->in_extensions.entries.items[i - 1].next) {
        const Dcl *ext = body->in_extensions.entries.items[i - 1].d;
        const Dcl *last = places.count ? places.items[places.count - 1] : NULL;
        if (last == ext) continue;
        sorted = sorted && (!last || last->id < ext->id);
        *ONE_PUSH(arena, &places) = ext;
    }
    if (!sorted) qsort(places.items, places.count, sizeof *places.items, by_id);
    for (uint32_t i = 0; i < places.count; i++) {
        if (!i || places.items[i] != places.items[i - 1]) members_named(dcl_rec(places.items[i])->body, name, arena, out);
    }
}

typedef struct DclLookupEntry {
    const Dcl *nominal;
    StrView name;
    uint32_t hash;
    DclList list;
    bool known;
} DclLookupEntry;

struct DclLookupCache {
    DclLookupEntry *slots;
    uint32_t cap, used;
};

static uint32_t dcl_lk_hash(const Dcl *nominal, StrView name) {
    uint32_t h = nominal->id * 2654435761u;
    return h ^ (sv_hash(name) * 2246822519u);
}

static bool dcl_lk_get(const OneCx *cx, const Dcl *nominal, StrView name, uint32_t h, DclList *out, bool *known) {
    const struct DclLookupCache *c = cx->lookup_cache;
    if (!c || !c->cap) return false;
    const uint32_t mask = c->cap - 1u;
    uint32_t at = h & mask;
    while (c->slots[at].nominal) {
        const DclLookupEntry *e = &c->slots[at];
        if (e->nominal == nominal && e->hash == h && sv_eq(e->name, name)) {
            *out = e->list;
            *known = e->known;
            return true;
        }
        at = (at + 1u) & mask;
    }
    return false;
}

static void dcl_lk_put(OneCx *cx, const Dcl *nominal, StrView name, uint32_t h, DclList list, bool known) {
    struct DclLookupCache *c = cx->lookup_cache;
    if (!c) {
        c = ONE_NEW(cx->arena, struct DclLookupCache);
        cx->lookup_cache = c;
    }
    if (c->used * 2u >= c->cap) {
        const uint32_t cap = c->cap ? c->cap * 2u : 256u;
        DclLookupEntry *slots = ONE_NEW_N(cx->arena, DclLookupEntry, cap);
        const uint32_t mask = cap - 1u;
        for (uint32_t i = 0; i < c->cap; i++) {
            if (!c->slots[i].nominal) continue;
            uint32_t at = c->slots[i].hash & mask;
            while (slots[at].nominal) at = (at + 1u) & mask;
            slots[at] = c->slots[i];
        }
        c->slots = slots;
        c->cap = cap;
    }
    const uint32_t mask = c->cap - 1u;
    uint32_t at = h & mask;
    while (c->slots[at].nominal && !(c->slots[at].nominal == nominal && c->slots[at].hash == h && sv_eq(c->slots[at].name, name)))
        at = (at + 1u) & mask;
    if (!c->slots[at].nominal) c->used++;
    char *copy = name.len ? arena_copy_bytes(cx->arena, name.ptr, name.len) : "";
    c->slots[at] = (DclLookupEntry){.nominal = nominal, .name = sv_make(copy, name.len), .hash = h, .list = list, .known = known};
}

bool dcl_lookup(OneCx *cx, const Dcl *nominal, StrView name, DclList *out) {
    const DclTable *t = dcl_table(cx);
    DclVec found = {0};
    bool known = true;
    dcl_settle(cx);
    *out = (DclList){0};
    const bool use_cache = !cx->module->opening && !t->settling && !t->loose_extensions.count && !t->unsettled.count && !t->new_actors.count;
    const uint32_t h = use_cache ? dcl_lk_hash(nominal, name) : 0;
    if (use_cache && dcl_lk_get(cx, nominal, name, h, out, &known)) return known;
    const DclBody *body = dcl_rec(nominal)->body;
    if (!dcl_from_image(nominal)) {
        members_named(body, name, t->arena, &found);
        if (body && body->open) known = dcl_unknown(cx, nominal, "%s", body->open);
    }
    if (body) extension_members_named(cx, body, name, &found);
    for (uint32_t i = 0; i < t->mods.count; i++) {
        const DclMod *m = t->mods.items[i];
        if (m->ops && m->ops->members_named) known &= m->ops->members_named(cx, m->ops_ctx, nominal, name, &found);
    }
    uint32_t kept = 0;
    for (uint32_t i = 0; i < found.count; i++) {
        if (!dcl_init_traps(found.items[i])) found.items[kept++] = found.items[i];          /* only dcl_members shows those */
    }
    *out = (DclList){found.items, kept};
    if (use_cache && known) dcl_lk_put(cx, nominal, name, h, *out, known);
    return known;
}

/* The same. False only where an image cannot read one of the members, so that what was found says nothing. */
static bool lookup_all(OneCx *cx, const Dcl *nominal, StrView name, DclList *out) {
    return dcl_lookup(cx, nominal, name, out) || !dcl_from_image(nominal);
}

/* A name that a scope gives: a declaration, or a generic parameter. */
typedef struct Hit {
    const Dcl *d;
    const Dcl *through;                 /* the type in whose scope it was found; NULL: top level, local or qualified */
    const Dcl *witness_of;              /* `d` stands in a protocol that this type conforms to */
    const Ty *bound;                    /* it is a member of this class, which `where Self: C` asks for */
    const Dcl *rival, *rival_in;        /* what the type `rival_in` further in has by that name through a protocol */
    uint32_t depth, index;
    bool param, is_pack;
} Hit;

typedef struct Place { const Dcl *scope; const DclFile *file; bool heritage; SrcLoc loc; } Place;

static bool type_member_here(OneCx *cx, const Dcl *n, StrView name, Place from, Hit *hit) {
    DclList found;
    if (!lookup_all(cx, n, name, &found)) return false;
    const Dcl *best = NULL;
    for (uint32_t i = 0; i < found.count; i++) {
        const Dcl *d = found.items[i];
        if (!names_type(d) || !sees(d, from.scope, from.file)) continue;
        if (best && best != d && !(best->kind == DCL_TYPEALIAS && d->kind == DCL_TYPEALIAS)) return false;
        if (!best) best = d;
    }
    if (!best) return false;
    *hit = (Hit){.d = best, .through = n};
    return true;
}

bool dcl_protocol_closure(OneCx *cx, const DclVec *start, DclVec *out) {
    Arena *arena = dcl_table(cx)->arena;
    bool known = true;
    for (uint32_t i = 0; i < start->count; i++) add_once(arena, out, start->items[i]);
    for (uint32_t i = 0; i < out->count; i++) {
        const DclVec *bases;
        const Ty *superclass;
        if (!dcl_heritage(cx, out->items[i], &bases, &superclass)) {
            known = false;
            continue;
        }
        for (uint32_t k = 0; k < bases->count; k++) add_once(arena, out, bases->items[k]);
    }
    return known;
}

bool dcl_proto_family(OneCx *cx, const Dcl *proto, DclList *out, bool *class_bound) {
    DclVec start = {0}, all = {0};
    *class_bound = false;
    *ONE_PUSH(cx->scratch, &start) = proto;
    if (!dcl_protocol_closure(cx, &start, &all)) return false;
    for (uint32_t i = 0; i < all.count; i++) {
        const DclBody *body = dcl_body_of(cx, all.items[i]);
        *class_bound |= body->any_object || body->superclass || (all.items[i]->flags & (DCL_F_OBJC | DCL_F_CLASS_BOUND));
    }
    *out = (DclList){all.items, all.count};
    return true;
}

bool dcl_refines(OneCx *cx, const Dcl *proto, const Dcl *base, bool *known) {
    DclVec start = {0}, all = {0};
    *ONE_PUSH(cx->scratch, &start) = proto;
    *known = dcl_protocol_closure(cx, &start, &all);
    for (uint32_t i = 0; i < all.count; i++) {
        if (all.items[i] == base) {
            *known = true;
            return true;
        }
    }
    return false;
}

static int compare_names(StrView a, StrView b) {
    const uint32_t n = a.len < b.len ? a.len : b.len;
    const int order = n ? memcmp(a.ptr, b.ptr, n) : 0;
    return order ? order : a.len < b.len ? -1 : a.len > b.len;
}

/* The order of protocols in mangled names. */
static int compare_protocols(const Dcl *a, const Dcl *b) {
    const int order = compare_names(dcl_module_of(a)->name, dcl_module_of(b)->name);
    return order ? order : compare_names(a->name, b->name);
}

/* Several protocols may declare the same associated type. The one that stands for all is that of a protocol which does
 * not inherit it; among several, the first by name. */
static const Dcl *assoc_in(OneCx *cx, const DclVec *protocols, StrView name) {
    const Dcl *best = NULL;
    for (uint32_t i = 0; i < protocols->count; i++) {
        const Dcl *p = protocols->items[i], *own = NULL;
        DclList found;
        if (!lookup_all(cx, p, name, &found)) return NULL;
        for (uint32_t k = 0; k < found.count; k++) {
            if (found.items[k]->kind == DCL_ASSOC && found.items[k]->parent == p) own = found.items[k];
        }
        if (!own) continue;
        bool known, repeats = false;
        for (uint32_t k = 0; k < protocols->count && !repeats; k++) {
            const Dcl *q = protocols->items[k];
            if (q == p || !dcl_refines(cx, p, q, &known)) continue;
            DclList there;
            if (!lookup_all(cx, q, name, &there)) return NULL;
            for (uint32_t m = 0; m < there.count; m++) {
                repeats |= there.items[m]->kind == DCL_ASSOC && there.items[m]->parent == q;
            }
        }
        if (!repeats && (!best || compare_protocols(p, best->parent) < 0)) best = own;
    }
    return best;
}

const Dcl *dcl_assoc_named(OneCx *cx, const Dcl *proto, StrView name, bool *known) {
    DclVec start = {0}, all = {0};
    *ONE_PUSH(cx->scratch, &start) = proto;
    *known = dcl_protocol_closure(cx, &start, &all);
    return assoc_in(cx, &all, name);
}

/* In the protocols of a type: an associated type or an alias. */
static bool type_in_protocols(OneCx *cx, const DclVec *start, StrView name, Place from, Hit *hit) {
    DclVec all = {0};
    (void)dcl_protocol_closure(cx, start, &all);
    const Dcl *assoc = assoc_in(cx, &all, name);
    if (assoc) {
        *hit = (Hit){.d = assoc, .through = assoc->parent};
        return true;
    }
    for (uint32_t i = 0; i < all.count; i++) {
        if (type_member_here(cx, all.items[i], name, from, hit)) return true;
    }
    return false;
}

/* Kept once all of them are known. */
const DclVec *dcl_stated_protocols(OneCx *cx, const Dcl *type) {
    DclTable *t = dcl_table(cx);
    const DclVec *protocols;
    const Ty *superclass;
    DclBody *body = dcl_body_of(cx, type);
    if (body->stated_by == body->extensions.count + 1) return &body->stated;
    DclVec *all = ONE_NEW(t->arena, DclVec);
    bool known = dcl_heritage(cx, type, &protocols, &superclass) && !t->settling;
    for (uint32_t i = 0; i < protocols->count; i++) add_once(t->arena, all, protocols->items[i]);
    for (uint32_t i = 0; i < body->extensions.count; i++) {
        known &= dcl_heritage(cx, body->extensions.items[i], &protocols, &superclass);
        for (uint32_t k = 0; k < protocols->count; k++) add_once(t->arena, all, protocols->items[k]);
    }
    if (!known) return all;
    body->stated = *all;
    body->stated_by = body->extensions.count + 1;
    return &body->stated;
}

/* A type named `name` among the members of `type`, inherited ones included. */
static bool type_member(OneCx *cx, const Dcl *type, StrView name, Place from, Hit *hit) {
    DclVec protocols = {0};
    if (type->kind == DCL_PROTOCOL) {
        *ONE_PUSH(dcl_table(cx)->arena, &protocols) = type;
        return type_in_protocols(cx, &protocols, name, from, hit);
    }
    DclVec classes = {0};
    for (const Dcl *c = type; c;) {
        if (type_member_here(cx, c, name, from, hit)) return true;
        add_once(dcl_table(cx)->arena, &classes, c);
        const DclVec *stated = dcl_stated_protocols(cx, c);
        for (uint32_t i = 0; i < stated->count; i++) add_once(dcl_table(cx)->arena, &protocols, stated->items[i]);
        const Ty *superclass;
        const uint32_t before = classes.count;
        c = dcl_heritage(cx, c, &stated, &superclass) && superclass ? ty_decl(superclass) : NULL;
        if (c) add_once(dcl_table(cx)->arena, &classes, c);
        if (classes.count == before) break;                                  /* the source says: its own ancestor */
        classes.count = before;
    }
    if (!type_in_protocols(cx, &protocols, name, from, hit)) return false;
    hit->witness_of = type;
    return true;
}

static bool is_block_in(const DclLocals *l, uint32_t block, uint32_t outer) {
    while (block && block != outer) block = l->blocks.items[block - 1].parent;
    return block != 0;
}

/* A type declared in the body of `owner`, in the innermost block around `loc`. */
static bool local_type(OneCx *cx, const Dcl *owner, StrView name, SrcLoc loc, const DclFile *file, Hit *hit,
                       bool *unclear) {
    const DclLocals *l = dcl_locals(cx, owner, dcl_rec(owner)->in ? dcl_rec(owner)->in : dcl_file_of(cx, file ? file->index : cx->file));
    if (!l->cap) return false;
    const uint32_t hash = sv_hash(name);
    uint32_t at = hash & (l->cap - 1);
    while (l->slots[at].first && !(l->slots[at].hash == hash && sv_eq(l->slots[at].name, name))) at = (at + 1) & (l->cap - 1);
    const DclLocal *best = NULL;
    for (uint32_t i = l->slots[at].first; i; i = l->items.items[i - 1].next) {
        const DclLocal *x = &l->items.items[i - 1];
        if (!x->decl) continue;
        const AstDeclKind k = x->decl->kind;
        if (k != DECL_STRUCT && k != DECL_CLASS && k != DECL_ENUM && k != DECL_ACTOR && k != DECL_TYPEALIAS &&
            k != DECL_PROTOCOL) continue;
        if (x->block > 1) {                                                  /* 1 is the body itself */
            if (!l->placed || !loc.line) {
                *unclear = true;
                return false;
            }
            const DclBlock *b = &l->blocks.items[x->block - 1];
            if (loc.offset < b->first || loc.offset > b->last) continue;
        } else if (l->placed && loc.line && owner->kind != DCL_MODULE && loc.offset < l->blocks.items[0].first) {
            continue;                                                        /* the signature does not see into the body */
        }
        /* What a macro made stands in one place, so there two blocks beside each other cannot be told apart. */
        if (best && !is_block_in(l, x->block, best->block) && !is_block_in(l, best->block, x->block)) {
            *unclear = true;
            return false;
        }
        if (!best || x->block > best->block) best = x;                       /* inner blocks are opened later */
    }
    if (!best) return false;
    *hit = (Hit){.d = dcl_add_local(cx, best->decl, best->sub, owner)};
    return hit->d != NULL;
}

static bool has_locals(const Dcl *d) {
    return d->kind == DCL_FUNC || d->kind == DCL_INIT || d->kind == DCL_DEINIT || d->kind == DCL_ACCESSOR ||
           d->kind == DCL_VAR || d->kind == DCL_MODULE;
}

static bool generic_param(OneCx *cx, const Dcl *d, StrView name, Hit *hit) {
    if (!dcl_generic_index(cx, d, name, &hit->depth, &hit->index, &hit->is_pack)) return false;
    hit->param = true;
    hit->d = NULL;
    return true;
}

/* The type around the type `d`, whether it stands in its body or in an extension; NULL at the top. */
static const Dcl *type_around(const Dcl *d) {
    const Dcl *p = d->parent;
    if (p && p->kind == DCL_EXTENSION) p = dcl_rec(p)->body->nominal;
    return p && p->kind != DCL_MODULE ? p : NULL;
}

/* The alias that the compiler adds for what stands for an associated type. */
static bool is_added_alias(const Dcl *d) {
    return d->kind == DCL_TYPEALIAS && !d->ast && !d->image;
}

/* Does the type have it only because it conforms to a protocol? */
static bool comes_from_protocol(const Hit *hit) {
    return hit->d->kind == DCL_ASSOC || hit->through->kind == DCL_PROTOCOL || is_added_alias(hit->d);
}

static bool found_further_out(OneCx *cx, Hit *hit, const Hit *inner, const Dcl *inner_type, bool unsure) {
    /* An outer generic parameter shadows an inferred associated type inside nested types regardless of member order. */
    if (hit->param && inner->d && (inner->d->kind == DCL_ASSOC || is_added_alias(inner->d))) return !unsure;
    if (!inner->d || ((inner->through->kind != DCL_PROTOCOL || inner->d->kind == DCL_ASSOC) &&
                      !dcl_prefixed_assoc_name(cx, inner->d))) {
        hit->rival = inner->d;
        hit->rival_in = inner_type;
    }
    return !unsure;
}

/* The generic parameters of `d`, or of the types around the extension `d`. */
static bool param_here(OneCx *cx, const Dcl *d, StrView name, Hit *hit) {
    if (d->kind != DCL_EXTENSION) return generic_param(cx, d, name, hit);
    for (const Dcl *n = dcl_rec(d)->body->nominal; n; n = type_around(n)) {
        if (generic_param(cx, n, name, hit)) return true;
    }
    return false;
}

/* The compiler has printed the types of an image declaration, with the type around every member type. So only a parameter
 * has a name alone: the last word of `typealias Element = Element` is one, and not the alias itself. */
static bool printed_param(const DclTypeCx *t, StrView name, Hit *hit) {
    *hit = (Hit){0};
    if (!t->scope || !dcl_from_image(t->scope) || t->written) return false;
    for (const Dcl *d = t->scope; d; d = d->parent) {
        if (param_here(t->cx, d, name, hit)) return true;
    }
    return false;
}

typedef struct AliasSeen { const Dcl *alias; bool open, known; } AliasSeen;
typedef struct Clause { OneCx *cx; DclBody *body; ONE_VEC(AliasSeen) seen; } Clause;
static bool inherit(Clause *c, const AstType *x, Place at);

/* `extension P where Self: Q & C` or `protocol P where Self: Q & C`: what Q and C have is as near as what P has. */
static bool in_bounds_of_self(OneCx *cx, const Dcl *ext, StrView name, Place from, Hit *hit) {
    if ((ext->kind != DCL_EXTENSION && ext->kind != DCL_PROTOCOL) || !ext->ast || dcl_from_image(ext)) return false;
    const AstWhereClause *where = &ext->ast->as.type_decl.where_clause;
    const Place at = {ext, dcl_rec(ext)->in, true, ext->loc};
    for (uint32_t i = 0; i < where->req_count; i++) {
        const AstGenericReq *q = &where->reqs[i];
        if (q->kind != REQ_CONFORM || !q->lhs || q->lhs->kind != TYPE_SELF) continue;
        DclBody bound = {0};
        Clause clause = {.cx = cx, .body = &bound};
        (void)inherit(&clause, q->rhs, at);                                  /* what is not found, the signature says */
        if (type_in_protocols(cx, &bound.protocols, name, from, hit)) return true;
        if (!bound.superclass || !ty_decl(bound.superclass) || !type_member(cx, ty_decl(bound.superclass), name, from, hit)) continue;
        hit->bound = bound.superclass;
        return true;
    }
    return false;
}

/*
 * A type named without a qualifier, from the inside out. What a type has only through a protocol counts if nothing
 * further out has the name. The stock compiler takes the associated type all the same once it has worked out what
 * stands for it, so its answer depends on the order of its work unless both are one type: see dcl_names_hold.
 */
static bool find_type(OneCx *cx, Place at, StrView name, Hit *hit) {
    Hit inner = {0};
    const Dcl *inner_type = NULL, *nearest = NULL;
    bool unsure = false;
    *hit = (Hit){0};
    const DclFile *file = at.file;
    /* An image has resolved the names of members, so what it left is a parameter: `typealias Failure = Failure`. */
    for (const Dcl *d = at.scope; d && dcl_from_image(d); d = d->parent) {
        if (param_here(cx, d, name, hit)) return true;
    }
    for (const Dcl *d = at.scope; d; d = d->parent) {
        const Dcl *type = type_here(d);
        bool unclear = false;
        if (!nearest && type && dcl_is_type(type)) nearest = type;
        if (has_locals(d) && local_type(cx, d, name, at.loc, file, hit, &unclear)) return found_further_out(cx, hit, &inner, inner_type, unsure);
        if (unclear) return false;
        if (param_here(cx, d, name, hit)) return found_further_out(cx, hit, &inner, inner_type, unsure);
        if (!type || !(dcl_is_type(type) || type->kind == DCL_PROTOCOL) || (at.heritage && d == at.scope) ||
            !(type_member(cx, type, name, at, hit) || (type->kind == DCL_PROTOCOL && in_bounds_of_self(cx, d, name, at, hit)))) continue;
        if (type->kind == DCL_PROTOCOL || dcl_from_image(at.scope) || !comes_from_protocol(hit)) {
            return found_further_out(cx, hit, &inner, inner_type, unsure);
        }
        if (inner.d && !dcl_prefixed_assoc_name(cx, inner.d)) continue;
        inner = *hit;
        inner_type = type;
        if (is_added_alias(hit->d)) unsure = hit->through != type;
        else if (hit->d->kind != DCL_ASSOC) unsure = d->kind == DCL_EXTENSION || dcl_body_of(cx, type)->superclass;
    }
    *hit = inner;
    /* an image has resolved all its names but those of parameters and members */
    if (at.scope && dcl_from_image(at.scope) && (inner.d || DCL_OPS(at.scope)->named)) return inner.d;
    DclVec found = {0};
    if (!dcl_lookup_top(cx, file, name, true, &found)) return false;
    if (!found.count && inner.d) return true;
    if (found.count != 1) return false;
    *hit = (Hit){.d = found.items[0]};
    /* An inherited alias that renames the very same declaration adds no ambiguity. */
    if (unsure && inner.d && inner.d->kind == DCL_TYPEALIAS && renamed(cx, inner.d) == hit->d) return true;
    /* Inside a nested type, a module declaration is in lexical scope before a
     * witness inferred for an enclosing type. An explicit member won above. */
    if (inner.d && nearest != inner_type && !hit->d->image &&
        (inner.d->kind == DCL_ASSOC || is_added_alias(inner.d))) return true;
    return found_further_out(cx, hit, &inner, inner_type, unsure);
}

static bool names_module(OneCx *cx, StrView name, const DclMod **out) {
    *out = dcl_mod_named(cx, name, false);
    return *out != NULL;
}

const AstType *dcl_plain_type(const AstType *type) {
    while (type && type->kind == TYPE_ATTRIBUTED) type = type->as.attributed.inner;
    return type;
}

typedef struct DclNamed { const AstType *type; const Dcl *meant; } DclNamed;
struct DclNamedList {
    DclNamed *items;
    uint32_t count, cap;
};

void dcl_note_named(OneCx *cx, const AstType *type, const Dcl *meant) {
    if (!cx->named) cx->named = ONE_NEW(cx->arena, struct DclNamedList);
    *ONE_PUSH(cx->arena, cx->named) = (DclNamed){type, meant};
}

/* A name in the tree of an image declaration, as the image resolved it. True without hit->d: it cannot be read. */
static bool named_by_image(OneCx *cx, const Dcl *scope, const AstType *x, Hit *hit) {
    const Dcl *d;
    *hit = (Hit){0};
    if (!scope || !dcl_from_image(scope) || !DCL_OPS(scope)->named) return false;
    const struct DclNamedList *named = cx->named;
    if (named) {
        for (uint32_t i = named->count; i-- > 0;) {                        /* mostly the last one */
            if (named->items[i].type != x) continue;
            d = named->items[i].meant;
            *hit = (Hit){.d = d, .through = dcl_nominal(cx, d)};
            return true;
        }
    }
    if (!DCL_OPS(scope)->named(cx, DCL_OPS_CTX(scope), x, &d)) return true;
    if (!d) return false;
    *hit = (Hit){.d = d, .through = dcl_nominal(cx, d)};
    return true;
}

/* The declaration that a dotted name leads to, aliases followed. */
static const Ty *element_type(DclTypeCx *t, const AstType *x);

/* The aliases whose type is being looked at. One that needs itself for that leads nowhere. */
typedef struct Opened { const Dcl *alias; const struct Opened *up; } Opened;

/* Any number of aliases of aliases may follow each other. A circle comes round to the mark, which moves on ever later. */
typedef struct Trail { const Dcl *mark; uint32_t steps, until; } Trail;

static bool comes_round(Trail *t, const Dcl *alias) {
    if (t->mark == alias) return true;
    if (t->steps++ < t->until) return false;
    *t = (Trail){alias, 0, t->until * 2u + 1u};
    return false;
}

static const Dcl *step_to(OneCx *cx, const AstType *type, Place at, const Opened *open);

/* `keep_alias`: the first alias is the answer. */
static const Dcl *follow_to(OneCx *cx, const AstType *type, Place at, const Opened *open, bool keep_alias) {
    for (Trail trail = {0};;) {
        const Opened here = {at.scope, open};
        const Dcl *d = step_to(cx, type, at, &here);
        if (!d || d->kind != DCL_TYPEALIAS || keep_alias) return d;
        if (!d->ast) return ty_decl(dcl_type(cx, d));
        if (comes_round(&trail, d)) return NULL;
        for (const Opened *o = open; o; o = o->up) {
            if (o->alias == d) return NULL;
        }
        type = d->ast->as.alias_decl.aliased_type;
        at = (Place){d, dcl_rec(d)->in, false, d->loc};
    }
}

static const Dcl *follow(OneCx *cx, const AstType *type, Place at) { return follow_to(cx, type, at, NULL, false); }

/* The declaration with that name, be it an alias. */
static const Dcl *step_to(OneCx *cx, const AstType *type, Place at, const Opened *open) {
    type = dcl_plain_type(type);
    if (!type) return NULL;
    switch (type->kind) {
        case TYPE_ARRAY: return dcl_known(cx, DCL_K_ARRAY);
        case TYPE_DICT: return dcl_known(cx, DCL_K_DICTIONARY);
        case TYPE_OPTIONAL: case TYPE_IUO: return dcl_known(cx, DCL_K_OPTIONAL);
        case TYPE_NAMED: break;
        default: return NULL;
    }
    Hit hit;
    const StrView name = type->as.named.name.name;
    if (named_by_image(cx, at.scope, type, &hit)) {
        if (!hit.d) return NULL;
    } else if (!type->as.named.base) {
        if (!find_type(cx, at, name, &hit)) return NULL;
    } else {
        const AstType *base = dcl_plain_type(type->as.named.base);
        /* In front of `::` stands a module, whatever else has its name; so does a name that expansion gives as one. */
        const bool is_module = base->kind == TYPE_NAMED && (base->as.named.name.is_module || base->as.named.is_module);
        const Dcl *outer = is_module ? NULL : follow_to(cx, base, at, open, false);
        const DclMod *mod;
        if (outer) {
            if (!type_member(cx, outer, name, at, &hit)) return NULL;
        } else if (base->kind == TYPE_NAMED && !base->as.named.base && names_module(cx, base->as.named.name.name, &mod)) {
            DclVec found = {0};
            if (!names_of_module(cx, mod, at.file, name, WANT_TYPES, &found) || found.count != 1) return NULL;
            hit = (Hit){.d = found.items[0]};
        } else {
            return NULL;
        }
    }
    return hit.param ? NULL : hit.d;
}

/* The type or protocol that an alias of a library only gives another name. NULL: none, or it adds arguments. */
static const Dcl *renamed(OneCx *cx, const Dcl *alias) {
    const Dcl *d = alias;
    for (Trail trail = {0}; d && d->kind == DCL_TYPEALIAS;) {
        if (comes_round(&trail, d)) return NULL;
        if (!d->ast) {
            const Ty *t = dcl_type(cx, d);
            return ty_known(t) && t->kind == TY_NOMINAL && !t->as.nominal.arg_count ? t->as.nominal.decl : NULL;
        }
        const AstType *type = dcl_plain_type(d->ast->as.alias_decl.aliased_type);
        if (d->ast->as.alias_decl.generics.param_count) return NULL;
        for (const AstType *x = type; x; x = dcl_plain_type(x->as.named.base)) {
            if (x->kind != TYPE_NAMED || x->as.named.generic_arg_count) return NULL;
        }
        d = type ? step_to(cx, type, (Place){d, dcl_rec(d)->in, false, d->loc}, NULL) : NULL;
    }
    return d;
}

const Dcl *dcl_nominal_named(OneCx *cx, const AstType *type, const Dcl *scope, const DclFile *file) {
    const Dcl *d = follow(cx, type, (Place){scope, file, false, type ? type->loc : one_no_loc()});
    return d && (dcl_is_type(d) || d->kind == DCL_PROTOCOL) ? d : NULL;
}

const Dcl *dcl_inherited(OneCx *cx, const AstType *type, const Dcl *scope) {
    return follow(cx, type, (Place){scope, dcl_rec(scope)->in, true, type->loc});
}

const Dcl *dcl_protocol_of(OneCx *cx, const AstType *type, const Dcl *scope) {
    const Dcl *d = dcl_inherited(cx, type, scope);
    return d && d->kind == DCL_PROTOCOL ? d : NULL;
}

const Dcl *dcl_type_written(OneCx *cx, const AstType *type, const Dcl *scope, const DclFile *file, bool heritage) {
    return follow_to(cx, type, (Place){scope, file, heritage, type ? type->loc : one_no_loc()}, NULL, true);
}

/* Whether `type`, or a type that its aliases lead to, is written with arguments. `seen`: the aliases of compositions that
 * were looked into, each once. */
static bool has_args(OneCx *cx, const AstType *type, Place at, DclVec *seen) {
    for (Trail trail = {0};;) {
        type = dcl_plain_type(type);
        if (type->kind == TYPE_COMPOSITION) {
            for (uint32_t i = 0; i < type->as.comp.type_count; i++) {
                if (has_args(cx, type->as.comp.types[i], at, seen)) return true;
            }
            return false;
        }
        if (type->kind == TYPE_SUPPRESSED || type->kind == TYPE_ANY) return false;
        if (type->kind != TYPE_NAMED) return true;
        for (const AstType *x = type; x && x->kind == TYPE_NAMED; x = dcl_plain_type(x->as.named.base)) {
            if (x->as.named.generic_arg_count) return true;
        }
        const Dcl *d = follow_to(cx, type, at, NULL, true);
        if (!d || d->kind != DCL_TYPEALIAS || !d->ast || d->ast->as.alias_decl.generics.param_count) return false;
        type = dcl_plain_type(d->ast->as.alias_decl.aliased_type);
        if (!type || comes_round(&trail, d)) return false;
        if (type->kind == TYPE_COMPOSITION) {
            const uint32_t count = seen->count;
            add_once(cx->scratch, seen, d);
            if (seen->count == count) return false;
        }
        at = (Place){d, dcl_rec(d)->in, false, d->loc};
    }
}

bool dcl_has_args(OneCx *cx, const AstType *type, const Dcl *ext) {
    DclVec seen = {0};
    return has_args(cx, type, (Place){ext->parent, dcl_rec(ext)->in, false, type->loc}, &seen);
}

/* ---- The clause behind the name of a type ---- */

DclBuiltin dcl_builtin_base(OneCx *cx, const AstType *base, const Dcl *scope, const DclFile *file, bool heritage) {
    if (!base || base->kind != TYPE_NAMED || base->as.named.base || !sv_eq_cstr(base->as.named.name.name, "Builtin"))
        return DCL_NOT_BUILTIN;
    if (!file || file->mod->image) return DCL_BUILTIN_LIBRARY;
    const StrView name = base->as.named.name.name;
    Hit hit;
    if (find_type(cx, (Place){scope, file, heritage, base->loc}, name, &hit) || dcl_mod_named(cx, name, false)) return DCL_NOT_BUILTIN;
    for (uint32_t i = 0; i < file->imports.count; i++) {
        const DclImport *import = &file->imports.items[i];
        if (!import->mod && sv_eq(import->module, name) && !import->member.len && !import->submodule)
            return DCL_BUILTIN_IMPORTED;
    }
    return DCL_BUILTIN_MISSING;
}

static bool is_builtin_any_object(OneCx *cx, const AstType *x, Place at) {
    const AstType *base = x->kind == TYPE_NAMED ? x->as.named.base : NULL;
    if (!base || !sv_eq_cstr(x->as.named.name.name, "AnyObject")) return false;
    return dcl_builtin_base(cx, base, at.scope, at.file, at.heritage) != DCL_NOT_BUILTIN;
}

bool dcl_is_class_word(const AstType *type) {
    return type->kind == TYPE_NAMED && !type->as.named.base && !type->as.named.name.backticked &&
           sv_eq_cstr(type->as.named.name.name, "class");
}

/* The aliases that a clause has led to: each is looked into once, or `typealias A = B & B` over a few steps would double
 * the work with every one of them. One that is still open leads back to itself. */

static bool find_superclass(OneCx *cx, DclBody *body, const AstType *x, const Dcl *scope, bool heritage) {
    DclTypeCx t = {.cx = cx, .scope = scope, .heritage = heritage};
    if (x->as.named.generic_arg_count && !dcl_sig(cx, scope, &t.in)) return false;
    body->superclass = dcl_type_in(&t, x);
    return ty_known(body->superclass);
}

static bool inherit_alias(Clause *c, const Dcl *alias) {
    for (uint32_t i = 0; i < c->seen.count; i++) {
        if (c->seen.items[i].alias == alias) return !c->seen.items[i].open && c->seen.items[i].known;
    }
    const uint32_t at = c->seen.count;
    *ONE_PUSH(c->cx->scratch, &c->seen) = (AliasSeen){alias, true, false};
    const Place place = {alias, dcl_rec(alias)->in, false, alias->loc};
    const bool known = inherit(c, dcl_plain_type(alias->ast->as.alias_decl.aliased_type), place);
    c->seen.items[at] = (AliasSeen){alias, false, known};
    return known;
}

static bool inherit(Clause *c, const AstType *x, Place at) {
    OneCx *cx = c->cx;
    DclBody *body = c->body;
    x = dcl_plain_type(x);
    if (!x) return false;
    Arena *arena = dcl_table(cx)->arena;
    if (x->kind == TYPE_COMPOSITION) {
        bool known = true;
        for (uint32_t i = 0; i < x->as.comp.type_count; i++) known &= inherit(c, x->as.comp.types[i], at);
        return known;
    }
    if (x->kind == TYPE_EXISTENTIAL) return inherit(c, x->as.unary.inner, at);
    if (x->kind == TYPE_ANY) return true;
    if (x->kind == TYPE_SUPPRESSED) {
        const AstType *inner = dcl_plain_type(x->as.unary.inner);
        if (!inner || inner->kind != TYPE_NAMED) return false;
        if (sv_eq_cstr(inner->as.named.name.name, "Copyable")) body->not_copyable = true;
        else if (sv_eq_cstr(inner->as.named.name.name, "Escapable")) body->not_escapable = true;
        else return sv_eq_cstr(inner->as.named.name.name, "Sendable") ||
                    sv_eq_cstr(inner->as.named.name.name, "BitwiseCopyable");
        return true;
    }
    if (is_builtin_any_object(cx, x, at) || dcl_is_class_word(x)) {
        body->any_object = true;
        return true;
    }
    if (x->kind != TYPE_NAMED) return x->kind == TYPE_ARRAY || x->kind == TYPE_DICT || x->kind == TYPE_OPTIONAL;
    Hit hit;
    const Dcl *d = NULL;
    if (named_by_image(cx, at.scope, x, &hit)) d = hit.d;
    else if (!x->as.named.base && find_type(cx, at, x->as.named.name.name, &hit)) d = hit.d;
    else if (x->as.named.base) d = follow(cx, x, at);
    if (!d) return false;
    if (d->kind == DCL_TYPEALIAS && d->ast) {
        if (!d->ast->as.alias_decl.generics.param_count) return inherit_alias(c, d);
        d = follow(cx, d->ast->as.alias_decl.aliased_type, (Place){d, dcl_rec(d)->in, false, d->loc});
        if (!d) return false;
    }
    if (d->kind == DCL_PROTOCOL) add_once(arena, &body->protocols, d);
    if (d->kind != DCL_CLASS) return d->kind != DCL_ASSOC;                   /* else the raw type of an enum */
    if (x->as.named.generic_arg_count && dcl_table(cx)->settling) {
        const uint32_t count = x->as.named.generic_arg_count;
        const Ty **args = ONE_NEW_N(cx->arena, const Ty *, count);
        for (uint32_t i = 0; i < count; i++) args[i] = ty_unknown(cx);
        body->superclass = ty_nominal(cx, d, args, count);
        body->late_superclass = x;
        body->late_scope = at.scope;
        return true;
    }
    return find_superclass(cx, body, x, at.scope, at.heritage);
}

/* What is in the arguments of a superclass is known by the signature around it, which needs the protocols to be settled. */
static void find_late_superclass(OneCx *cx, const Dcl *d, DclBody *body) {
    const AstType *x = body->late_superclass;
    if (!x || dcl_table(cx)->settling) return;
    body->late_superclass = NULL;
    if (!body->superclass) return;                                           /* it was its own ancestor */
    if (find_superclass(cx, body, x, body->late_scope, body->late_scope == d)) return;
    body->heritage_known = false;
    dcl_unknown(cx, d, "a type in its inheritance clause is not found");
}

static void clauses_of(const Dcl *d, AstType *const **inherits, uint32_t *count, AstWhereClause *where) {
    *inherits = NULL;
    *count = 0;
    *where = (AstWhereClause){0};
    if (!d->ast) return;
    if (d->kind == DCL_ASSOC) {
        *inherits = d->ast->as.alias_decl.inherits;
        *count = d->ast->as.alias_decl.inherit_count;
        return;
    }
    *inherits = d->ast->as.type_decl.inherits;
    *count = d->ast->as.type_decl.inherit_count;
    if (d->kind == DCL_PROTOCOL) *where = d->ast->as.type_decl.where_clause;
}

bool dcl_heritage(OneCx *cx, const Dcl *d, const DclVec **protocols, const Ty **superclass) {
    static const DclVec none;
    *protocols = &none;
    *superclass = NULL;
    if (!dcl_is_type(d) && d->kind != DCL_PROTOCOL && d->kind != DCL_EXTENSION && d->kind != DCL_ASSOC) return true;
    dcl_settle(cx);
    DclBody *body = dcl_body_of(cx, d);
    const DclAsked asked = dcl_ask(dcl_table(cx), &body->heritage);
    if (asked == DCL_ASK_BUSY) return false;
    if (asked == DCL_ASK_NEW) {
        body->protocols = (DclVec){0};
        body->superclass = NULL;
        if (dcl_from_image(d) && (DCL_OPS(d)->heritage || !d->ast)) {
            const DclImageOps *ops = DCL_OPS(d);
            body->heritage_known = ops->heritage &&
                                   ops->heritage(cx, DCL_OPS_CTX(d), d, &body->protocols, &body->superclass);
        } else {
            AstType *const *inherits;
            uint32_t count;
            AstWhereClause where;
            clauses_of(d, &inherits, &count, &where);
            const Place at = {d, dcl_rec(d)->in, d->kind != DCL_ASSOC, d->loc};
            body->heritage_known = true;
            Clause clause = {.cx = cx, .body = body};
            for (uint32_t i = 0; i < count; i++) body->heritage_known &= inherit(&clause, inherits[i], at);
            for (uint32_t i = 0; i < where.req_count; i++) {                 /* `protocol P where Self: C` */
                const AstGenericReq *q = &where.reqs[i];
                if (q->kind != REQ_CONFORM || !q->lhs || q->lhs->kind != TYPE_SELF) continue;
                body->heritage_known &= inherit(&clause, q->rhs, at);
            }
            if (!body->heritage_known) dcl_unknown(cx, d, "a type in its inheritance clause is not found");
        }
        dcl_told(dcl_table(cx), &body->heritage, body->heritage_known);
    }
    find_late_superclass(cx, d, body);
    *protocols = &body->protocols;
    *superclass = body->superclass;
    return body->heritage_known;
}

/* ---- Conformances of a library written as source ---- */

/* The clause of `place`: 2 if it states `proto`, 1 if a protocol in it inherits that one, 0 neither. */
static int states(OneCx *cx, const Dcl *place, const Dcl *proto, bool *known) {
    const DclVec *stated;
    const Ty *superclass;
    DclVec all = {0};
    if (!dcl_heritage(cx, place, &stated, &superclass)) *known = false;
    for (uint32_t i = 0; i < stated->count; i++) {
        if (stated->items[i] == proto) return 2;
    }
    if (!dcl_protocol_closure(cx, stated, &all)) *known = false;
    for (uint32_t i = 0; i < all.count; i++) {
        if (all.items[i] == proto) return 1;
    }
    return 0;
}

static bool is_library_source(const Dcl *d) {
    return d->image && !dcl_from_image(d);
}

bool dcl_library_conformance(OneCx *cx, const Dcl *type, const Dcl *proto, const Dcl **where, bool *implied) {
    bool known = true;
    int best = 0;
    dcl_settle(cx);
    *where = NULL;
    if (is_library_source(type) && (best = states(cx, type, proto, &known)) > 0) *where = type;
    const DclBody *body = dcl_rec(type)->body;
    for (uint32_t i = 0; body && i < body->extensions.count && best < 2; i++) {
        const Dcl *ext = body->extensions.items[i];
        const int here = is_library_source(ext) ? states(cx, ext, proto, &known) : 0;
        /* If two modules imply the same conformance, the type's own module supplied it
         * before the other module extended the type. Import order cannot change its home. */
        if (here < best || !here) continue;
        if (here == best && (dcl_module_of(ext) != dcl_module_of(type) ||
                             dcl_module_of(*where) == dcl_module_of(type))) continue;
        best = here;
        *where = ext;
    }
    *implied = best == 1;
    return best > 0 || known;
}

/* All that such a type or an extension of it states, with what that inherits. */
bool dcl_library_protocols(OneCx *cx, const Dcl *type, DclVec *out) {
    dcl_settle(cx);
    const DclBody *body = dcl_rec(type)->body;
    const uint32_t count = body ? body->extensions.count : 0;
    for (uint32_t i = 0; i <= count; i++) {
        const Dcl *place = i ? body->extensions.items[i - 1] : type;
        const DclVec *stated;
        const Ty *superclass;
        if (!is_library_source(place)) continue;
        if (!dcl_heritage(cx, place, &stated, &superclass) || !dcl_protocol_closure(cx, stated, out)) return false;
    }
    return true;
}

/* Until dcl_image.c is linked in there are no images, only such libraries. */
__attribute__((weak)) bool dcl_image_conformance(OneCx *cx, const Dcl *type, const Dcl *proto, const Dcl **where,
                                                 bool *implied, bool *unavailable) {
    const bool known = dcl_library_conformance(cx, type, proto, where, implied);
    *unavailable = *where && ((*where)->flags & DCL_F_UNAVAILABLE);
    return known;
}

__attribute__((weak)) bool dcl_image_protocols(OneCx *cx, const Dcl *type, DclVec *out) {
    (void)cx, (void)type, (void)out;
    return true;
}

/* ---- Written types ---- */

static const Ty *no_type(DclTypeCx *t, const char *why) {
    if (t->left_out && *t->left_out) return ty_unknown(t->cx);               /* the value says it: no reason to report */
    dcl_unknown(t->cx, t->asked ? t->asked : t->scope, "%s", why);
    return ty_unknown(t->cx);
}

/* A module is in no file; what is asked about, an extension at the top of one, sees what its own file imports. The code
 * of a main file is in no declaration, and what is asked about is the module too: it sees what this file imports. */
static const DclFile *file_of(const DclTypeCx *t) {
    const DclFile *file = t->scope ? dcl_rec(t->scope)->in : NULL;
    if (!file && t->asked && !dcl_from_image(t->asked)) file = dcl_rec(t->asked)->in;
    return file || t->asked != dcl_this_module(t->cx) ? file : dcl_file_of(t->cx, t->cx->file);
}

static bool signature_so_far(const DclTypeCx *t, const GenReq **reqs, uint32_t *count) {
    if (t->build) {
        *reqs = t->build->reqs.items;
        *count = t->build->reqs.count;
    } else {
        *reqs = t->in ? t->in->reqs : NULL;
        *count = t->in ? t->in->req_count : 0;
    }
    return *count > 0;
}

typedef ONE_VEC(const Ty *) TyVec;

static bool ty_vec_has(const TyVec *list, const Ty *type) {
    for (uint32_t i = 0; i < list->count; i++) {
        if (list->items[i] == type) return true;
    }
    return false;
}

/* While walking from T.A.B to T, keep the destinations for bounds on both A and B.
 * A protocol of T can constrain Self.A.B directly, even if A's protocol does not. */
typedef struct PromisePath {
    const Dcl *assoc;
    DclVec *protocols;
    const Ty **superclass;
    const struct PromisePath *next;
} PromisePath;

static const PromisePath *promise_target(const PromisePath *path, const Ty *subject) {
    if (!ty_is(subject, TY_ASSOC) || !subject->as.assoc.assoc) return NULL;
    const Ty *base = subject->as.assoc.base;
    if (ty_is(base, TY_ASSOC)) {
        if (!path->next) return NULL;
        const PromisePath *prefix = promise_target(path, base);
        path = prefix ? prefix->next : NULL;
    } else if (!ty_is(base, TY_PARAM) && !ty_is(base, TY_SELF)) return NULL;
    return path && sv_eq(path->assoc->name, subject->as.assoc.assoc->name) ? path : NULL;
}

/* The protocols that a parameter or a type depending on one is known to conform to, and its superclass. */
static void promises_about_in(DclTypeCx *t, const Ty *subject, DclVec *protocols, const Ty **superclass, TyVec *active,
                              const PromisePath *rest) {
    Arena *arena = dcl_table(t->cx)->arena;
    Arena *scratch = t->cx->scratch;
    const GenReq *reqs;
    uint32_t count;
    signature_so_far(t, &reqs, &count);
    TyVec equiv = {0};
    *ONE_PUSH(scratch, &equiv) = subject;
    /* While building a signature, a written path can differ from the subject of an outer bound.
     * Consult its reduced form too, keeping the original path for the requirements under construction. */
    if (t->build && t->in && subject->kind == TY_ASSOC) {
        const Ty *reduced = ty_reduce(t->cx, subject, t->in);
        if (ty_known(reduced) && reduced != subject && (reduced->kind == TY_ASSOC || reduced->kind == TY_PARAM))
            *ONE_PUSH(scratch, &equiv) = reduced;
    }
    for (uint32_t e = 0; e < equiv.count; e++) {
        const Ty *cur = equiv.items[e];
        for (uint32_t i = 0; i < count; i++) {
            if (reqs[i].kind != GEN_SAME_TYPE) continue;
            const Ty *other = reqs[i].subject == cur ? reqs[i].type
                            : reqs[i].type == cur    ? reqs[i].subject
                                                     : NULL;
            if (!other || !ty_is_dependent(other) || ty_vec_has(&equiv, other)) continue;
            *ONE_PUSH(scratch, &equiv) = other;
        }
    }
    for (uint32_t e = 0; e < equiv.count; e++) {
        const Ty *cur = equiv.items[e];
        for (uint32_t i = 0; i < count; i++) {
            if (reqs[i].subject != cur) continue;
            if (reqs[i].kind == GEN_CONFORMS) add_once(arena, protocols, reqs[i].proto);
            if (reqs[i].kind == GEN_SUPERCLASS) *superclass = reqs[i].type;
        }
    }
    for (uint32_t e = 0; e < equiv.count; e++) {
        const Ty *cur = equiv.items[e];
        if (cur->kind != TY_ASSOC) continue;
        /* What the protocols of the base demand of an associated type of that name. */
        const Ty *base = cur->as.assoc.base;
        const PromisePath path = {cur->as.assoc.assoc, protocols, superclass, rest};
        DclVec of_base = {0}, all = {0};
        const DclVec *source = &of_base;
        if (ty_vec_has(active, base)) {
            if (!ty_vec_has(&equiv, base)) continue;
            source = protocols;
        } else {
            const Ty *ignored = NULL;
            *ONE_PUSH(scratch, active) = base;
            promises_about_in(t, base, &of_base, &ignored, active, &path);
            active->count--;
        }
        (void)dcl_protocol_closure(t->cx, source, &all);
        for (uint32_t i = 0; i < all.count; i++) {
            DclList found;
            (void)dcl_lookup(t->cx, all.items[i], cur->as.assoc.assoc->name, &found);
            for (uint32_t k = 0; k < found.count; k++) {
                const DclVec *stated;
                const Ty *base_class;
                if (found.items[k]->kind != DCL_ASSOC || !dcl_heritage(t->cx, found.items[k], &stated, &base_class)) continue;
                for (uint32_t m = 0; m < stated->count; m++) add_once(arena, protocols, stated->items[m]);
                if (base_class) *superclass = base_class;
            }
            const GenReq *preqs = NULL;
            uint32_t pcount = 0;
            if (dcl_proto_reqs(t->cx, all.items[i], &preqs, &pcount)) {
                for (uint32_t k = 0; k < pcount; k++) {
                    const GenReq *r = &preqs[k];
                    const PromisePath *dest = promise_target(&path, r->subject);
                    if (!dest) continue;
                    if (r->kind == GEN_CONFORMS && r->proto) add_once(arena, dest->protocols, r->proto);
                    else if (r->kind == GEN_SUPERCLASS && r->type) *dest->superclass = r->type;
                }
            }
        }
    }
}

static void promises_about(DclTypeCx *t, const Ty *subject, DclVec *protocols, const Ty **superclass) {
    TyVec active = {0};
    *ONE_PUSH(t->cx->scratch, &active) = subject;
    promises_about_in(t, subject, protocols, superclass, &active, NULL);
}

static const Ty *subst_member(DclTypeCx *t, const Dcl *alias, const Ty *const *args, uint32_t count);

/* `base` narrowed to a concrete type equated to it by same-type requirements in scope. */
static const Ty *same_concrete(DclTypeCx *t, const Ty *base) {
    if (!t->build && !t->as_written && t->in) {
        const Ty *reduced = ty_reduce(t->cx, base, t->in);
        if (reduced && ty_known(reduced) && reduced->kind != TY_PARAM && reduced->kind != TY_ASSOC) return reduced;
    }
    const GenReq *reqs;
    uint32_t count;
    for (uint32_t depth = 0; depth < 8 && (base->kind == TY_PARAM || base->kind == TY_ASSOC); depth++) {
        signature_so_far(t, &reqs, &count);
        const Ty *next = NULL;
        for (uint32_t i = 0; i < count; i++) {
            if (reqs[i].kind != GEN_SAME_TYPE) continue;
            if (reqs[i].subject == base && reqs[i].type && reqs[i].type != base) { next = reqs[i].type; break; }
            if (reqs[i].type == base && reqs[i].subject && reqs[i].subject != base) { next = reqs[i].subject; break; }
        }
        if (!next) break;
        if (!ty_is_dependent(next)) return next;
        base = next;
    }
    return NULL;
}

static const Ty *type_of_hit(DclTypeCx *t, const Hit *hit, const Ty *base, const AstType *named);

/* `base.name` for a base that is not known in full. */
static const Ty *dependent_member(DclTypeCx *t, const Ty *base, StrView name, const AstType *named) {
    DclVec protocols = {0}, all = {0};
    const Ty *superclass = NULL;
    promises_about(t, base, &protocols, &superclass);
    (void)dcl_protocol_closure(t->cx, &protocols, &all);
    const bool has_args = named && named->as.named.generic_arg_count > 0;
    const Dcl *assoc = has_args ? NULL : assoc_in(t->cx, &all, name);
    if (assoc) return ty_assoc(t->cx, base, assoc, t->build || t->as_written ? NULL : t->in);
    Hit hit;
    const Place from = {t->scope, file_of(t), t->heritage, named ? named->loc : one_no_loc()};
    for (uint32_t i = 0; i < all.count; i++) {
        if (!type_member_here(t->cx, all.items[i], name, from, &hit) || hit.d->kind != DCL_TYPEALIAS) continue;
        return type_of_hit(t, &hit, base, named);
    }
    return no_type(t, "an associated type is not found");
}

/* The associated type `assoc` of a type that is known: what its conformance says. */
static const Ty *witness_member(DclTypeCx *t, const Ty *base, const Dcl *assoc) {
    DclTable *table = dcl_table(t->cx);
    for (uint32_t i = 0; i < table->assoc_open.count; i += 2) {
        if (table->assoc_open.items[i] == base && table->assoc_open.items[i + 1] == dcl_type(t->cx, assoc)) {
            table->cycle_to = 0;                                             /* nothing on the way may be kept */
            return no_type(t, "an associated type that depends on itself");
        }
    }
    *ONE_PUSH(table->arena, &table->assoc_open) = base;
    *ONE_PUSH(table->arena, &table->assoc_open) = dcl_type(t->cx, assoc);
    const Conf *conf;
    const Ty *answer = NULL;
    if (ty_conforms(t->cx, base, assoc->parent, t->in, &conf) == TY_YES) answer = ty_witness_type(t->cx, conf, assoc, t->in);
    table->assoc_open.count -= 2;
    if (!ty_known(answer)) {
        table->cycle_to = 0;
        return no_type(t, "the conformance does not tell an associated type");
    }
    return answer;
}

/* ---- Generic arguments ---- */

static bool sig_for(DclTypeCx *t, const Dcl *d, const GenSig **sig) {
    if (dcl_from_image(d) && !d->image_id && dcl_rec(d)->local && d->parent) {
        return dcl_sig(t->cx, d->parent, sig);
    }
    return dcl_sig(t->cx, d, sig);
}

static uint32_t first_of_depth(const GenSig *sig, uint32_t depth) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < depth && i < sig->depth_count; i++) n += sig->depth_counts[i];
    return n;
}

/* Parameter `number` as the argument of the type that declares it: a pack is given as `Pack{repeat each T}`. */
const Ty *dcl_own_argument(OneCx *cx, const GenSig *sig, uint32_t number) {
    uint32_t depth = 0, index = number;
    while (index >= sig->depth_counts[depth]) index -= sig->depth_counts[depth++];
    const Ty *param = ty_param(cx, depth, index, sig->params[number].is_pack);
    if (!sig->params[number].is_pack) return param;
    const Ty *all = ty_pack_expansion(cx, param);
    return ty_pack(cx, &all, 1);
}

/* `d` or an extension of it is around the place where the type is written, so its parameters are meant. */
static bool inside(const DclTypeCx *t, const Dcl *d) {
    for (const Dcl *p = t->scope; p; p = p->parent) {
        if (p == d) return true;
        if (p->kind == DCL_EXTENSION) {
            for (const Dcl *n = dcl_rec(p)->body->nominal; n; n = type_around(n)) {
                if (n == d) return true;
            }
            if (d->kind == DCL_TYPEALIAS && p->ast &&
                dcl_type_written(t->cx, p->ast->as.type_decl.ext_type, p->parent, dcl_rec(p)->in, false) == d) {
                const Ty *aliased = dcl_type(t->cx, d);
                if (ty_is(aliased, TY_NOMINAL) && aliased->as.nominal.decl == dcl_rec(p)->body->nominal) {
                    const GenSig *sig = NULL;
                    if (dcl_sig(t->cx, d, &sig) && sig && aliased->as.nominal.arg_count == sig->param_count) {
                        bool identity = true;
                        for (uint32_t i = 0; i < sig->param_count && identity; i++)
                            identity = aliased->as.nominal.args[i] == dcl_own_argument(t->cx, sig, i);
                        if (identity) return true;
                    }
                }
            }
        }
    }
    return false;
}

/* `base` seen as the type that declares a member: itself or an ancestor. */
static const Ty *as_owner(DclTypeCx *t, const Ty *base, const Dcl *owner) {
    if (base->kind == TY_SELF) base = base->as.inner;
    for (Trail trail = {0}; base && !comes_round(&trail, ty_decl(base));) {
        if (ty_decl(base) == owner) return base;
        base = ty_superclass(t->cx, base, t->in);
        if (!ty_known(base)) return NULL;
    }
    return NULL;
}

const Ty *dcl_number_in(DclTypeCx *t, const AstType *x, bool *known) {
    *known = true;
    if (x->kind != TYPE_NAMED || x->as.named.base || !x->as.named.name.name.len) return NULL;
    const StrView text = x->as.named.name.name;
    const uint32_t minus = text.ptr[0] == '-';
    if (minus == text.len || text.ptr[minus] < '0' || text.ptr[minus] > '9') return NULL;
    const Ty *number = ty_number(t->cx, text);
    if (number) return number;
    *known = false;
    return no_type(t, "a number as generic argument");
}

static const Ty *one_argument(DclTypeCx *t, const AstType *x, const GenParam *p) {
    bool known;
    const Ty *number = dcl_number_in(t, x, &known);
    if (number && !p->is_value) return no_type(t, "a number for a parameter that is a type");
    if (number || !known) return number;
    if (x->kind == TYPE_NAMED && !x->as.named.base && sv_eq_cstr(x->as.named.name.name, "_")) {
        if (t->left_out) *t->left_out = true;
        return no_type(t, "a generic argument is left out");
    }
    const Ty *arg = p->is_pack ? element_type(t, x) : dcl_type_in(t, x);
    /* A parameter that is a value itself can stand here; written_check.c refuses one that is a type. */
    if (p->is_value && ty_known(arg) && arg->kind != TY_PARAM) return no_type(t, "a type for a parameter that is a value");
    return arg;
}

/* Written arguments for the parameters [first, first + count) of `sig`; a pack takes what the others leave. */
static bool written_arguments(DclTypeCx *t, const GenSig *sig, uint32_t first, uint32_t count, AstType *const *args,
                              uint32_t arg_count, TyVec *out) {
    uint32_t packs = 0;
    for (uint32_t i = 0; i < count; i++) packs += sig->params[first + i].is_pack;
    if (packs > 1 || (packs == 0 && arg_count != count) || arg_count + packs < count) return false;
    uint32_t at = 0;
    for (uint32_t i = 0; i < count; i++) {
        const GenParam *p = &sig->params[first + i];
        TyVec elems = {0};
        const uint32_t take = p->is_pack ? arg_count - (count - 1) : 1;
        for (uint32_t k = 0; k < take; k++) {
            const Ty *arg = one_argument(t, args[at++], p);
            if (!ty_known(arg)) return false;
            *ONE_PUSH(t->cx->scratch, &elems) = arg;
        }
        *ONE_PUSH(t->cx->scratch, out) = p->is_pack ? ty_pack(t->cx, elems.items, elems.count) : elems.items[0];
    }
    return true;
}

/* All arguments of `d`, those of the types around it first. `base` is what the name was looked up in, or NULL. */
static bool arguments_for(DclTypeCx *t, const Dcl *d, const Ty *base, const AstType *named, TyVec *out,
                          const GenSig **sig_out) {
    const GenSig *sig;
    if (!sig_for(t, d, &sig)) return dcl_unknown(t->cx, t->asked ? t->asked : t->scope, "a generic signature is not known");
    *sig_out = sig;
    if (!sig) return named->as.named.generic_arg_count == 0;
    AstGenericClause own;
    AstWhereClause where;
    const bool from_image = dcl_from_image(d) && d->image_id;
    const GenSig *outer_sig = NULL;
    if (from_image && d->parent && d->parent->kind != DCL_MODULE && !sig_for(t, d->parent, &outer_sig)) return false;
    const bool has_own = from_image ? sig->param_count > (outer_sig ? outer_sig->param_count : 0)
                                    : dcl_own_generics(d, &own, &where) && own.param_count > 0;
    const uint32_t first = has_own ? first_of_depth(sig, sig->depth_count - 1) : sig->param_count;
    const Dcl *owner = dcl_nominal(t->cx, d);
    if (first && owner && owner->kind == DCL_PROTOCOL) {
        *ONE_PUSH(t->cx->scratch, out) = base ? base : ty_param(t->cx, 0, 0, false);
    } else if (first && base && owner) {
        const Ty *as = as_owner(t, base, owner);
        if (!as || as->kind != TY_NOMINAL || as->as.nominal.arg_count != first) return false;
        for (uint32_t i = 0; i < first; i++) *ONE_PUSH(t->cx->scratch, out) = as->as.nominal.args[i];
    } else {
        if (first && owner && !inside(t, owner)) return false;
        for (uint32_t i = 0; i < first; i++) *ONE_PUSH(t->cx->scratch, out) = dcl_own_argument(t->cx, sig, i);
    }
    if (!has_own) return named->as.named.generic_arg_count == 0;
    const uint32_t count = sig->param_count - first;
    if (named->as.named.generic_arg_count || (count == 1 && sig->params[first].is_pack && !inside(t, d))) {
        return written_arguments(t, sig, first, count, named->as.named.generic_args, named->as.named.generic_arg_count, out);
    }
    if (!inside(t, d)) {
        if (t->left_out) *t->left_out = true;
        return t->left_out ? false : dcl_unknown(t->cx, t->asked ? t->asked : t->scope, "generic arguments are left out");
    }
    for (uint32_t i = 0; i < count; i++) *ONE_PUSH(t->cx->scratch, out) = dcl_own_argument(t->cx, sig, first + i);
    return true;
}

const Ty *const *dcl_specialization_args(DclTypeCx *t, const Dcl *d, const AstType *named) {
    const Ty *base = NULL;
    if (named->as.named.base && d->parent && d->parent->kind != DCL_MODULE) {
        base = dcl_type_in(t, named->as.named.base);
        if (!ty_known(base)) return NULL;
    }
    TyVec args = {0};
    const GenSig *sig;
    if (!arguments_for(t, d, base, named, &args, &sig) || !sig || sig->param_count != args.count) return NULL;
    return args.items;
}

static const Ty *subst_member(DclTypeCx *t, const Dcl *alias, const Ty *const *args, uint32_t count) {
    const Ty *type = dcl_type(t->cx, alias);
    const GenSig *sig;
    if (!ty_known(type) || !sig_for(t, alias, &sig)) return no_type(t, "the type behind an alias is not known");
    if (t->as_written && *t->as_written == TY_YES) *t->as_written = dcl_as_written(t->cx, alias);
    if (!sig || !ty_is_dependent(type)) return type;
    if (sig->param_count != count) return no_type(t, "an alias with other generic parameters");
    const Ty *simple = t->build ? dcl_put_stated(t->cx, type, sig, args) : dcl_put_args(t->cx, type, sig, args);
    if (simple) return simple;
    const GenSig *in = t->build ? ty_sig(t->cx, t->build->depths.items, t->build->depths.count,
                                         t->build->params.items, t->build->reqs.items, t->build->reqs.count)
                                : t->in;
    if (!in) in = t->in;
    const Substs *subs = ty_substs(t->cx, sig, args, in);
    const Ty *answer = subs ? ty_subst(t->cx, type, subs, in) : NULL;
    return ty_known(answer) ? answer : no_type(t, "the arguments of an alias cannot be put in");
}

/* ---- Existentials ---- */

typedef struct Existential {
    DclVec protocols;
    ONE_VEC(GenReq) reqs;
    const Ty *superclass;
    bool any_object;
    uint32_t inverses, loose;       /* loose: how many parts say `~Copyable` or `~Escapable`, also through an alias */
} Existential;

static bool primary_names(OneCx *cx, const Dcl *proto, const StrView **names, uint32_t *count) {
    if (dcl_from_image(proto) && DCL_OPS(proto)->primary) {
        const DclImageOps *ops = DCL_OPS(proto);
        return ops->primary(cx, DCL_OPS_CTX(proto), proto, names, count);
    }
    const AstGenericClause *g = &proto->ast->as.type_decl.generics;
    StrView *list = ONE_NEW_N(cx->scratch, StrView, g->param_count);
    for (uint32_t i = 0; i < g->param_count; i++) list[i] = g->params[i].name.name;
    *names = list;
    *count = g->param_count;
    return true;
}

bool dcl_primary(OneCx *cx, const Dcl *proto, DclList *out) {
    const StrView *names;
    uint32_t count;
    if (!primary_names(cx, proto, &names, &count)) return false;
    const Dcl **list = ONE_NEW_N(cx->scratch, const Dcl *, count + 1u);
    for (uint32_t i = 0; i < count; i++) {
        bool known;
        list[i] = dcl_assoc_named(cx, proto, names[i], &known);
        if (!list[i]) return false;
    }
    *out = (DclList){list, count};
    return true;
}

static bool primary_req(OneCx *cx, const Dcl *proto, StrView name, const Ty *subject, const Ty *type, GenReq *out) {
    bool known;
    const Dcl *assoc = dcl_assoc_named(cx, proto, name, &known);
    if (!assoc || !ty_known(type)) return false;
    *out = (GenReq){.kind = GEN_SAME_TYPE, .subject = ty_assoc(cx, subject, assoc, NULL), .type = type};
    return true;
}

static bool only_name_in(OneCx *cx, const Dcl *d, const Dcl *type) {
    DclList members = {0};
    if (!dcl_lookup(cx, type, d->name, &members)) return false;
    for (uint32_t i = 0; i < members.count; i++) {
        const Dcl *m = members.items[i];
        const bool hides = m->kind == DCL_VAR && d->kind == DCL_VAR && dcl_nominal(cx, m) != dcl_nominal(cx, d);
        if (m != d && !hides) return false;
    }
    return true;
}

static bool only_name_in_family(OneCx *cx, const Dcl *d, const Dcl *proto) {
    DclList family = {0};
    bool class_bound = false;
    if (!dcl_proto_family(cx, proto, &family, &class_bound)) return false;
    for (uint32_t i = 0; i < family.count; i++)
        if (!only_name_in(cx, d, family.items[i])) return false;
    return true;
}

bool dcl_only_name(OneCx *cx, const Dcl *d, const Dcl *type) {
    if (!type) {
        DclVec all = {0};
        const DclFile *file = dcl_is_local(d) ? NULL : dcl_file_of(cx, cx->file);
        return file && dcl_lookup_top(cx, file, d->name, false, &all) && all.count == 1;
    }
    if (type->kind == DCL_PROTOCOL) return only_name_in_family(cx, d, type);
    for (const Dcl *t = type; t; ) {
        const DclConf *const *confs = NULL;
        const Ty *super = NULL;
        uint32_t count = 0;
        if (!only_name_in(cx, d, t) || !dcl_conformances(cx, t, &confs, &count)) return false;
        for (uint32_t i = 0; i < count; i++)
            if (!only_name_in_family(cx, d, confs[i]->proto)) return false;
        if (t->kind == DCL_CLASS && !dcl_superclass(cx, t, &super)) return false;
        t = super ? ty_decl(super) : NULL;
    }
    return true;
}

bool dcl_primary_req(OneCx *cx, const Dcl *proto, uint32_t index, const Ty *type, GenReq *out) {
    const StrView *names;
    uint32_t count;
    return primary_names(cx, proto, &names, &count) && index < count &&
           primary_req(cx, proto, names[index], ty_param(cx, 0, 0, false), type, out);
}

/* `P<A, B>`: `subject` has these associated types. */
static bool primary_requirements(DclTypeCx *t, const Dcl *proto, const Ty *subject, const AstType *named, void *into,
                                 void (*put)(OneCx *cx, void *into, GenReq q)) {
    const uint32_t args = named->as.named.generic_arg_count;
    if (!args) return true;
    const StrView *names;
    uint32_t count;
    if (!primary_names(t->cx, proto, &names, &count) || args != count) return false;
    for (uint32_t i = 0; i < args; i++) {
        GenReq req;
        if (!primary_req(t->cx, proto, names[i], subject, element_type(t, named->as.named.generic_args[i]), &req)) return false;
        put(t->cx, into, req);
    }
    return true;
}

static void put_exist_req(OneCx *cx, void *into, GenReq q) {
    *ONE_PUSH(cx->scratch, &((Existential *)into)->reqs) = q;
}

static bool merge_type(DclTypeCx *t, Existential *e, const Ty *type) {
    if (!ty_known(type)) return false;
    if (type->kind == TY_EXIST) {
        for (uint32_t i = 0; i < type->as.exist.proto_count; i++) add_once(t->cx->scratch, &e->protocols, type->as.exist.protos[i]);
        for (uint32_t i = 0; i < type->as.exist.req_count; i++) *ONE_PUSH(t->cx->scratch, &e->reqs) = type->as.exist.reqs[i];
        e->any_object |= type->as.exist.any_object;
        e->inverses |= type->as.exist.inverses;
        e->loose += type->as.exist.inverses != 0;
        if (!type->as.exist.superclass) return true;
        type = type->as.exist.superclass;
    }
    const Dcl *d = ty_decl(type);
    if (!d || d->kind != DCL_CLASS || (e->superclass && e->superclass != type)) return false;
    e->superclass = type;
    return true;
}

/* `~Copyable` or `~Escapable`; 0 for anything else. */
static uint32_t inverse_of(const AstType *x) {
    x = dcl_plain_type(x);
    const AstType *inner = x && x->kind == TYPE_SUPPRESSED ? dcl_plain_type(x->as.unary.inner) : NULL;
    if (!inner || inner->kind != TYPE_NAMED) return 0;
    const StrView name = inner->as.named.name.name;
    return sv_eq_cstr(name, "Copyable") ? TY_NOT_COPYABLE : sv_eq_cstr(name, "Escapable") ? TY_NOT_ESCAPABLE : 0;
}

/* `any P<Int> & Q` where Q repeats an associated type of P is another type than `any Q<Int>`. Ours is the same for both. */
static bool keeps_subjects(OneCx *cx, const Ty *part, const Ty *whole) {
    if (!ty_is(part, TY_EXIST) || !ty_is(whole, TY_EXIST)) return true;
    for (uint32_t i = 0; i < part->as.exist.req_count; i++) {
        const GenReq *r = &part->as.exist.reqs[i];
        if (ty_exist_subject(cx, part, r) != ty_exist_subject(cx, whole, r)) return false;
    }
    return true;
}

static const Ty *composition(DclTypeCx *t, const AstType *x) {
    Existential e = {0};
    const uint32_t count = x->as.comp.type_count;
    const Ty **parts = ONE_NEW_N(t->cx->scratch, const Ty *, count);
    for (uint32_t i = 0; i < count; i++) {
        parts[i] = dcl_type_in(t, x->as.comp.types[i]);
        if (!merge_type(t, &e, parts[i])) return no_type(t, "a part of a composition is not known");
    }
    if (e.loose) return e.loose == count ? ty_exist_inverse(t->cx, e.inverses) : no_type(t, "a protocol whose value need not be copyable");
    if (e.superclass && !e.protocols.count && !e.any_object) return e.superclass;
    const Ty *whole = ty_exist(t->cx, e.protocols.items, e.protocols.count, e.superclass, e.any_object, e.reqs.items, e.reqs.count);
    for (uint32_t i = 0; i < count && e.reqs.count; i++)
        if (!keeps_subjects(t->cx, parts[i], whole))
            return no_type(t, "a protocol with arguments next to one that repeats its associated types");
    return whole;
}

/* ---- Names in types ---- */

static const Ty *builtin_type(DclTypeCx *t, StrView name) {
    if (sv_eq_cstr(name, "AnyObject")) return ty_exist(t->cx, NULL, 0, NULL, true, NULL, 0);
    return ty_builtin(t->cx, arena_copy_bytes(dcl_table(t->cx)->arena, name.ptr, name.len));
}

/* A parameter can have this name too, and hides that of the type: `func observe<Self>(_: (Self) -> Void)`. */
static const Ty *self_here(DclTypeCx *t) {
    for (const Dcl *d = t->scope; d; d = d->parent) {
        const Dcl *type = type_here(d);
        Hit hit = {0};
        if ((d->kind == DCL_FUNC || d->kind == DCL_INIT || d->kind == DCL_SUBSCRIPT) && generic_param(t->cx, d, sv_from_cstr("Self"), &hit))
            return ty_param(t->cx, hit.depth, hit.index, hit.is_pack);
        if (!type || (!dcl_is_type(type) && type->kind != DCL_PROTOCOL)) continue;
        if (type->kind == DCL_PROTOCOL) return ty_param(t->cx, 0, 0, false);
        /* The where clause of an extension speaks of the extended type before the clause is built. */
        const bool being_built = t->build && t->build->owner == d && d->kind == DCL_EXTENSION;
        const Ty *self = dcl_self_type(t->cx, being_built ? type : d);
        if (!ty_known(self) || type->kind != DCL_CLASS) return self;
        return ty_dynamic_self(t->cx, self);
    }
    return no_type(t, "Self outside a type");
}

/* The type around `t->scope` that is `owner` or inherits from it, seen as `owner`: whose arguments a member has that is
 * named without a qualifier. */
static const Ty *around_as(DclTypeCx *t, const Dcl *owner) {
    for (const Dcl *d = t->scope; d; d = d->parent) {
        const Dcl *type = type_here(d);
        if (!type || !dcl_is_type(type)) continue;
        /* The where clause of an extension speaks of the type as it is without the clause. */
        const bool being_built = t->build && t->build->owner == d && d->kind == DCL_EXTENSION;
        if (type == owner) return dcl_self_type(t->cx, being_built ? type : d);
        if (type->kind != DCL_CLASS) continue;
        const Ty *self = dcl_self_type(t->cx, being_built ? type : d);
        DclTypeCx plain = {.cx = t->cx, .in = t->in};
        if (being_built && !dcl_sig(t->cx, type, &plain.in)) continue;
        const Ty *as = ty_known(self) ? as_owner(&plain, self, owner) : NULL;
        if (as) return as;
    }
    return no_type(t, "the type that a member type belongs to is not around it");
}

/* `typealias Table = Dictionary`: the alias is another name for a generic type and takes its arguments. `*base_out`
 * starts as any written base and is updated when an alias qualifies its target (e.g. `typealias P = Outer<Int>.Inner`).
 * NULL: it stands for a type, as also `Box` does inside of Box. */
static const Dcl *renamed_generic(DclTypeCx *t, const Dcl *alias, const Ty **base_out) {
    const Ty *cur_base = base_out ? *base_out : NULL;
    for (Trail trail = {0}; alias->ast && !comes_round(&trail, alias);) {
        const AstType *type = dcl_plain_type(alias->ast->as.alias_decl.aliased_type);
        if (alias->ast->as.alias_decl.generics.param_count || !type || type->kind != TYPE_NAMED || type->as.named.generic_arg_count)
            return NULL;
        const Place alias_place = {alias, dcl_rec(alias)->in, false, alias->loc};
        const Dcl *to = follow_to(t->cx, type, alias_place, NULL, true);
        if (!to) return NULL;
        const Ty *next_base = cur_base;
        if (type->as.named.base) {
            const AstType *base_ast = dcl_plain_type(type->as.named.base);
            const bool is_module = base_ast->kind == TYPE_NAMED && (base_ast->as.named.name.is_module || base_ast->as.named.is_module);
            const Dcl *outer = is_module ? NULL : follow_to(t->cx, base_ast, alias_place, NULL, false);
            if (outer) {
                const GenSig *alias_sig = NULL;
                if (!sig_for(t, alias, &alias_sig)) return NULL;
                DclTypeCx at = {
                    .cx = t->cx,
                    .scope = alias,
                    .asked = t->asked ? t->asked : t->scope,
                    .in = alias_sig,
                    .written = t->written,
                    .as_written = t->as_written,
                };
                next_base = dcl_type_in(&at, base_ast);
                if (!ty_known(next_base)) return NULL;
                if (cur_base && (next_base->flags & (TY_HAS_PARAM | TY_HAS_ASSOC))) {
                    const Dcl *owner = dcl_nominal(t->cx, alias);
                    const GenSig *owner_sig = NULL;
                    const Ty *as = owner ? as_owner(t, cur_base, owner) : NULL;
                    if (as && as->kind == TY_NOMINAL && dcl_sig(t->cx, owner, &owner_sig) && owner_sig &&
                        as->as.nominal.arg_count == owner_sig->param_count) {
                        const Substs *subs = ty_substs(t->cx, owner_sig, as->as.nominal.args, t->in);
                        if (!subs) return NULL;
                        next_base = ty_subst(t->cx, next_base, subs, t->in);
                        if (!ty_known(next_base)) return NULL;
                    }
                }
            } else {
                next_base = NULL;
            }
        }
        if (to->kind == DCL_TYPEALIAS) {
            if (to->ast && to->ast->as.alias_decl.generics.param_count) {
                if (base_out) *base_out = next_base;
                return to;
            }
            if (!to->ast) {
                const GenSig *sig = NULL, *outer = NULL;
                if (sig_for(t, to, &sig) && sig &&
                    (!to->parent || to->parent->kind == DCL_MODULE || sig_for(t, to->parent, &outer)) &&
                    sig->param_count > (outer ? outer->param_count : 0)) {
                    if (base_out) *base_out = next_base;
                    return to;
                }
            }
            cur_base = next_base;
            alias = to;
            continue;
        }
        const GenSig *sig, *outer = NULL;
        if (!dcl_is_type(to) || !sig_for(t, to, &sig) || !sig || inside(&(DclTypeCx){.scope = alias}, to)) return NULL;
        if (to->parent && to->parent->kind != DCL_MODULE && !sig_for(t, to->parent, &outer)) return NULL;
        if (sig->param_count <= (outer ? outer->param_count : 0)) return NULL;
        if (base_out) *base_out = next_base;
        return to;
    }
    return NULL;
}

/* A specialized metatype can see a different associated type when the
 * extension that supplies a written alias does not apply to its arguments.
 * Inspect actual conformances of the specialization, independent of which
 * implicit aliases have already been added to the nominal's name table. */
static const Ty *other_witness(DclTypeCx *t, const Ty *base, StrView name) {
    const DclConf *const *all;
    uint32_t count;
    const Ty *found = NULL;
    DclList aliases;
    if (!dcl_lookup(t->cx, ty_decl(base), name, &aliases)) return no_type(t, "the aliases of a member type are not known");
    for (uint32_t i = 0; i < aliases.count; i++) {
        const Dcl *d = aliases.items[i];
        if (d->kind != DCL_TYPEALIAS || !d->ast || !dcl_visible(d, file_of(t))) continue;
        const GenSig *sig;
        if (!dcl_sig(t->cx, d, &sig) || !sig || sig->param_count != base->as.nominal.arg_count) continue;
        const DlPut put = dl_put_into(t->cx, sig, base->as.nominal.args, t->in);
        const TyAnswer applies = dl_meets_all(&put, sig);
        if (applies == TY_NO) continue;
        if (applies != TY_YES || found) return no_type(t, "the matching typealias is not determined");
        found = subst_member(t, d, base->as.nominal.args, base->as.nominal.arg_count);
    }
    if (found) return found;
    if (!dcl_conformances(t->cx, ty_decl(base), &all, &count)) return no_type(t, "the conformances of a member type are not known");
    for (uint32_t i = 0; i < count; i++) {
        const DclConf *c = all[i];
        if (c->unavailable || c->where->file > t->cx->file) continue;
        bool known = true;
        const Dcl *a = dcl_assoc_named(t->cx, c->proto, name, &known);
        if (!known) return no_type(t, "the protocol declaring a member type is not known");
        if (!a || a->parent != c->proto) continue;
        const Conf *conformance;
        TyAnswer holds = ty_conforms(t->cx, base, c->proto, t->in, &conformance);
        if (holds == TY_NO) continue;
        if (holds != TY_YES) return no_type(t, "the condition of an associated type is not known");
        const Ty *witness = witness_member(t, base, a);
        if (!ty_known(witness)) return witness;
        if (found && found != witness) return no_type(t, "more than one associated type applies");
        found = witness;
    }
    return found;
}

/* `base`: the type before the dot, or NULL for a plain name. */
static const Ty *type_of_hit(DclTypeCx *t, const Hit *hit, const Ty *base, const AstType *named) {
    OneCx *cx = t->cx;
    if (hit->param) return ty_param(cx, hit->depth, hit->index, hit->is_pack);
    const Dcl *d = hit->d;
    if (!base) base = hit->bound;
    if (d->kind == DCL_PROTOCOL) {
        Existential e = {0};
        if (!primary_requirements(t, d, ty_param(cx, 0, 0, false), named, &e, put_exist_req)) {
            return no_type(t, "the arguments of a protocol are not known");
        }
        return ty_exist(cx, &d, 1, NULL, (d->flags & DCL_F_CLASS_BOUND) != 0, e.reqs.items, e.reqs.count);
    }
    if (!base && hit->through && hit->through->kind != DCL_PROTOCOL && d->kind != DCL_ASSOC) {
        base = around_as(t, hit->through);
        if (!ty_known(base)) return base;
    }
    if (d->kind == DCL_ASSOC || (hit->through && hit->through->kind == DCL_PROTOCOL && !base)) {
        if (!base) {
            base = hit->witness_of ? around_as(t, hit->witness_of) : self_here(t);
            if (ty_is(base, TY_SELF)) base = base->as.inner;
        }
        if (!ty_known(base)) return base;
    }
    if (d->kind == DCL_ASSOC) {
        if (base->kind == TY_PARAM || base->kind == TY_ASSOC) return ty_assoc(cx, base, d, t->build || t->as_written ? NULL : t->in);
        return witness_member(t, base, d);
    }
    TyVec args = {0};
    const GenSig *sig = NULL;
    const Ty *alias_base = base;
    const Dcl *renamed = d->kind == DCL_TYPEALIAS ? renamed_generic(t, d, &alias_base) : NULL;
    if (renamed) d = renamed, base = alias_base;
    if (d->kind == DCL_TYPEALIAS && d->ast && d->ast->as.alias_decl.aliased_type &&
        !d->ast->as.alias_decl.generics.param_count && t->build && t->build->owner &&
        t->build->owner->kind == DCL_PROTOCOL && d->parent == t->build->owner) {
        if (t->alias_depth >= 16) return no_type(t, "the type behind an alias is not known");
        DclTypeCx sub = *t;
        sub.scope = d;
        sub.asked = d;
        sub.alias_depth++;
        return dcl_type_in(&sub, d->ast->as.alias_decl.aliased_type);
    }
    if (!arguments_for(t, d, base, named, &args, &sig)) return no_type(t, "generic arguments cannot be told");
    if (d->kind != DCL_TYPEALIAS) return ty_nominal(cx, d, args.items, args.count);
    if (sig && d->parent && d->parent->kind == DCL_EXTENSION && !d->image &&
        ty_is(base, TY_NOMINAL) && dcl_rec(d->parent)->body->nominal == ty_decl(base) &&
        d->parent->ast && d->parent->ast->as.type_decl.where_clause.req_count && sig->param_count == args.count) {
        if (t->written) {
            const DlPut put = dl_put_into(cx, sig, args.items, t->in);
            const TyAnswer applies = dl_meets_all(&put, sig);
            if (applies == TY_CANNOT_TELL) return no_type(t, "the conditions of the typealias are not known");
            if (applies == TY_NO) {
                const Ty *other = named->as.named.generic_arg_count ? NULL : other_witness(t, base, d->name);
                if (other) return other;
                if (!(t->left_out && *t->left_out) && named->loc.line && t->scope && !t->scope->image &&
                    (t->scope->kind == DCL_MODULE || t->scope->file == cx->file))
                    (void)one_refuse(cx, ONE_DECLS, ONE_WHY_SOURCE, ONE_CAP_BASE, named->loc,
                                     "the arguments do not meet the conditions of typealias '%.*s'", (int)d->name.len, d->name.ptr);
                return no_type(t, "the arguments do not meet the conditions of the typealias");
            }
        } else if (d->ast && t->scope && !t->scope->image && named->loc.line) {
            DclTable *table = dcl_table(cx);
            *ONE_PUSH(table->arena, &table->alias_uses) = (DclAliasUse){d, t->scope, base, named->loc};
        }
    }
    if (!dcl_infer_alias(t, sig, args.items, args.count)) return no_type(t, "what an alias asks of its arguments is not known");
    return subst_member(t, d, args.items, args.count);
}

static const Ty *note_rival(DclTypeCx *t, const Hit *hit, const Ty *type, SrcLoc loc) {
    if (!hit->rival || !ty_known(type)) return type;
    if (hit->d && hit->d->kind == DCL_PROTOCOL &&
        (hit->rival->kind == DCL_ASSOC || is_added_alias(hit->rival))) return type;
    DclTable *table = dcl_table(t->cx);
    for (uint32_t i = 0; i < table->rivals.count; i++) {
        const DclRival *r = &table->rivals.items[i];
        if (r->type == type && r->rival == hit->rival && r->in == hit->rival_in) return type;
    }
    *ONE_PUSH(table->arena, &table->rivals) = (DclRival){type, hit->rival, hit->rival_in, loc};
    return type;
}

/* All that `type` inherits members from is known, and code at `from` sees no such name there, or if `types`, no type of that
 * name. *hidden: one that it does not see. */
static bool all_known(OneCx *cx, const Dcl *type, StrView name, bool types, Place from, const Dcl **hidden) {
    DclVec protocols = {0};
    if (type->kind == DCL_PROTOCOL) *ONE_PUSH(cx->scratch, &protocols) = type;
    bool raw = false;                               /* then it is RawRepresentable, which nobody writes */
    if (type->kind == DCL_ENUM && !dcl_has_raw_type(cx, type, &raw)) return false;
    if (raw) {
        const Dcl *by_raw = dcl_known(cx, DCL_K_RAW_REPRESENTABLE);
        if (!by_raw) return false;
        *ONE_PUSH(cx->scratch, &protocols) = by_raw;
    }
    for (const Dcl *c = type; c && type->kind != DCL_PROTOCOL;) {
        DclList found;
        const DclVec *stated;
        const Ty *superclass;
        if (!lookup_all(cx, c, name, &found)) return false;
        for (uint32_t i = 0; i < found.count; i++) {
            if (types && !names_type(found.items[i])) continue;
            if (sees(found.items[i], from.scope, from.file)) return false;    /* it is there: something else is wrong */
            *hidden = found.items[i];
        }
        stated = dcl_stated_protocols(cx, c);
        if (dcl_body_of(cx, c)->stated_by != dcl_body_of(cx, c)->extensions.count + 1) return false;
        for (uint32_t i = 0; i < stated->count; i++) add_once(cx->scratch, &protocols, stated->items[i]);
        if (!dcl_heritage(cx, c, &stated, &superclass)) return false;
        c = superclass ? ty_decl(superclass) : NULL;
        if (superclass && !c) return false;
        if (c == type) return false;
    }
    DclVec all = {0};
    if (!dcl_protocol_closure(cx, &protocols, &all)) return false;
    for (uint32_t i = 0; i < all.count; i++) {
        DclList found;
        if (!lookup_all(cx, all.items[i], name, &found)) return false;
        for (uint32_t k = 0; k < found.count; k++)
            if (!types || names_type(found.items[k])) return false;
    }
    return true;
}

DclNameFault dcl_name_fault(OneCx *cx, const AstType *type, const Dcl *scope, const DclFile *file, bool heritage, const Dcl **about) {
    const StrView name = type->as.named.name.name;
    const Place at = {scope, file, heritage, type->loc};
    const DclMod *mod;
    Hit hit;
    *about = NULL;
    if (type->as.named.base) {
        const AstType *base = dcl_plain_type(type->as.named.base);
        const bool is_module = base->kind == TYPE_NAMED && (base->as.named.name.is_module || base->as.named.is_module);
        const Dcl *outer = !is_module && base->kind == TYPE_NAMED ? follow(cx, base, at) : NULL;
        if (!outer && base->kind == TYPE_NAMED && !base->as.named.base && names_module(cx, base->as.named.name.name, &mod) && mod) {
            DclVec found = {0};
            if (!names_of_module(cx, mod, file, name, WANT_TYPES, &found) || found.count) return DCL_NAME_UNSURE;
            *about = dcl_module(cx, base->as.named.name.name);
            return *about ? DCL_NAME_NOT_IN_MODULE : DCL_NAME_UNSURE;
        }
        if (!outer || (!dcl_is_type(outer) && outer->kind != DCL_PROTOCOL)) return DCL_NAME_UNSURE;
        if (type_member(cx, outer, name, at, &hit)) {
            *about = hit.param ? NULL : hit.d;
            return DCL_NAME_FOUND;
        }
        const Dcl *hidden = NULL;
        if (!all_known(cx, outer, name, true, at, &hidden)) return DCL_NAME_UNSURE;
        *about = hidden ? hidden : outer;
        return hidden ? DCL_NAME_HIDDEN : DCL_NAME_NO_MEMBER;
    }
    if (sv_eq_cstr(name, "_") || sv_eq_cstr(name, "Self")) return DCL_NAME_UNSURE;
    if (find_type(cx, at, name, &hit)) {
        *about = hit.param ? NULL : hit.d;
        return DCL_NAME_FOUND;
    }
    if (!file || names_module(cx, name, &mod)) return DCL_NAME_UNSURE;
    for (uint32_t i = 0; i < file->imports.count; i++)
        if (!file->imports.items[i].mod) return DCL_NAME_UNSURE;
    const Dcl *hidden = NULL;
    for (const Dcl *d = scope; d; d = d->parent) {
        const Dcl *t = d->kind == DCL_EXTENSION ? dcl_rec(d)->body->nominal : d;
        bool unclear = false;
        if (d->kind == DCL_EXTENSION && !t) return DCL_NAME_UNSURE;
        if (has_locals(d) && (local_type(cx, d, name, at.loc, file, &hit, &unclear) || unclear)) return DCL_NAME_UNSURE;
        if ((dcl_is_type(t) || t->kind == DCL_PROTOCOL) && !(heritage && d == scope) && !all_known(cx, t, name, true, at, &hidden)) return DCL_NAME_UNSURE;
    }
    DclVec found = {0};
    if (!dcl_lookup_top(cx, file, name, true, &found)) return DCL_NAME_UNSURE;
    const DclMod *own = file->mod;
    for (uint32_t i = 0; i < found.count; i++)
        if (dcl_rec(found.items[i])->mod != own) return DCL_NAME_UNSURE;
    if (found.count) return found.count > 1 ? DCL_NAME_AMBIGUOUS : DCL_NAME_UNSURE;
    for (uint32_t i = dcl_names_first(&own->names, name); i && !hidden; i = own->names.entries.items[i - 1].next)
        if (names_type(own->names.entries.items[i - 1].d)) hidden = own->names.entries.items[i - 1].d;
    *about = hidden;
    return hidden ? DCL_NAME_HIDDEN : DCL_NAME_NOWHERE;
}

bool dcl_nowhere(OneCx *cx, StrView name, const Dcl *scope, const DclFile *file) {
    const DclMod *mod;
    const Dcl *hidden = NULL;
    DclVec found = {0};
    Hit hit;
    const Place at = {scope, file, false, one_no_loc()};
    if (!file || !name.len || find_type(cx, at, name, &hit) || names_module(cx, name, &mod)) return false;
    for (uint32_t i = 0; i < file->imports.count; i++)
        if (!file->imports.items[i].mod) return false;
    for (const Dcl *d = scope; d; d = d->parent) {
        const Dcl *t = d->kind == DCL_EXTENSION ? dcl_rec(d)->body->nominal : d;
        if (!t || ((dcl_is_type(t) || t->kind == DCL_PROTOCOL) && !all_known(cx, t, name, false, at, &hidden))) return false;
    }
    if (!dcl_lookup_top(cx, file, name, false, &found) || found.count || hidden) return false;
    return !dcl_names_first(&file->mod->names, name);
}

static const Ty *type_of_rival(OneCx *cx, const DclRival *r) {
    const Conf *conf;
    const GenSig *sig;
    if (r->rival->kind != DCL_ASSOC) return dcl_type(cx, r->rival);
    if (!dcl_sig(cx, r->in, &sig)) return NULL;
    const Ty *self = dcl_type(cx, r->in);
    if (ty_is(self, TY_SELF)) self = self->as.inner;
    if (!ty_known(self) || ty_conforms(cx, self, r->rival->parent, sig, &conf) != TY_YES) return NULL;
    return ty_witness_type(cx, conf, r->rival, sig);
}

/* In a declaration, a previously inferred alias is a competing member type.
 * Look after checking conformances so the result is independent of when a
 * signature was first requested. Expressions can select by specialization. */
static bool check_alias_use(OneCx *cx, DclAliasUse use) {
    const Dcl *owner = dcl_rec(use.alias->parent)->body->nominal;
    const uint32_t file = use.scope->file;
    const DclConf *const *all;
    uint32_t count;
    if (!dcl_conformances(cx, owner, &all, &count))
        return one_refuse(cx, ONE_DECLS, ONE_WHY_UNKNOWN, ONE_CAP_BASE, use.loc, "the conformances of a type with a conditional alias are not known");
    for (uint32_t i = 0; i < count; ++i) {
        const DclConf *c = all[i];
        const Dcl *at = c->where;
        if (c->unavailable || at == use.alias->parent || at->file > file ||
            (at->file == file && at->loc.offset >= use.loc.offset)) continue;
        bool known;
        const Dcl *assoc = dcl_assoc_named(cx, c->proto, use.alias->name, &known);
        if (!known || !assoc || assoc->parent != c->proto) continue;
        DclWitness witness;
        if (dcl_witness(cx, c, assoc, &witness) && witness.decl && is_added_alias(witness.decl) &&
            witness.decl->parent == at && dcl_visible(witness.decl, dcl_file_of(cx, file)))
            return one_refuse(cx, ONE_DECLS, ONE_WHY_SOURCE, ONE_CAP_BASE, use.loc,
                              "ambiguous type name '%.*s' in '%.*s' [ambiguous_member_type]",
                              (int)use.alias->name.len, use.alias->name.ptr, (int)owner->name.len, owner->name.ptr);
    }
    const GenSig *sig, *in;
    if (!dcl_sig(cx, use.alias->parent, &sig) || !sig || !dcl_sig(cx, use.scope, &in) ||
        sig->param_count != use.base->as.nominal.arg_count)
        return one_refuse(cx, ONE_DECLS, ONE_WHY_UNKNOWN, ONE_CAP_BASE, use.loc, "the requirements of a typealias are not known");
    const DlPut put = dl_put_into(cx, sig, use.base->as.nominal.args, in);
    for (uint32_t i = 0; i < sig->req_count; i++) {
        const GenReq *req = &sig->reqs[i];
        const TyAnswer applies = dl_meets(&put, req);
        if (applies == TY_YES) continue;
        if (applies == TY_CANNOT_TELL)
            return one_refuse(cx, ONE_DECLS, ONE_WHY_UNKNOWN, ONE_CAP_BASE, use.loc, "whether the conditions of a typealias hold is not known");
        return one_refuse(cx, ONE_DECLS, ONE_WHY_SOURCE, ONE_CAP_BASE, use.loc,
                          "the arguments do not meet the conditions of typealias '%.*s'%s",
                          (int)use.alias->name.len, use.alias->name.ptr, req->kind == GEN_SAME_TYPE ? " [types_not_equal]" : "");
    }
    return true;
}

bool dcl_names_hold(OneCx *cx) {
    const DclTable *t = dcl_table(cx);
    bool hold = true;
    for (uint32_t i = 0; i < t->alias_uses.count; i++) {
        const DclAliasUse use = t->alias_uses.items[i];
        if (use.scope->file == cx->file && !check_alias_use(cx, use)) hold = false;
    }
    for (uint32_t i = 0; i < t->rivals.count; i++) {
        const DclRival r = t->rivals.items[i];
        if (r.in && r.in->file != cx->file) continue;
        if (type_of_rival(cx, &r) == r.type) continue;
        hold = one_refuse(cx, ONE_DECLS, ONE_WHY_UNKNOWN, ONE_CAP_BASE, r.loc,
                          "which type a name means: an associated type of that name stands for another");
    }
    return hold;
}

/* The memberwise init that expansion writes says it so for a property without annotation. */
static const Ty *type_of_property(DclTypeCx *t, StrView name) {
    const Dcl *around = t->scope ? dcl_nominal(t->cx, t->scope) : NULL;
    DclList members;
    if (!around || !dcl_members(t->cx, around, &members)) return no_type(t, "the type around a property is not known");
    for (uint32_t i = 0; i < members.count; i++) {
        const Dcl *d = members.items[i];
        if (d->kind != DCL_VAR || (d->flags & DCL_F_STATIC) || !sv_eq(d->name, name)) continue;
        const Ty *type = dcl_type(t->cx, d);
        return ty_known(type) ? type : no_type(t, "the type of a property without annotation is not known");
    }
    return no_type(t, "the property whose type is meant is missing");
}

/* `P.N`: an alias in a protocol can be named through it as long as it does not depend on who conforms.
 * An unbound alias to a generic type may also be specialized here. */
static const Ty *alias_of_protocol(DclTypeCx *t, const Ty *base, StrView name, Place from, const AstType *named) {
    /* A class bound contributes no competing member types. A named superclass can. */
    if (base->as.exist.superclass || !base->as.exist.proto_count) return NULL;
    const Dcl *found = NULL;
    for (uint32_t i = 0; i < base->as.exist.proto_count; i++) {
        Hit hit;
        if (!type_member(t->cx, base->as.exist.protos[i], name, from, &hit) || hit.d->kind != DCL_TYPEALIAS) continue;
        if (found && found != hit.d) return NULL;
        found = hit.d;
    }
    if (!found) return NULL;
    if (named->as.named.generic_arg_count) {
        const Ty *alias_base = NULL;
        const Dcl *target = renamed_generic(t, found, &alias_base);
        if (!target || (alias_base && (alias_base->flags & (TY_HAS_PARAM | TY_HAS_ASSOC)))) return NULL;
        const Hit resolved = {.d = target};
        return type_of_hit(t, &resolved, alias_base, named);
    }
    const Ty *is = dcl_type(t->cx, found);
    return !ty_known(is) || is->flags & (TY_HAS_PARAM | TY_HAS_ASSOC) ? NULL : is;
}

/* `G.A` where `G` is a generic nominal written without arguments: a non-dependent typealias in `G` (or an extension of `G`)
 * needs no generic arguments for `G`. */
static const Ty *nondependent_alias(DclTypeCx *t, const Dcl *outer, const Dcl *member, const AstType *named) {
    if (!outer || !member || member->kind != DCL_TYPEALIAS || !dcl_is_type(outer)) return NULL;
    if (named->as.named.generic_arg_count || inside(t, outer) || t->asked == outer) return NULL;
    const GenSig *outer_sig = NULL;
    if (!sig_for(t, outer, &outer_sig) || !outer_sig || !outer_sig->param_count) return NULL;
    if (member->ast && member->ast->kind == DECL_TYPEALIAS && member->ast->as.alias_decl.generics.param_count) return NULL;
    const Ty *is = dcl_type(t->cx, member);
    if (!ty_known(is) || (is->flags & (TY_HAS_PARAM | TY_HAS_ASSOC))) return NULL;
    return is;
}

static const Ty *alias_of_unspecialized(DclTypeCx *t, const AstType *named, Place at) {
    if (!named->as.named.base || named->as.named.generic_arg_count) return NULL;
    const AstType *b = dcl_plain_type(named->as.named.base);
    if (!b || b->kind != TYPE_NAMED || b->as.named.generic_arg_count) return NULL;
    const Dcl *outer = follow(t->cx, b, at);
    if (!outer || !dcl_is_type(outer)) return NULL;
    Hit hit;
    if (!type_member(t->cx, outer, named->as.named.name.name, at, &hit)) return NULL;
    return nondependent_alias(t, outer, hit.d, named);
}

static const Ty *named_type(DclTypeCx *t, const AstType *x) {
    if (x->as.named.of_property) return type_of_property(t, x->as.named.name.name);
    OneCx *cx = t->cx;
    const StrView name = x->as.named.name.name;
    const Place at = {t->scope, file_of(t), t->heritage, x->loc};
    Hit hit;
    if (named_by_image(cx, t->scope, x, &hit)) {
        if (!hit.d) return no_type(t, "a declaration that a type names cannot be read from the image");
        const Ty *base = NULL;
        if (!x->as.named.base) hit.through = NULL;                           /* the parameters around it are meant */
        else if (hit.d->parent && hit.d->parent->kind != DCL_MODULE) {
            /* A forward-declared C type in a header AST can be qualified by the referencing module
             * while the image resolves it directly to a nested type in another module. */
            const AstType *b = dcl_plain_type(x->as.named.base);
            Hit base_hit;
            const DclMod *mod;
            if (b->kind == TYPE_NAMED && !b->as.named.base && !b->as.named.generic_arg_count &&
                !named_by_image(cx, t->scope, b, &base_hit) && names_module(cx, b->as.named.name.name, &mod)) {
                hit.through = NULL;
            } else {
                const Dcl *owner = dcl_nominal(cx, hit.d);
                if (b->kind == TYPE_NAMED && !b->as.named.generic_arg_count) {
                    const Ty *plain = nondependent_alias(t, owner, hit.d, x);
                    if (plain) return plain;
                }
                base = dcl_type_in(t, x->as.named.base);
            }
        }
        if (ty_is(base, TY_SELF)) base = base->as.inner;
        if (base && !ty_known(base)) return base;
        return type_of_hit(t, &hit, base, x);
    }
    if (!x->as.named.base) {
        if (sv_eq_cstr(name, "Self")) return self_here(t);
        if (t->left_out && !x->as.named.generic_arg_count && sv_eq_cstr(name, "_")) {
            *t->left_out = true;
            return ty_unknown(cx);
        }
        if (!printed_param(t, name, &hit) && !find_type(cx, at, name, &hit))
            return no_type(t, one_printf(cx->arena, "the type name %.*s is not found, or is not the only one", (int)name.len, name.ptr));
        return note_rival(t, &hit, type_of_hit(t, &hit, NULL, x), x->loc);
    }
    const AstType *b = dcl_plain_type(x->as.named.base);
    if (b->kind == TYPE_NAMED && !b->as.named.base) {
        const DclMod *mod;
        /* Typed trees can name the compiler types directly. The source walk in written_check.c checks the import. */
        if (dcl_builtin_base(cx, b, at.scope, at.file, at.heritage) != DCL_NOT_BUILTIN) return builtin_type(t, name);
        const bool is_module = b->as.named.name.is_module || b->as.named.is_module;
        if ((is_module || !find_type(cx, at, b->as.named.name.name, &hit)) && names_module(cx, b->as.named.name.name, &mod)) {
            DclVec found = {0};
            if (!names_of_module(cx, mod, at.file, name, WANT_TYPES, &found) || found.count != 1) return no_type(t, one_printf(cx->arena, "a type is not found in the module that is named: %.*s", (int)name.len, name.ptr));
            hit = (Hit){.d = found.items[0]};
            return type_of_hit(t, &hit, NULL, x);
        }
    }
    const Ty *plain = alias_of_unspecialized(t, x, at);
    if (plain) return plain;
    const Ty *base = dcl_type_in(t, x->as.named.base);
    if (ty_is(base, TY_SELF)) base = base->as.inner;
    if (!ty_known(base)) return base;
    if (base->kind == TY_PARAM || base->kind == TY_ASSOC) {
        const Ty *same = same_concrete(t, base);
        if (same && ty_known(same) && same->kind != TY_PARAM && same->kind != TY_ASSOC) base = same;
        else return dependent_member(t, base, name, x);
    }
    const Ty *alias = base->kind == TY_EXIST ? alias_of_protocol(t, base, name, at, x) : NULL;
    if (alias) return alias;
    const Dcl *type = ty_decl(base);
    if (!type || !type_member(cx, type, name, at, &hit)) return no_type(t, one_printf(cx->arena, "a member type is not found: %.*s", (int)name.len, name.ptr));
    return type_of_hit(t, &hit, base, x);
}

/* ---- Function types ---- */

typedef struct FuncWords {
    bool escaping, autoclosure, sendable, isolated_any, concurrent, caller_isolated, known;
    bool isolated, sending;         /* of the parameter that has this type, as is `own` */
    TyOwn own;
    TyRep rep;
    const Ty *actor;
} FuncWords;

static bool is_one_of(StrView name, const char *const *words, size_t count) {
    for (size_t i = 0; i < count; i++) {
        if (sv_eq_cstr(name, words[i])) return true;
    }
    return false;
}

/* "(c, cType: \"void (*)(int)\")": is this the word in front? */
static bool first_word_is(StrView text, const char *word) {
    uint32_t i = 0;
    while (i < text.len && (text.ptr[i] == '(' || text.ptr[i] == ' ')) i++;
    const uint32_t n = (uint32_t)strlen(word), end = i + n;
    return end <= text.len && memcmp(text.ptr + i, word, n) == 0 &&
           (end == text.len || strchr(",) ", text.ptr[end]) != NULL);
}

static void read_words(DclTypeCx *t, AstAttrList attrs, FuncWords *w) {
    static const char *const no_meaning[] = {"@preconcurrency", "@unchecked", "@retroactive", "@_nonEphemeral",
                                             "@_noImplicitCopy", "@_inheritActorContext", "@_implicitSelfCapture",
                                             "@_eagerMove", "@_noEagerMove", "@_const"};
    for (uint32_t i = 0; i < attrs.count; i++) {
        const AstAttr *a = &attrs.items[i];
        if (sv_eq_cstr(a->name, "@escaping")) w->escaping = true;
        else if (sv_eq_cstr(a->name, "@autoclosure")) w->autoclosure = true;
        else if (sv_eq_cstr(a->name, "@Sendable")) w->sendable = true;
        else if (sv_eq_cstr(a->name, "@concurrent")) w->concurrent = true;
        else if (sv_eq_cstr(a->name, "@isolated")) w->isolated_any = true;
        else if (sv_eq_cstr(a->name, "@_addressable")) w->known = false;       /* it goes by its address: no Ty says so yet */
        else if (sv_eq_cstr(a->name, "@convention")) {
            if (first_word_is(a->raw_args, "block")) w->rep = TY_REP_BLOCK;
            else if (first_word_is(a->raw_args, "thin")) w->rep = TY_REP_THIN;
            else if (first_word_is(a->raw_args, "swift")) w->rep = TY_REP_THICK;
            else w->rep = TY_REP_C;
        } else if (!is_one_of(a->name, no_meaning, sizeof no_meaning / sizeof no_meaning[0])) {
            const Ty *actor = dcl_named_attr_type(t->cx, a, t->scope);
            if (!ty_known(actor)) w->known = false;
            w->actor = actor;
        }
    }
}

static void read_specifier(StrView s, FuncWords *w) {
    if (sv_eq_cstr(s, "inout")) w->own = TY_OWN_INOUT;
    else if (sv_eq_cstr(s, "borrowing")) w->own = TY_OWN_BORROWING;
    else if (sv_eq_cstr(s, "__shared")) w->own = TY_OWN_SHARED;
    else if (sv_eq_cstr(s, "consuming") || sv_eq_cstr(s, "__owned")) w->own = TY_OWN_CONSUMING;
    else if (sv_eq_cstr(s, "isolated")) w->isolated = true;
    else if (sv_eq_cstr(s, "sending")) w->sending = true;
    else if (sv_eq_cstr(s, "nonisolated")) w->caller_isolated = true;
}

static void read_specifiers(const AstType *type, FuncWords *w) {
    for (uint32_t i = 0; i < type->as.attributed.specifier_count; i++) read_specifier(type->as.attributed.specifiers[i], w);
}

/* What a function type means without a word for it. */
void dcl_func_defaults(const OneOptions *o, TyFunc *f) {
    if (!o) return;                     /* an interface writes what was so then */
    if (f->iso == TY_ISO_GLOBAL_ACTOR)
        f->sendable |= one_has_6(o, "GlobalActorIsolatedTypesUsability");
    else if (f->iso == TY_ISO_NONE && f->async && one_feature(o, "NonisolatedNonsendingByDefault"))
        f->iso = TY_ISO_CALLER;
}

static const OneOptions *options_at(const DclTypeCx *t) { return t->scope ? dcl_options_of(t->cx, t->scope) : t->cx->options; }

static const Ty *with_words(DclTypeCx *t, const Ty *type, const FuncWords *w) {
    if (!w->known) return no_type(t, "an attribute of a function type is not known");
    if (!ty_is(type, TY_FUNC)) return type;
    TyFunc f = type->as.func;
    if (w->sendable) f.sendable = true;
    if (w->rep != TY_REP_THICK) f.rep = w->rep;
    if (w->actor) {
        f.iso = TY_ISO_GLOBAL_ACTOR;
        f.global_actor = w->actor;
        dcl_func_defaults(options_at(t), &f);
    } else if (w->isolated_any) {
        f.iso = TY_ISO_ERASED;
    } else if (w->caller_isolated && f.async) {
        f.iso = TY_ISO_CALLER;
    } else if (w->concurrent && f.iso == TY_ISO_CALLER) {
        f.iso = TY_ISO_NONE;
    }
    return ty_func(t->cx, &f);
}

static const Ty *func_type(DclTypeCx *t, const AstType *x, FuncWords *w) {
    OneCx *cx = t->cx;
    ONE_VEC(TyParam) params = {0};
    for (uint32_t i = 0; i < x->as.func.param_count; i++) {
        TyParam p;
        const AstType *written = x->as.func.params[i];
        if (!ty_known(dcl_param_type_in(t, written, &p))) return p.type;
        p.variadic = written->is_variadic;
        if (p.variadic) p.type = dcl_escaping(cx, p.type);
        *ONE_PUSH(cx->scratch, &params) = p;
    }
    TyFunc f = {.params = params.items, .param_count = params.count, .async = x->as.func.is_async, .escaping = true};
    const AstType *ret = x->as.func.ret_type;
    if (ret && ast_has_specifier(ret, "sending")) f.sending_result = true;
    f.result = dcl_type_in(t, ret);
    if (!ty_known(f.result)) return f.result;
    if (x->as.func.is_throws) {
        const Dcl *error = dcl_known(cx, DCL_K_ERROR);
        f.thrown = x->as.func.throws_type ? dcl_type_in(t, x->as.func.throws_type)
                   : error                ? ty_exist(cx, &error, 1, NULL, false, NULL, 0)
                                          : ty_unknown(cx);
        if (!ty_known(f.thrown)) return f.thrown;
    }
    if (!w->concurrent) dcl_func_defaults(options_at(t), &f);
    for (uint32_t i = 0; i < params.count; i++) {
        if (params.items[i].isolated) f.iso = TY_ISO_PARAM;
    }
    return with_words(t, ty_func(cx, &f), w);
}

/* A function that goes into memory, an array or a case of an enum, is escaping without being marked. */
const Ty *dcl_escaping(OneCx *cx, const Ty *type) {
    if (!ty_is(type, TY_FUNC) || type->as.func.escaping) return type;
    TyFunc f = type->as.func;
    f.escaping = true;
    return ty_func(cx, &f);
}

const Ty *dcl_param_type_in(DclTypeCx *t, const AstType *type, TyParam *out) {
    *out = (TyParam){0};
    FuncWords w = {.known = true};
    while (type && type->kind == TYPE_ATTRIBUTED) {
        read_specifiers(type, &w);
        read_words(t, type->as.attributed.attrs, &w);
        type = type->as.attributed.inner;
    }
    if (!type) return out->type = no_type(t, "a parameter without a type");
    const Ty *result;
    if (type->kind == TYPE_PACK_EXPANSION) {             /* each of them is a parameter of its own */
        TyParam each;
        if (!ty_known(dcl_param_type_in(t, type->as.unary.inner, &each))) return out->type = each.type;
        result = ty_pack_expansion(t->cx, each.type);
    } else {
        result = type->kind == TYPE_FUNC ? func_type(t, type, &w) : with_words(t, element_type(t, type), &w);
    }
    out->own = w.own;
    out->isolated = w.isolated;
    out->sending = w.sending;
    out->autoclosure = w.autoclosure;
    if (ty_is(result, TY_FUNC) && !w.escaping && w.own != TY_OWN_INOUT && result->as.func.escaping) {
        TyFunc f = result->as.func;
        f.escaping = false;
        result = ty_func(t->cx, &f);
    }
    return out->type = result;
}

/* ---- The rest ---- */

static const Ty *known_generic(DclTypeCx *t, DclKnown which, const Ty *const *args, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        if (!ty_known(args[i])) return args[i];
    }
    const Dcl *d = dcl_known(t->cx, which);
    return d ? ty_nominal(t->cx, d, args, count) : no_type(t, "a type of the standard library is not available");
}

static const Ty *tuple_type(DclTypeCx *t, const AstType *x) {
    TyElem *elems = ONE_NEW_N(t->cx->scratch, TyElem, x->as.tuple.elem_count);
    for (uint32_t i = 0; i < x->as.tuple.elem_count; i++) {
        const StrView label = x->as.tuple.elems[i].label;
        elems[i].label = sv_eq_cstr(label, "_") ? sv_empty() : label;
        elems[i].type = element_type(t, x->as.tuple.elems[i].type);
        if (!ty_known(elems[i].type)) return elems[i].type;
    }
    return ty_tuple(t->cx, elems, x->as.tuple.elem_count);
}

static const Ty *some_type(DclTypeCx *t, const AstType *x) {
    const uint32_t number = t->opaque_next;
    t->opaque_next += dcl_count_some(t->cx, x);                              /* itself and those inside */
    if (t->opaque_params) {
        const GenSig *sig = t->in;
        const uint32_t depth = t->build ? t->build->depths.count - 1 : sig ? sig->depth_count - 1 : 0;
        return ty_param(t->cx, depth, number, false);
    }
    if (!t->opaque_owner) return no_type(t, "`some` in a place where it has no meaning here");
    const Substs *subs = NULL;
    if (t->in) {
        subs = ty_substs_identity(t->cx, t->in);
        if (!subs) return no_type(t, "the parameters of an opaque type are not known");
    }
    return ty_opaque(t->cx, t->opaque_owner, number, subs);
}

/* `@_opaqueReturnTypeOf("$s1M1fQryF", 0) __<Int>`: how an interface names result number 0 of a function. The arguments are
 * those of all depths in one list. */
static const Ty *result_named(DclTypeCx *t, const AstAttr *a, const AstType *x) {
    const char *at = a->raw_args.ptr, *end = at + a->raw_args.len;
    const char *open = memchr(at, '"', a->raw_args.len), *close = open ? memchr(open + 1, '"', (size_t)(end - open - 1)) : NULL;
    const char *comma = close ? memchr(close, ',', (size_t)(end - close)) : NULL;
    if (!comma || !dcl_from_image(t->scope) || !DCL_OPS(t->scope)->by_mangled) return no_type(t, "which result is meant");
    uint32_t number = 0, digits = 0;
    for (const char *p = comma + 1; p < end; p++) {
        if (*p == ' ' || *p == ')') continue;                                /* the text has the parentheses of the attribute */
        if (*p < '0' || *p > '9' || ++digits > 4) return no_type(t, "which result is meant");
        number = number * 10 + (uint32_t)(*p - '0');
    }
    const Dcl *d = DCL_OPS(t->scope)->by_mangled(t->cx, DCL_OPS_CTX(t->scope), sv_make(open + 1, (uint32_t)(close - open - 1)));
    const GenSig *sig;
    if (!digits || !d || number >= dcl_opaque_count(t->cx, d)) return no_type(t, "the function whose result is meant is missing");
    if (!dcl_sig(t->cx, d, &sig)) return no_type(t, "the parameters of an opaque type are not known");
    const uint32_t count = x->kind == TYPE_NAMED ? x->as.named.generic_arg_count : 0;
    if (count != (sig ? sig->param_count : 0)) return no_type(t, "the arguments of an opaque type");
    if (!sig) return ty_opaque(t->cx, d, number, NULL);
    TyVec args = {0};
    for (uint32_t i = 0; i < count; i++) {
        const Ty *arg = element_type(t, x->as.named.generic_args[i]);
        if (!ty_known(arg)) return arg;
        *ONE_PUSH(t->cx->scratch, &args) = arg;
    }
    const Substs *subs = ty_substs(t->cx, sig, args.items, t->in);
    return subs ? ty_opaque(t->cx, d, number, subs) : no_type(t, "the arguments of an opaque type");
}

/* Whether a type is `Any`, `AnyObject`, a protocol or a composition by its bare name, as behind `typealias A = P`, but not
 * behind `= any P`. */
static bool is_bare(OneCx *cx, const AstType *type, Place at) {
    for (Trail trail = {0};;) {
        type = dcl_plain_type(type);
        if (type->kind != TYPE_NAMED) return type->kind == TYPE_COMPOSITION || type->kind == TYPE_ANY || inverse_of(type);
        if (is_builtin_any_object(cx, type, at)) return true;
        const Dcl *d = follow_to(cx, type, at, NULL, true);
        if (!d || d->kind != DCL_TYPEALIAS) return d && d->kind == DCL_PROTOCOL;
        type = d->ast ? d->ast->as.alias_decl.aliased_type : NULL;
        if (!type || comes_round(&trail, d)) return false;
        at = (Place){d, dcl_rec(d)->in, false, d->loc};
    }
}

/* `P.Protocol` is the type of the value `P.self` alone; `any P.Type` holds the type of any value that conforms.
 * Measured: `A.Type` is the first one unless A is a bare name, or stands for a type like `any P.Type`. */
static const Ty *metatype(DclTypeCx *t, const AstType *x) {
    const AstType *base = x->as.metatype.base;
    const Ty *instance = dcl_type_in(t, base);
    if (!ty_known(instance)) return instance;
    bool exact = x->as.metatype.is_protocol || base->kind == TYPE_EXISTENTIAL;                           /* `(any P).Type` */
    if (!exact && instance->kind == TY_EXIST) {
        exact = !is_bare(t->cx, base, (Place){t->scope, file_of(t), t->heritage, x->loc});
    }
    return exact ? ty_metatype_exact(t->cx, instance) : ty_metatype(t->cx, instance);
}

/* `repeat each T` stands for any number of types, in a tuple, a parameter list or the arguments of a pack, where
 * element_type is asked. With parentheses of its own it is the tuple of that, one type as any other. */
const Ty *dcl_type_in(DclTypeCx *t, const AstType *x) {
    const Ty *type = element_type(t, x);
    return ty_is(type, TY_PACK_EXPANSION) ? no_type(t, "`repeat` where one type has to be") : type;
}

static bool param_is_value(const DclTypeCx *t, const Hit *hit) {
    const GenParam *params = t->build ? t->build->params.items : t->in ? t->in->params : NULL;
    const uint32_t *depths = t->build ? t->build->depths.items : t->in ? t->in->depth_counts : NULL;
    const uint32_t depth_count = t->build ? t->build->depths.count : t->in ? t->in->depth_count : 0;
    const uint32_t param_count = t->build ? t->build->params.count : t->in ? t->in->param_count : 0;
    if (!params || !depths || hit->depth >= depth_count) return false;
    uint32_t at = hit->index;
    for (uint32_t d = 0; d < hit->depth; d++) at += depths[d];
    return at < param_count && params[at].is_value;
}

static const Ty *inline_array_type(DclTypeCx *t, const AstType *x) {
    const AstExpr *count_expr = x->as.inline_array.count_expr;
    const Ty *count = NULL;
    if (!count_expr) return no_type(t, "`[N of T]`: missing count");
    if (count_expr->kind == EXPR_INT) {
        count = ty_number(t->cx, count_expr->as.lit);
        if (!count) return no_type(t, "`[N of T]`: count is not a valid integer");
    } else if (count_expr->kind == EXPR_WILDCARD) {
        if (t->left_out) *t->left_out = true;
        return ty_unknown(t->cx);
    } else if (count_expr->kind == EXPR_IDENT) {
        const Place at = {t->scope, file_of(t), t->heritage, count_expr->loc};
        Hit hit;
        if (!printed_param(t, count_expr->as.ident.name, &hit) && !find_type(t->cx, at, count_expr->as.ident.name, &hit))
            return no_type(t, "`[N of T]`: count parameter is not found");
        if (!hit.param || !param_is_value(t, &hit)) return no_type(t, "`[N of T]`: count is not a value generic parameter");
        count = ty_param(t->cx, hit.depth, hit.index, hit.is_pack);
    } else {
        return no_type(t, "`[N of T]`: unsupported count expression");
    }
    const Ty *elem = dcl_type_in(t, x->as.inline_array.elem_type);
    if (!ty_known(elem)) return elem;
    const Dcl *ia = dcl_find_type(t->cx, "Swift", "InlineArray");
    if (!ia) return no_type(t, "`[N of T]`: Swift.InlineArray is not available");
    const Ty *args[2] = {count, elem};
    return ty_nominal(t->cx, ia, args, 2);
}

static const Ty *element_type(DclTypeCx *t, const AstType *x) {
    if (!x) return ty_void(t->cx);
    switch (x->kind) {
        case TYPE_NAMED: return named_type(t, x);
        case TYPE_OPTIONAL: case TYPE_IUO: {
            const Ty *wrapped = dcl_type_in(t, x->as.unary.inner);
            return known_generic(t, DCL_K_OPTIONAL, &wrapped, 1);
        }
        case TYPE_ARRAY: {
            const Ty *element = dcl_type_in(t, x->as.unary.inner);
            return known_generic(t, DCL_K_ARRAY, &element, 1);
        }
        case TYPE_DICT: {
            const Ty *pair[2] = {dcl_type_in(t, x->as.dict.key), dcl_type_in(t, x->as.dict.value)};
            return known_generic(t, DCL_K_DICTIONARY, pair, 2);
        }
        case TYPE_TUPLE: return tuple_type(t, x);
        case TYPE_FUNC: {
            FuncWords w = {.known = true};
            return func_type(t, x, &w);
        }
        case TYPE_OPAQUE: return some_type(t, x);
        case TYPE_EXISTENTIAL: {
            const Ty *inner = dcl_type_in(t, x->as.unary.inner);
            if (!ty_known(inner)) return inner;
            return inner->kind == TY_EXIST || inner->kind == TY_EXIST_META ? inner : no_type(t, "`any` before a type that is no protocol");
        }
        case TYPE_COMPOSITION: return composition(t, x);
        case TYPE_ATTRIBUTED: {
            FuncWords w = {.known = true};
            const AstAttrList attrs = x->as.attributed.attrs;
            for (uint32_t i = 0; i < attrs.count; i++) {
                if (sv_eq_cstr(attrs.items[i].name, "@_opaqueReturnTypeOf"))
                    return result_named(t, &attrs.items[i], x->as.attributed.inner);
            }
            read_words(t, attrs, &w);
            if (ast_has_specifier(x, "nonisolated")) w.caller_isolated = true;
            const AstType *inner = x->as.attributed.inner;
            return with_words(t, dcl_type_in(t, inner), &w);
        }
        case TYPE_METATYPE: return metatype(t, x);
        case TYPE_PACK_EXPANSION: {
            const Ty *pack = NULL, **outer = t->repeat_pack;
            t->repeat_pack = &pack;
            const Ty *pattern = dcl_type_in(t, x->as.unary.inner);
            t->repeat_pack = outer;
            return ty_known(pattern) ? ty_pack_expansion_over(t->cx, pattern, pack) : pattern;
        }
        case TYPE_PACK_ELEMENT: {
            const Ty *each = dcl_type_in(t, x->as.unary.inner);
            if (t->repeat_pack && !*t->repeat_pack) *t->repeat_pack = ty_first_pack(each);
            return each;
        }
        case TYPE_SELF: return self_here(t);
        case TYPE_ANY: return ty_exist(t->cx, NULL, 0, NULL, false, NULL, 0);
        case TYPE_INLINE_ARRAY: return inline_array_type(t, x);
        case TYPE_SUPPRESSED: return inverse_of(x) ? ty_exist_inverse(t->cx, inverse_of(x)) : no_type(t, "`~P` as a type");
        case TYPE_ERROR: return no_type(t, "a type that did not parse");
    }
    return no_type(t, "a type of an unknown kind");
}

/* A protocol's own inheritance name does not depend on its `where` signature, which may require members not yet entered. */
static bool plain_heritage_name(const AstType *type) {
    type = dcl_plain_type(type);
    if (!type || type->kind != TYPE_NAMED) return false;
    for (; type && type->kind == TYPE_NAMED; type = dcl_plain_type(type->as.named.base)) {
        if (type->as.named.generic_arg_count) return false;
    }
    return type == NULL;
}

static const Ty *resolve_in_scope(OneCx *cx, const AstType *type, const Dcl *scope, bool heritage, bool *left_out) {
    dcl_settle(cx);
    DclTypeCx t = {.cx = cx, .scope = scope, .asked = scope, .heritage = heritage, .written = true, .left_out = left_out};
    if (heritage && scope && scope->kind == DCL_PROTOCOL && plain_heritage_name(type)) {
        const Ty *raw = dcl_type_in(&t, type);
        if (ty_known(raw) && !ty_is_dependent(raw)) return raw;
    }
    /* A protocol's inheritance clause names inherited protocols before its own `where` clause is settled. */
    const Dcl *sig_scope = heritage && scope && scope->kind == DCL_PROTOCOL ? scope->parent : scope;
    if (!dcl_sig(cx, sig_scope, &t.in)) return ty_unknown(cx);
    const Ty *raw = dcl_type_in(&t, type);
    return ty_known(raw) ? ty_reduce(cx, raw, t.in) : raw;
}

const Ty *dcl_resolve_clause(OneCx *cx, const AstType *type, const Dcl *scope) {
    return resolve_in_scope(cx, type, scope, true, NULL);
}

const Ty *dcl_resolve_open(OneCx *cx, const AstType *type, const Dcl *scope, bool *left_out) {
    return resolve_in_scope(cx, type, scope, false, left_out);
}

const Ty *dcl_resolve(OneCx *cx, const AstType *type, const Dcl *scope) {
    return dcl_resolve_open(cx, type, scope, NULL);
}

const Ty *dcl_resolve_param(OneCx *cx, const AstType *type, const Dcl *scope, TyParam *out, bool *left_out) {
    dcl_settle(cx);
    *out = (TyParam){0};
    DclTypeCx t = {.cx = cx, .scope = scope, .asked = scope, .left_out = left_out};
    if (!dcl_sig(cx, scope, &t.in)) return ty_unknown(cx);
    const Ty *raw = dcl_param_type_in(&t, type, out);
    return out->type = ty_known(raw) ? ty_reduce(cx, raw, t.in) : raw;
}

/* ---- Constraints ---- */

static void put_build_req(OneCx *cx, void *into, GenReq q) {
    *ONE_PUSH(cx->scratch, &((DclSigBuild *)into)->reqs) = q;
}

static GenParam *own_param(DclSigBuild *b, const Ty *subject) {
    if (subject->kind != TY_PARAM) return NULL;
    uint32_t number = subject->as.param.index;
    for (uint32_t i = 0; i < subject->as.param.depth; i++) number += b->depths.items[i];
    return &b->params.items[number];
}

/* A constraint spelled through an alias has the same inverse requirements as a written composition. */
static bool constrain_inverse(DclTypeCx *t, const Ty *subject, uint32_t inverses) {
    if (!inverses) return false;
    GenParam *p = own_param(t->build, subject);
    if (p) {
        p->not_copyable |= (inverses & TY_NOT_COPYABLE) != 0;
        p->not_escapable |= (inverses & TY_NOT_ESCAPABLE) != 0;
        return true;
    }
    const Dcl *copy = inverses & TY_NOT_COPYABLE ? dcl_known(t->cx, DCL_K_COPYABLE) : NULL;
    const Dcl *escape = inverses & TY_NOT_ESCAPABLE ? dcl_known(t->cx, DCL_K_ESCAPABLE) : NULL;
    if (((inverses & TY_NOT_COPYABLE) && !copy) || ((inverses & TY_NOT_ESCAPABLE) && !escape)) return false;
    if (copy) put_build_req(t->cx, t->build, (GenReq){.kind = GEN_INVERSE, .subject = subject, .proto = copy});
    if (escape) put_build_req(t->cx, t->build, (GenReq){.kind = GEN_INVERSE, .subject = subject, .proto = escape});
    return true;
}

static bool constrain_by_type(DclTypeCx *t, const Ty *subject, const Ty *type) {
    if (!ty_known(type)) return false;
    if (type->kind == TY_EXIST) {
        if (type->as.exist.inverses) return constrain_inverse(t, subject, type->as.exist.inverses);
        for (uint32_t i = 0; i < type->as.exist.proto_count; i++) {
            put_build_req(t->cx, t->build, (GenReq){.kind = GEN_CONFORMS, .subject = subject, .proto = type->as.exist.protos[i]});
        }
        for (uint32_t i = 0; i < type->as.exist.req_count; i++) {             /* they speak of the Self of the existential */
            GenReq req = type->as.exist.reqs[i];
            if (!ty_is(req.subject, TY_ASSOC) || req.subject->as.assoc.base != ty_param(t->cx, 0, 0, false)) return false;
            req.subject = ty_assoc(t->cx, subject, req.subject->as.assoc.assoc, NULL);
            put_build_req(t->cx, t->build, req);
        }
        if (type->as.exist.any_object) put_build_req(t->cx, t->build, (GenReq){.kind = GEN_ANY_OBJECT, .subject = subject});
        type = type->as.exist.superclass;
        if (!type) return true;
    }
    const Dcl *d = ty_decl(type);
    if (d && d->kind == DCL_CLASS) {
        put_build_req(t->cx, t->build, (GenReq){.kind = GEN_SUPERCLASS, .subject = subject, .type = type});
        return true;
    }
    if (d != dcl_known(t->cx, DCL_K_INT) || subject->kind != TY_PARAM) return false;
    return own_param(t->build, subject)->is_value;                           /* `let N: Int`; `T: Int` constrains nothing */
}

bool dcl_constrain(DclTypeCx *t, const Ty *subject, const AstType *x) {
    x = dcl_plain_type(x);
    if (!x) return false;
    if (x->kind == TYPE_ANY) return true;
    if (x->kind == TYPE_COMPOSITION) {
        for (uint32_t i = 0; i < x->as.comp.type_count; i++) {
            if (!dcl_constrain(t, subject, x->as.comp.types[i])) return false;
        }
        return true;
    }
    if (x->kind == TYPE_SUPPRESSED) return constrain_inverse(t, subject, inverse_of(x));
    const Place at = {t->scope, file_of(t), t->heritage, x->loc};
    if (x->kind == TYPE_NAMED) {
        const Dcl *d = follow(t->cx, x, at);
        const bool itself = d && follow_to(t->cx, x, at, NULL, true) == d;
        DclVec seen = {0};
        if (d && d->kind == DCL_PROTOCOL && (itself || !has_args(t->cx, x, at, &seen))) {
            put_build_req(t->cx, t->build, (GenReq){.kind = GEN_CONFORMS, .subject = subject, .proto = d});
            return !itself || primary_requirements(t, d, subject, x, t->build, put_build_req);
        }
    }
    /* What an alias says of the arguments is in the type that it stands for: `typealias Named<V> = Pair<Int, V>`. */
    const Ty *type = dcl_type_in(t, x);
    if (ty_is(type, TY_EXIST) && type->as.exist.req_count && !is_bare(t->cx, x, at)) return false;  /* `any P<Int>` */
    return constrain_by_type(t, subject, type);
}

/* ---- Attributes ---- */

/* Name of `@Outer.Name<Args>`: what stands in front of the last dot, and the last name. The arguments are kept as text by
 * the parser. */
static bool split_attr_name(StrView name, StrView *outer, StrView *base) {
    if (!name.len || name.ptr[0] != '@') return false;
    uint32_t start = 1, end = 1;
    *outer = sv_empty();
    for (; end < name.len && name.ptr[end] != '<'; end++) {
        if (name.ptr[end] != '.' && name.ptr[end] != ':') continue;
        if (name.ptr[end] == '.' || name.ptr[end - 1] != ':') *outer = sv_make(name.ptr + 1, end - 1);
        start = end + 1;
    }
    *base = sv_make(name.ptr + start, end - start);
    if (base->len > 1 && base->ptr[0] == '`') *base = sv_make(base->ptr + 1, base->len - 2);
    return base->len > 0;
}

/* What `path`, the part of an attribute in front of its last name, means: a type, or else a module. */
static const Dcl *attr_outer(OneCx *cx, Place at, StrView path, const DclMod **mod) {
    Hit hit = {0};
    uint32_t dot = path.len;
    while (dot && path.ptr[dot - 1] != '.' && path.ptr[dot - 1] != ':') dot--;
    *mod = NULL;
    if (!dot) {
        if (find_type(cx, at, path, &hit) && hit.d) return renamed(cx, hit.d);
        (void)names_module(cx, path, mod);
        return NULL;
    }
    const StrView name = sv_make(path.ptr + dot, path.len - dot);
    while (dot && (path.ptr[dot - 1] == '.' || path.ptr[dot - 1] == ':')) dot--;
    const DclMod *in;
    const Dcl *type = attr_outer(cx, at, sv_make(path.ptr, dot), &in);
    if (type) return type_member(cx, type, name, at, &hit) ? renamed(cx, hit.d) : NULL;
    DclVec found = {0};
    if (!in || !names_of_module(cx, in, at.file, name, WANT_TYPES, &found)) return NULL;
    return found.count == 1 ? renamed(cx, found.items[0]) : NULL;
}

static bool find_attr(OneCx *cx, const AstAttr *attr, const Dcl *scope, const DclFile *file, bool types, DclVec *out, const Dcl **owner) {
    if (owner) *owner = NULL;
    /* An argument list can belong to an enclosing type, as in @Box<T>.Builder.
     * Follow the written path instead of stopping at the first argument. */
    if (attr->name.len && memchr(attr->name.ptr, '<', attr->name.len)) {
        const AstType *t = parse_attribute_type(cx->scratch, attr);
        for (const AstType *x = t ? t->as.named.base : NULL; x && x->kind == TYPE_NAMED; x = x->as.named.base) {
            if (!x->as.named.generic_arg_count) continue;
            const Dcl *d = dcl_type_written(cx, t, scope, file, false);
            if (d) *ONE_PUSH(cx->scratch, out) = d;
            return d != NULL;
        }
    }
    StrView outer, base;
    if (!split_attr_name(attr->name, &outer, &base)) return false;
    if (scope && dcl_from_image(scope) && DCL_OPS(scope)->attr_named) {
        const Dcl *named = DCL_OPS(scope)->attr_named(cx, DCL_OPS_CTX(scope), scope, base);
        if (named) *ONE_PUSH(cx->scratch, out) = named;
        if (named) return true;
    }
    Hit hit;
    const Place at = {scope, file, false, attr->loc};
    if (outer.len) {
        const DclMod *mod;
        const Dcl *type = attr_outer(cx, at, outer, &mod);
        if (type && type_member(cx, type, base, at, &hit)) {
            *ONE_PUSH(cx->scratch, out) = hit.d;
            if (owner) *owner = hit.witness_of;
        }
        if (mod && !names_of_module(cx, mod, file, base, types ? WANT_TYPES : WANT_ALL, out)) return false;
        return out->count > 0;
    }
    if (find_type(cx, at, base, &hit) && hit.d) {
        *ONE_PUSH(cx->scratch, out) = hit.d;
        if (owner) *owner = hit.witness_of;
    }
    if (types || (scope && dcl_from_image(scope))) return out->count > 0;
    DclVec top = {0};                                                        /* a macro can have the name of a protocol */
    (void)dcl_lookup_top(cx, file, base, false, &top);
    for (uint32_t i = 0; i < top.count; i++) add_once(cx->scratch, out, top.items[i]);
    return out->count > 0;
}

const Ty *dcl_named_attr_type(OneCx *cx, const AstAttr *attr, const Dcl *scope) {
    DclVec found = {0};
    if (!find_attr(cx, attr, scope, scope ? dcl_rec(scope)->in : NULL, true, &found, NULL)) return ty_unknown(cx);
    const Dcl *d = found.items[0];
    if (d->kind == DCL_TYPEALIAS) return dcl_type(cx, d);
    const GenSig *sig;
    if (!dcl_is_type(d) || !dcl_sig(cx, d, &sig) || sig) return ty_unknown(cx);
    return ty_nominal(cx, d, NULL, 0);
}

/* The type an alias names, which may be a generic one without its arguments: `typealias Kept = Lib.Kept`. */
static const Dcl *aliased(OneCx *cx, const Dcl *alias) {
    if (!alias->ast) return ty_decl(dcl_type(cx, alias));
    const Place at = {alias, dcl_rec(alias)->in, false, alias->loc};
    return follow(cx, alias->ast->as.alias_decl.aliased_type, at);
}

static DclAttr role_of(OneCx *cx, const Dcl *d) {
    if (d->kind == DCL_MACRO) return DCL_ATTR_MACRO;
    if (d->kind == DCL_TYPEALIAS) d = aliased(cx, d);
    if (!d || !dcl_is_type(d)) return DCL_ATTR_UNKNOWN;
    if (dcl_from_image(d) && DCL_OPS(d)->attr_role) {
        const DclImageOps *ops = DCL_OPS(d);
        return ops->attr_role(cx, DCL_OPS_CTX(d), d);
    }
    if (dcl_has_attr(dcl_attrs(d), "@propertyWrapper")) return DCL_ATTR_WRAPPER;
    if (dcl_has_attr(dcl_attrs(d), "@resultBuilder")) return DCL_ATTR_BUILDER;
    if (dcl_has_attr(dcl_attrs(d), "@_functionBuilder")) return DCL_ATTR_BUILDER;          /* its old name, in interfaces */
    if (dcl_has_attr(dcl_attrs(d), "@globalActor")) return DCL_ATTR_GLOBAL_ACTOR;
    return DCL_ATTR_UNKNOWN;
}

/* The macro that `attr` can mean: those are looked up from the outside, so a type that is nearer does not hide one. */
static bool find_attr_macro(OneCx *cx, const AstAttr *attr, uint32_t file, const Dcl **out) {
    StrView module, base;
    DclList macros;
    *out = NULL;
    if (!split_attr_name(attr->name, &module, &base)) return true;
    if (!dcl_macros(cx, file, module, base, false, &macros)) return false;
    if (macros.count) *out = macros.items[0];
    return true;
}

/* A name can mean a macro and a type. The macro comes first, except in a body: a macro cannot add declarations next to a
 * local variable, so there, and on what a type in a body declares, a wrapper of that name does. */
DclAttr dcl_attr_at(OneCx *cx, const AstAttr *attr, const Dcl *scope, uint32_t file, bool in_body, const Dcl **out) {
    *out = NULL;
    if (attr_word(attr->name) != ATTR_NO_WORD) return DCL_ATTR_BUILT_IN;
    dcl_settle(cx);
    const DclFile *from = scope ? dcl_rec(scope)->in : NULL;
    if (!from) from = file_number(cx, file);
    DclVec found = {0};
    if (!find_attr(cx, attr, scope ? scope : dcl_this_module(cx), from, false, &found, NULL)) {
        return DCL_ATTR_UNKNOWN;
    }
    DclAttr role = DCL_ATTR_UNKNOWN;
    bool two = false;
    for (uint32_t i = 0; i < found.count; i++) {
        const DclAttr r = role_of(cx, found.items[i]);
        if (r == DCL_ATTR_UNKNOWN || r == DCL_ATTR_MACRO || r == role) continue;
        two |= role != DCL_ATTR_UNKNOWN;
        role = r;
        *out = found.items[i]->kind == DCL_TYPEALIAS ? aliased(cx, found.items[i]) : found.items[i];
    }
    const bool in_image = scope && dcl_from_image(scope);
    if (in_image) {
        for (uint32_t i = 0; role == DCL_ATTR_UNKNOWN && i < found.count; i++) {
            if (role_of(cx, found.items[i]) == DCL_ATTR_MACRO) *out = found.items[i], role = DCL_ATTR_MACRO;
        }
    } else if (role != DCL_ATTR_WRAPPER || !in_body) {
        const Dcl *macro;
        if (!find_attr_macro(cx, attr, from ? from->index : file, &macro)) role = DCL_ATTR_UNKNOWN, *out = NULL;
        if (macro) {
            *out = macro;
            return DCL_ATTR_MACRO;
        }
    }
    if (two) role = DCL_ATTR_UNKNOWN;
    if (role == DCL_ATTR_UNKNOWN) *out = NULL;
    return role;
}

DclAttr dcl_attr(OneCx *cx, const AstAttr *attr, const Dcl *scope, uint32_t file, const Dcl **out) {
    return dcl_attr_at(cx, attr, scope, file, scope && dcl_rec(scope)->local, out);
}

const Dcl *dcl_attr_alias(OneCx *cx, const AstAttr *attr, const Dcl *scope, uint32_t file, const Dcl **owner) {
    if (attr_word(attr->name) != ATTR_NO_WORD) return NULL;
    dcl_settle(cx);
    const DclFile *from = scope ? dcl_rec(scope)->in : NULL;
    if (!from) from = file_number(cx, file);
    DclVec found = {0};
    if (!find_attr(cx, attr, scope ? scope : dcl_this_module(cx), from, true, &found, owner)) return NULL;
    for (uint32_t i = 0; i < found.count; i++) {
        /* A base used to look up an inherited alias can be in another file. */
        if (found.items[i]->kind == DCL_TYPEALIAS && dcl_visible(found.items[i], file_number(cx, file)) &&
            role_of(cx, found.items[i]) == DCL_ATTR_WRAPPER)
            return found.items[i];
    }
    return NULL;
}

const Ty *dcl_global_actor(OneCx *cx, AstAttrList attrs, const Dcl *scope, bool *known) {
    *known = true;
    for (uint32_t i = 0; i < attrs.count; i++) {
        if (attr_word(attrs.items[i].name) != ATTR_NO_WORD) continue;
        const Dcl *d;
        const DclAttr role = dcl_attr(cx, &attrs.items[i], scope, cx->file, &d);
        if (role == DCL_ATTR_GLOBAL_ACTOR) return ty_nominal(cx, d, NULL, 0);
        if (role == DCL_ATTR_UNKNOWN) *known = false;
    }
    return NULL;
}

/* ---- Finding by text ---- */

/* `path` begins at the top of `m`. `added_by`: its types may also be members that this module adds to types of `m`, and
 * the last one is; otherwise NULL. `from`: only what this file sees; NULL: everything. */
static const Dcl *find_type_from(OneCx *cx, const DclMod *m, const char *path, const DclMod *added_by, const DclFile *from) {
    const Dcl *type = NULL;
    const char *part = path;
    while (*part) {
        const size_t n = strcspn(part, ".");
        const StrView name = sv_make(part, (uint32_t)n);
        DclVec found = {0};
        if (!type) {
            if (!names_in_mod(cx, m, from, name, WANT_TYPES, &found)) return NULL;
        } else {
            DclList members;
            if (!lookup_all(cx, type, name, &members)) return NULL;
            for (uint32_t i = 0; i < members.count; i++) {
                const Dcl *home = dcl_module_of(members.items[i]);
                if (added_by && home != added_by->dcl && (home != m->dcl || !part[n])) continue;
                if (names_type(members.items[i]) && dcl_visible(members.items[i], from))
                    *ONE_PUSH(cx->scratch, &found) = members.items[i];
            }
        }
        if (found.count != 1) return NULL;
        type = found.items[0];
        part += n;
        if (*part == '.') {
            part++;
            if (type->kind == DCL_TYPEALIAS) {
                const Ty *aliased = dcl_type(cx, type);
                if (ty_is(aliased, TY_NOMINAL)) type = ty_decl(aliased);
            }
        }
    }
    return type;
}

static const Dcl *find_type_in(OneCx *cx, const char *module, const char *path, const DclFile *from) {
    dcl_settle(cx);
    const DclMod *m = dcl_mod_named(cx, sv_from_cstr(module), false);
    if (!m) return NULL;
    const Dcl *type = find_type_from(cx, m, path, NULL, from);
    if (type || !strchr(path, '.')) return type;
    /* A module can add types to one of another module: String.Encoding, or Mod.Type.Nested. */
    const DclTable *t = dcl_table(cx);
    for (uint32_t i = 0; i < t->mods.count; i++) {
        const DclMod *om = t->mods.items[i];
        if (om == m) continue;
        const Dcl *other = find_type_from(cx, om, path, m, from);
        if (!other && om->dcl->name.len && !strncmp(path, om->dcl->name.ptr, om->dcl->name.len) &&
            path[om->dcl->name.len] == '.') {
            other = find_type_from(cx, om, path + om->dcl->name.len + 1, m, from);
        }
        if (other && type && other != type) return NULL;
        if (other) type = other;
    }
    return type;
}

const Dcl *dcl_find_type(OneCx *cx, const char *module, const char *path) {
    return find_type_in(cx, module, path, NULL);
}

const Dcl *dcl_find_type_seen(OneCx *cx, const char *path, const Dcl *at) {
    const DclFile *from = at ? dcl_rec(at)->in : NULL;
    if (!from) from = dcl_file_of(cx, cx->file);
    const StrView name = at && dcl_built_here(at) ? dcl_rec(at)->mod->name : sv_from_cstr(cx->options->module_name);
    return from ? find_type_in(cx, one_printf(cx->scratch, "%.*s", (int)name.len, name.ptr), path, from) : NULL;
}

/* "append(_:)" against name and labels. */
static bool has_full_name(OneCx *cx, const Dcl *d, const char *full_name) {
    const size_t base = strcspn(full_name, "(");
    if (!(d->name.len == base && memcmp(d->name.ptr, full_name, base) == 0)) return false;
    const char *at = full_name + base;
    const DclParam *params;
    uint32_t count;
    const bool takes_params = d->kind == DCL_FUNC || d->kind == DCL_INIT || d->kind == DCL_SUBSCRIPT || d->kind == DCL_CASE;
    if (!*at) return !takes_params || d->kind == DCL_CASE;
    if (!takes_params) return false;
    if (!dcl_params(cx, d, &params, &count)) {
        const AstParam *written;
        if (!dcl_param_list(d, &written, &count)) return false;
        DclParam *labels = ONE_NEW_N(cx->scratch, DclParam, count);
        for (uint32_t i = 0; i < count; i++) labels[i].label = dcl_label(d, &written[i]);
        params = labels;
    }
    at++;
    for (uint32_t i = 0; i < count; i++) {
        const size_t n = strcspn(at, ":)");
        if (at[n] != ':') return false;
        const StrView label = n == 1 && *at == '_' ? sv_empty() : sv_make(at, (uint32_t)n);
        if (!sv_eq(label, params[i].label)) return false;
        at += n + 1;
    }
    return !strcmp(at, ")");
}

/* The one of that name and type, among those that stand in `in` itself; NULL as `in`: among all. */
static const Dcl *only_one(OneCx *cx, const DclVec *found, const Dcl *in, const char *full_name, const char *type_text) {
    const Dcl *only = NULL;
    for (uint32_t i = 0; i < found->count; i++) {
        const Dcl *d = found->items[i];
        if ((in && d->parent != in) || !has_full_name(cx, d, full_name)) continue;
        if (type_text && strcmp(ty_str(cx, dcl_type(cx, d)), type_text) != 0) continue;
        if (only) return NULL;
        only = d;
    }
    return only;
}

const Dcl *dcl_find(OneCx *cx, const char *module, const char *type, const char *full_name, const char *type_text) {
    dcl_settle(cx);
    const DclMod *m = dcl_mod_named(cx, sv_from_cstr(module), false);
    if (!m) return NULL;
    const StrView name = sv_make(full_name, (uint32_t)strcspn(full_name, "("));
    DclVec found = {0};
    const Dcl *protocol = NULL;
    if (!type || !*type) {
        if (!names_in_mod(cx, m, NULL, name, WANT_ALL, &found)) return NULL;
    } else {
        /* a type of another module is given in full */
        const Dcl *owner = dcl_find_type(cx, module, type);
        const size_t dot = strcspn(type, ".");
        if (!owner && type[dot]) {
            char *other = arena_copy_bytes(cx->scratch, type, dot);
            owner = dcl_find_type(cx, other, type + dot + 1);
        }
        DclList members;
        if (!owner) return NULL;
        if (owner->kind == DCL_PROTOCOL) protocol = owner;
        if (!lookup_all(cx, owner, name, &members)) return NULL;
        for (uint32_t i = 0; i < members.count; i++) {
            if (dcl_rec(members.items[i])->mod == m) *ONE_PUSH(cx->scratch, &found) = members.items[i];
        }
        DclVec all = {0};
        if (!dcl_from_image(owner)) members_named(dcl_rec(owner)->body, name, cx->scratch, &all);
        for (uint32_t i = 0; i < all.count; i++) {
            if (dcl_init_traps(all.items[i])) *ONE_PUSH(cx->scratch, &found) = all.items[i];
        }
    }
    /* What a protocol demands goes before what extensions add to it under the same name. */
    const Dcl *demanded = protocol ? only_one(cx, &found, protocol, full_name, type_text) : NULL;
    return demanded ? demanded : only_one(cx, &found, NULL, full_name, type_text);
}
