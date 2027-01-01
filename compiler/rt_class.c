/*
 * rt_class.c — where a class keeps its members in its metadata, its metadata and its descriptor.
 *
 * Class metadata begins with a fixed part of ten words. Then every class from the root down adds its immediate members:
 * its key generic arguments, the offsets of its stored properties, and the vtable entries that it introduces. Superclasses
 * from Objective-C add nothing. Behind a superclass from a module that may change, only the runtime knows the start.
 */
#include "rt_record.h"
#include "rt_source.h"

#define CLASS_HEADER 80u    /* bytes from the metadata address to the first member */

typedef struct { const RtDecl *cls; const RtClassMembers *members; uint32_t *entries; const RtInstance *instance; } ClassSlot;
typedef struct { const char *descriptor; const RtDecl *owner; uint32_t offset; } EntrySlot;

/* Both tables are open addressing with a power of two slots, at most half full. */
typedef struct {
    ClassSlot *classes;
    size_t nclasses, class_cap;
    EntrySlot *entries;
    size_t nentries, entry_cap;
} ClassCache;

static size_t pointer_hash(const void *p) { return (size_t)(((uint64_t)(uintptr_t)p >> 4) * 0x9E3779B97F4A7C15ull >> 20); }

static ClassSlot *class_slot(ClassSlot *slots, size_t cap, const RtDecl *d) {
    size_t i = pointer_hash(d) & (cap - 1u);
    while (slots[i].cls && slots[i].cls != d) i = (i + 1u) & (cap - 1u);
    return &slots[i];
}

static EntrySlot *entry_slot(EntrySlot *slots, size_t cap, const char *descriptor) {
    size_t i = sv_hash(sv_from_cstr(descriptor)) & (cap - 1u);
    while (slots[i].descriptor && strcmp(slots[i].descriptor, descriptor)) i = (i + 1u) & (cap - 1u);
    return &slots[i];
}

static ClassCache *cache_of(RtEmit *e, size_t more) {
    ClassCache *c = (ClassCache *)e->extra;
    if (!c) {
        c = ARENA_ALLOC(e->arena, ClassCache);
        e->extra = c;
    }
    if (2u * (c->nclasses + 1u) > c->class_cap) {
        size_t cap = c->class_cap ? 2u * c->class_cap : 64u;
        ClassSlot *n = ARENA_ALLOC_N(e->arena, ClassSlot, cap);
        for (size_t i = 0; i < c->class_cap; i++)
            if (c->classes[i].cls) *class_slot(n, cap, c->classes[i].cls) = c->classes[i];
        c->classes = n;
        c->class_cap = cap;
    }
    size_t cap = c->entry_cap ? c->entry_cap : 256u;
    while (2u * (c->nentries + more + 1u) > cap) cap *= 2u;
    if (cap != c->entry_cap) {
        EntrySlot *n = ARENA_ALLOC_N(e->arena, EntrySlot, cap);
        for (size_t i = 0; i < c->entry_cap; i++)
            if (c->entries[i].descriptor) *entry_slot(n, cap, c->entries[i].descriptor) = c->entries[i];
        c->entries = n;
        c->entry_cap = cap;
    }
    return c;
}

static bool may_change(const RtDecl *d) { return d->resilient && d->origin == RT_ORIGIN_EXTERNAL; }

static const ClassSlot *laid_out(RtEmit *e, const RtDecl *d) {
    if (d->kind != RT_DECL_CLASS) { rt_refuse(e, "'%s' is not a class", d->name); return NULL; }
    if (may_change(d)) { rt_refuse(e, "class '%s' of another module may change", d->name); return NULL; }
    if (d->origin == RT_ORIGIN_OBJC) { rt_refuse(e, "class '%s' has no Swift metadata", d->name); return NULL; }

    /* From the class up to the first one that is laid out already, then down again. */
    size_t n = 0;
    const ClassCache *known = cache_of(e, 0);
    const RtDecl *top = d;
    uint32_t at = CLASS_HEADER;
    bool fixed = true;
    for (;; top = top->superclass->decl) {
        const ClassSlot *s = class_slot(known->classes, known->class_cap, top);
        if (s->cls) {
            if (top == d) return s;
            at = s->members->end;
            fixed = s->members->fixed;
            break;
        }
        if (++n > 100000u) { rt_refuse(e, "class '%s' inherits from itself", d->name); return NULL; }
        const RtDecl *up = top->superclass ? top->superclass->decl : NULL;
        if (!up || up->origin == RT_ORIGIN_OBJC) break;
        if (may_change(up)) { at = 0; fixed = false; break; }
    }
    const RtDecl **chain = ARENA_ALLOC_N(e->arena, const RtDecl *, n);
    const RtDecl *c = d;
    for (size_t i = n; i-- > 0; c = c->superclass ? c->superclass->decl : NULL) chain[i] = c;

    for (size_t i = 0; i < n; i++) {
        c = chain[i];
        ClassCache *cache = cache_of(e, c->nmethods);
        RtClassMembers *m = ARENA_ALLOC(e->arena, RtClassMembers);
        uint32_t *entries = ARENA_ALLOC_N(e->arena, uint32_t, c->nmethods + 1u);
        /* Behind a superclass that may change, each class has its own start. */
        if (!fixed) at = 0;
        m->fixed = fixed;
        if (!fixed && !(m->base = rt_symbol(e, c, RT_SYM_CLASS_BASE_OFFSET))) return NULL;
        m->generic_args = at;
        m->field_offsets = m->generic_args + 8u * (uint32_t)rt_key_arguments(&c->sig);
        /* the storage of a default actor is a property too, the first one */
        m->vtable = m->field_offsets + 8u * ((uint32_t)c->nfields + (c->is_default_actor ? 1u : 0u));
        m->end = m->vtable;
        for (size_t k = 0; k < c->nmethods; k++) {
            const RtMethod *f = &c->methods[k];
            if (f->introduced_by || f->dynamic) continue;
            entries[k] = m->end;
            m->end += 8u;
            if (!f->descriptor) continue;
            EntrySlot *s = entry_slot(cache->entries, cache->entry_cap, f->descriptor);
            if (!s->descriptor) cache->nentries++;
            *s = (EntrySlot){ f->descriptor, c, entries[k] };
        }
        at = m->end;
        *class_slot(cache->classes, cache->class_cap, c) = (ClassSlot){ c, m, entries, NULL };
        cache->nclasses++;
    }
    known = cache_of(e, 0);
    return class_slot(known->classes, known->class_cap, d);
}

const RtClassMembers *rt_class_members(RtEmit *e, const RtDecl *d) {
    const ClassSlot *s = laid_out(e, d);
    return s ? s->members : NULL;
}

/* A class keeps its arguments at the start of its own part, so their place is known even if the rest may change. */
const RtClassMembers *rt_class_arguments(RtEmit *e, const RtDecl *d) {
    if (!may_change(d)) return rt_class_members(e, d);
    RtClassMembers *m = ARENA_ALLOC(e->arena, RtClassMembers);
    const uint32_t size = 8u * (uint32_t)rt_key_arguments(&d->sig);
    *m = (RtClassMembers){ .base = rt_symbol(e, d, RT_SYM_CLASS_BASE_OFFSET), .field_offsets = size, .vtable = size, .end = size };
    return m->base ? m : NULL;
}

bool rt_vtable_entry(RtEmit *e, const RtDecl *d, size_t i, const RtDecl **owner, uint32_t *offset) {
    if (i >= d->nmethods) return rt_refuse(e, "class '%s' has no method %zu", d->name, i);
    const RtMethod *f = &d->methods[i];
    if (f->dynamic) return rt_refuse(e, "'%s' is reached through Objective-C only", f->symbol ? f->symbol : d->name);
    const ClassSlot *s = laid_out(e, f->introduced_by ? f->introduced_by : d);
    if (!s) return false;
    if (!f->introduced_by) {
        *owner = d;
        *offset = s->entries[i];
        return true;
    }
    const ClassCache *c = (const ClassCache *)e->extra;
    const EntrySlot *slot = f->descriptor ? entry_slot(c->entries, c->entry_cap, f->descriptor) : NULL;
    if (!slot || !slot->descriptor) return rt_refuse(e, "class '%s' has no entry '%s'", f->introduced_by->name,
                                                     f->descriptor ? f->descriptor : "?");
    *owner = slot->owner;
    *offset = slot->offset;
    return true;
}

/* ---- Objects ---- */

static uint32_t round_up(uint32_t v, uint32_t align) { return (v + align - 1u) / align * align; }

enum { ACTOR_STORAGE = 96, ACTOR_ALIGN = 16, OBJECT_HEADER = 16, OBJC_HEADER = 8 };

/* Does a parameter occur in the type? */
static bool is_open(const RtType *t) {
    if (!t) return false;
    if (t->kind == RT_TY_PARAM || t->kind == RT_TY_ASSOC) return true;
    for (size_t i = 0; i < t->nargs; i++) if (is_open(t->args[i])) return true;
    for (size_t i = 0; i < t->nelems; i++) if (is_open(t->elems[i].type)) return true;
    return is_open(t->result) || is_open(t->error) || is_open(t->superclass);
}

typedef struct {
    RtInstance in;
    bool open;                  /* the arguments of the class decide where something lies */
    bool started;               /* something with a size, or of an unknown one, is there */
} Objects;

/* Puts the stored properties of `d` behind what is there; each goes to `places`, if the caller wants to know. */
static bool add_properties(RtEmit *e, const RtDecl *d, const RtType *const *args, const RtGenericSig *sig, Objects *o,
                           RtPlace *places) {
    RtInstance *in = &o->in;
    if (d->is_default_actor) {
        in->size = round_up(in->size, ACTOR_ALIGN) + ACTOR_STORAGE;
        in->align = ACTOR_ALIGN;
        o->started = true;
    }
    for (size_t k = 0; k < d->nfields; k++) {
        const RtLayout *l = rt_field_layout_in(e, d, k, args, sig);
        RtPlace p = { .layout = l, .has_variable = true };
        if (!l) return false;
        if (!l->fixed) {
            const RtType *t = d->fields[k].type;
            if (args && d->sig.ndepths && !(t = rt_type_substitute(e, t, &d->sig, args))) return false;
            o->open |= is_open(t);
            in->fixed = false;
            if (!o->started) in->start = 0;
        } else if (l->size) {
            const uint32_t at = round_up(in->size, l->align);
            if (at > UINT32_MAX / 2u - l->size) return rt_refuse(e, "'%s' is too large", d->name);
            in->size = at + l->size;
            if (l->align > in->align) in->align = l->align;
            if (in->fixed) p.offset = at;
        }
        const bool empty = l->fixed && !l->size;
        o->started |= !empty;
        p.has_variable = empty || !o->open;
        p.changes = !empty && !in->fixed;
        if (places) places[k] = p;
    }
    return true;
}

/* The properties of a class stand behind those of its superclass. Above a class of Objective-C stands what its header
 * says, one pointer; the runtime moves everything if there is more. */
static bool lay_out(RtEmit *e, const RtDecl *d, const RtDecl *known, bool resilient, Objects *o, RtPlace *places) {
    typedef struct { const RtDecl *decl; const RtType *const *args; } Step;
    size_t n = 1;
    const RtDecl *top = d;
    for (const RtDecl *up; top != known && top->superclass; top = up, n++) {
        up = top->superclass->decl;
        if (up->origin == RT_ORIGIN_OBJC || may_change(up)) break;      /* what they store is for the runtime to know */
    }
    Step *chain = ARENA_ALLOC_N(e->arena, Step, n);
    chain[n - 1u].decl = d;
    for (size_t i = n - 1u; i-- > 0;) {
        const Step *below = &chain[i + 1u];
        const RtType *up = below->decl->superclass;
        if (below->args && !(up = rt_type_substitute(e, up, &below->decl->sig, below->args))) return false;
        chain[i] = (Step){ up->decl, up->nargs ? up->args : NULL };
    }
    if (resilient && top->superclass && top->superclass->decl->origin != RT_ORIGIN_OBJC) {      /* its arguments count as well */
        const RtType *up = top->superclass;
        if (chain[0].args && !(up = rt_type_substitute(e, up, &top->sig, chain[0].args))) return false;
        o->open |= is_open(up);
    }
    const bool swift = rt_counted_by_swift(d);
    const uint32_t header = swift ? OBJECT_HEADER : OBJC_HEADER;
    if (top != known) o->in = (RtInstance){ .start = header, .size = header, .align = 8, .fixed = true };
    for (size_t i = top == known ? 1u : 0u; i < n; i++)
        if (!add_properties(e, chain[i].decl, chain[i].args, &d->sig, o, i == n - 1u ? places : NULL)) return false;
    if (swift) o->in.start = header;
    /* nothing stays where it is behind a class of Objective-C, or behind one that may change */
    for (size_t k = 0; (!swift || resilient) && k < d->nfields; k++) {
        const bool empty = places[k].layout->fixed && !places[k].layout->size;
        places[k].changes |= !swift || !empty;
        if (!swift) places[k].has_variable &= empty || !o->open;
    }
    o->in.fixed &= !resilient;
    /* A class that is laid out here says where its own part starts, any other one where all properties do. */
    if (!d->sig.ndepths) {
        size_t k = 0;
        while (k < d->nfields && places[k].layout->fixed && !places[k].layout->size) k++;
        const uint32_t unknown = swift ? OBJECT_HEADER : 0;
        o->in.start = d->is_default_actor ? OBJECT_HEADER : k == d->nfields ? o->in.size : places[k].offset ? places[k].offset : unknown;
    }
    o->in.places = places;
    return true;
}

const RtInstance *rt_class_instance(RtEmit *e, const RtDecl *d) {
    const ClassSlot *s = laid_out(e, d);
    if (!s) return NULL;
    if (s->instance) return s->instance;
    /* what is known of the superclass needs no second look, unless it says too little */
    const RtDecl *up = d->superclass ? d->superclass->decl : NULL;
    const RtInstance *above = NULL;
    if (up && up->origin != RT_ORIGIN_OBJC && !up->sig.ndepths && up->origin != RT_ORIGIN_EXTERNAL) {
        const ClassCache *c = cache_of(e, 0);
        const ClassSlot *of_up = class_slot(c->classes, c->class_cap, up);
        above = of_up->instance && of_up->instance->fixed ? of_up->instance : NULL;
    }
    Objects *o = ARENA_ALLOC(e->arena, Objects);
    RtPlace *places = ARENA_ALLOC_N(e->arena, RtPlace, d->nfields + 1u);
    if (above) {
        o->in = *above;
        o->started = true;
    }
    if (!lay_out(e, d, above ? up : NULL, !s->members->fixed, o, places)) return NULL;
    const ClassCache *c = cache_of(e, 0);
    class_slot(c->classes, c->class_cap, d)->instance = &o->in;
    return &o->in;
}

bool rt_class_form(RtEmit *e, const RtDecl *d, RtClassForm *out) {
    const RtInstance *in = rt_class_instance(e, d);
    if (!in) return false;
    *out = d->sig.ndepths ? RT_CLASS_GENERIC : in->fixed ? RT_CLASS_WHOLE : RT_CLASS_UPDATED;
    for (const RtDecl *c = d; *out != RT_CLASS_GENERIC && c->superclass; c = c->superclass->decl)
        if (c->superclass->decl->sig.ndepths) *out = RT_CLASS_LINKED;
    const RtClassMembers *m = rt_class_members(e, d);
    if (m && !m->fixed && *out != RT_CLASS_GENERIC) *out = RT_CLASS_RESILIENT;
    return m != NULL;
}

bool rt_has_fixed_places(RtEmit *e, const RtDecl *d) {
    const RtInstance *in = rt_class_instance(e, d);
    return in && in->fixed && !d->sig.ndepths && rt_counted_by_swift(d);
}

/* ---- Descriptor ---- */

static Link link_of_member(RtEmit *e, const RtDecl *d, RtAccess access) {
    const Link l = rt_link_of(e, d);
    if (access < RT_ACCESS_INTERNAL) return LINK_LOCAL;
    return l == LINK_PUBLIC && access == RT_ACCESS_INTERNAL && !e->exported ? LINK_HIDDEN : l;
}

static const char *entry_of(const RtMethod *f) { return f->deleted ? NULL : f->thunk ? f->thunk : f->symbol; }

static uint32_t flags_of(const RtMethod *f) {
    return (uint32_t)f->kind | (f->instance && f->kind != RT_M_INIT ? 0x10u : 0u) | (f->async ? 0x40u : 0u);
}

enum { FULL_BEFORE = 24 };                                  /* bytes of the metadata in front of its address */
enum { CLASS_KIND = 0x50, IS_GENERIC = 0x80, IS_SINGLETON = 0x10000, HAS_VTABLE = 1u << 31, HAS_OVERRIDES = 1u << 30, IS_DEFAULT_ACTOR = 1u << 24, IS_ACTOR = 1u << 23,
       MAY_CHANGE_ABOVE = 1u << 29, NAMED_INDIRECTLY = 1u << 25, HAS_STUB = 1, STUB_CLASS = 8 };

bool rt_class_before_methods(RtEmit *e, const RtDecl *d, uint32_t *out) {
    RtClassForm form;
    if (!rt_class_form(e, d, &form)) return false;
    *out = 8;
    if (form == RT_CLASS_RESILIENT) *out += 4;                          /* the superclass */
    if (form != RT_CLASS_WHOLE && !d->sig.ndepths) *out += 12;          /* the cache, the start and the completion */
    return true;
}

static bool emit_descriptor(RtEmit *e, const RtDecl *d, const char *sym, const RtClassMembers *m) {
    const char *fields = rt_symbol(e, d, RT_SYM_FIELDS), *accessor = rt_symbol(e, d, RT_SYM_ACCESSOR);
    if (!fields || !accessor || !rt_emit_fields(e, d, fields, rt_counted_by_swift(d) ? 1u : 7u, LINK_LOCAL)) return false;
    const char *up = rt_parent_context(e, d), *name = rt_name_text(e, d->name);
    const char *super = d->superclass ? rt_typeref(e, d->superclass, &d->sig) : NULL;
    if (!up || (d->superclass && !super)) return false;
    const char **owners = ARENA_ALLOC_N(e->arena, const char *, d->nmethods + 1u);
    uint32_t added = 0, overrides = 0;
    for (size_t i = 0; i < d->nmethods; i++) {
        const RtMethod *f = &d->methods[i];
        if (f->dynamic) continue;
        if (!f->descriptor || (!f->symbol && !f->deleted)) return rt_refuse(e, "'%s' has a method without a name", d->name);
        if (!f->introduced_by) { added++; continue; }
        overrides++;
        if (!(owners[i] = rt_symbol(e, f->introduced_by, RT_SYM_DESCRIPTOR))) return false;
        if (f->introduced_by->origin != RT_ORIGIN_FILE) owners[i] = rt_indirect_symbol(e, owners[i]);
    }
    const bool generic = d->sig.ndepths > 0;
    const char *cache = generic ? rt_symbol(e, d, RT_SYM_CACHE) : NULL, *pattern = generic ? rt_symbol(e, d, RT_SYM_PATTERN) : NULL;
    if (generic && (!cache || !pattern)) return false;
    RtClassForm form;
    if (!rt_class_form(e, d, &form)) return false;
    const bool singleton = form != RT_CLASS_WHOLE && !generic;                      /* one instance that the runtime finishes */
    const char *start = rt_symbol(e, d, form == RT_CLASS_RESILIENT ? RT_SYM_PATTERN : RT_SYM_FULL_METADATA);
    const char *complete = rt_symbol(e, d, RT_SYM_COMPLETION), *above = NULL, *stub = NULL;
    if (singleton && (!(cache = rt_symbol(e, d, RT_SYM_SINGLETON_CACHE)) || !start || !complete)) return false;
    const RtDecl *base = m->fixed ? NULL : d->superclass->decl;
    const bool indirect = base && base->origin != RT_ORIGIN_FILE;
    if (base && !(above = rt_symbol(e, base, RT_SYM_DESCRIPTOR))) return false;
    if (indirect) above = rt_indirect_symbol(e, above);
    if (base && !generic && !(stub = rt_symbol(e, d, RT_SYM_STUB))) return false;
    Rec r = begin(e, e->mod->secs.constg_swiftt, 2, sym, rt_link_of(e, d));
    put32(&r, CLASS_KIND | (generic ? IS_GENERIC : singleton ? IS_SINGLETON : 0u) | (added ? HAS_VTABLE : 0u) | (overrides ? HAS_OVERRIDES : 0u) |
              (d->is_default_actor ? IS_DEFAULT_ACTOR : 0u) | (d->is_actor ? IS_ACTOR : 0u) |
              (base ? MAY_CHANGE_ABOVE : 0u) | (indirect ? NAMED_INDIRECTLY : 0u));
    put_ref(&r, up, 0);
    put_ref(&r, name, 0);
    put_ref(&r, accessor, 0);
    put_ref(&r, fields, 0);
    put_ref(&r, super, 0);
    if (base) {
        put_ref(&r, m->base, 0);                            /* where the runtime writes how large it is */
        put32(&r, stub ? HAS_STUB : 0u);
    } else {
        put32(&r, 3);                                       /* words of the metadata in front of its address, and behind */
        put32(&r, m->end / 8u);
    }
    put32(&r, (m->end - m->generic_args) / 8u);             /* those that this class adds */
    put32(&r, (uint32_t)d->nfields + (d->is_default_actor ? 1u : 0u));
    put32(&r, m->field_offsets / 8u);
    if (generic) {
        put_ref(&r, cache, 0);
        put_ref(&r, pattern, 0);
        if (!rt_emit_generic_params(e, r.sec, sym, r.start, &d->sig)) return false;
    }
    if (base) put_ref(&r, above, 0);
    if (singleton) {
        put_ref(&r, cache, 0);
        put_ref(&r, start, base ? 0 : FULL_BEFORE);
        put_ref(&r, complete, 0);
    }
    if (added) {
        put32(&r, m->vtable / 8u);
        put32(&r, added);
        for (size_t i = 0; i < d->nmethods; i++) {
            const RtMethod *f = &d->methods[i];
            if (f->dynamic || f->introduced_by) continue;
            const Link link = link_of_member(e, d, f->access);
            me_def_here_alt(r.me, f->descriptor, r.sec, link != LINK_LOCAL, false, link == LINK_HIDDEN);
            put32(&r, flags_of(f));
            put_ref(&r, entry_of(f), 0);
        }
    }
    if (overrides) {
        put32(&r, overrides);
        for (size_t i = 0; i < d->nmethods; i++) {
            const RtMethod *f = &d->methods[i];
            if (f->dynamic || !f->introduced_by) continue;
            const bool elsewhere = f->introduced_by->origin != RT_ORIGIN_FILE;
            put_ref(&r, owners[i], elsewhere);
            put_ref(&r, elsewhere ? rt_indirect_symbol(e, f->descriptor) : f->descriptor, elsewhere);
            put_ref(&r, entry_of(f), 0);
        }
    }
    if (stub) put_ref(&r, stub, STUB_CLASS);
    return rt_lists_type(e, d, sym) && done(e);
}

/* ---- Metadata ---- */

typedef struct { const char *symbol; uint64_t value; } Word;

/* What every class from the root down says about its members; an override replaces what stood there. Without `whole` the
 * runtime fills in where the stored properties are. */
static Word *members_of(RtEmit *e, const RtDecl *d, const RtClassMembers *m, bool whole) {
    Word *words = ARENA_ALLOC_N(e->arena, Word, m->end / 8u);
    size_t n = 0;
    for (const RtDecl *c = d; c && c->origin != RT_ORIGIN_OBJC; c = c->superclass ? c->superclass->decl : NULL) n++;
    const RtDecl **chain = ARENA_ALLOC_N(e->arena, const RtDecl *, n + 1u);
    const RtDecl *c = d;
    for (size_t i = n; i-- > 0; c = c->superclass ? c->superclass->decl : NULL) chain[i] = c;
    for (size_t i = 0; i < n; i++) {
        c = chain[i];
        const RtClassMembers *own = rt_class_members(e, c);
        const RtInstance *in = own ? rt_class_instance(e, c) : NULL;
        if (!in) return NULL;
        uint32_t at = own->field_offsets / 8u;
        if (c->is_default_actor) words[at++].value = OBJECT_HEADER;
        for (size_t k = 0; k < c->nfields; k++) words[at++].value = whole ? in->places[k].offset : 0;
        for (size_t k = 0; k < c->nmethods; k++) {
            const RtMethod *f = &c->methods[k];
            const RtDecl *owner;
            uint32_t offset;
            if (f->dynamic) continue;
            if (!rt_vtable_entry(e, c, k, &owner, &offset)) return NULL;
            words[offset / 8u].symbol = f->deleted ? "_swift_deletedMethodError" : entry_of(f);
        }
    }
    return words;
}

bool rt_field_destroyer(RtEmit *e, const RtDecl *d, const char **out) {
    *out = NULL;
    if (!d->superclass || d->superclass->decl->origin == RT_ORIGIN_OBJC) return true;
    const RtInstance *in = rt_class_instance(e, d);
    if (!in) return false;
    bool needed = false;
    for (size_t i = 0; i < d->nfields && !needed; i++) needed = !in->places[i].layout->pod;
    return !needed || (*out = rt_symbol(e, d, RT_SYM_FIELD_DESTROYER)) != NULL;
}

/* The runtime writes to the variable of a property whose place it finds or changes. */
static bool offset_variables(RtEmit *e, const RtDecl *d, const RtInstance *in) {
    for (size_t i = 0; i < d->nfields; i++) {
        if (!in->places[i].has_variable) continue;
        const char *sym = rt_field_offset_symbol(e, d, &d->fields[i]);
        if (!sym) return false;
        const uint32_t offset = in->places[i].offset;
        const Link link = link_of_member(e, d, d->fields[i].access);
        const bool zero = in->places[i].changes && !offset;
        const int sec = zero ? link == LINK_LOCAL ? e->mod->secs.bss : me_sec(&e->mod->me, "__DATA", "__common", 3, S_ZEROFILL)
                      : in->places[i].changes ? e->mod->secs.data : e->mod->secs.text_const;
        begin(e, sec, 3, sym, link);
        if (zero) me_emit(&e->mod->me, sec, NULL, 8);
        else me_emit_u64(&e->mod->me, sec, offset);
    }
    return true;
}

enum { COUNTED_BY_SWIFT = 2, HAS_OBJC_NAME = 4 };

static bool emit_metadata(RtEmit *e, const RtDecl *d, const char *descriptor, const RtClassMembers *m, const RtObjcParts *objc) {
    const char *full = rt_symbol(e, d, RT_SYM_FULL_METADATA), *meta = rt_symbol(e, d, RT_SYM_METADATA);
    const char *end = d->deinit_symbol ? d->deinit_symbol : rt_symbol(e, d, RT_SYM_DEALLOC);
    const bool swift = rt_counted_by_swift(d);
    MeBuilder *me = &e->mod->me;
    const RtInstance *in = rt_class_instance(e, d);
    const char *destroyer;
    RtClassForm form;
    if (!rt_class_form(e, d, &form) || !full || !meta || !end || !in || !rt_field_destroyer(e, d, &destroyer)) return false;
    if (destroyer && !objc->has_destroyer && rt_has_fixed_places(e, d)) {
        uint32_t *places = ARENA_ALLOC_N(e->arena, uint32_t, d->nfields + 1u);
        for (size_t i = 0; i < d->nfields; i++) places[i] = in->places[i].offset;
        if (!rt_emit_field_destroyer(e, d, places, destroyer, rt_link_of(e, d) != LINK_LOCAL)) return false;
    }
    if (!offset_variables(e, d, in)) return false;
    const Word *words = members_of(e, d, m, form == RT_CLASS_WHOLE);
    if (!words) return false;
    if (in->align > 0x8000u) return rt_refuse(e, "'%s' has an alignment that no class can have", d->name);
    const int sec = swift || form == RT_CLASS_LINKED ? e->mod->secs.data : me_sec(me, "__DATA", "__objc_data", 3, S_REGULAR);
    const Link link = rt_link_of(e, d);
    begin(e, sec, 3, full, LINK_LOCAL);
    me_emit_u64(me, sec, 0);
    me_emit_ptr(me, sec, end);
    if (form == RT_CLASS_LINKED) me_emit_u64(me, sec, 0);   /* the runtime takes that of the superclass */
    else me_emit_ptr(me, sec, swift ? "_$sBoWV" : "_$sBOWV");
    me_def_here_alt(me, meta, sec, link != LINK_LOCAL, false, link == LINK_HIDDEN);
    me_emit_ptr(me, sec, objc->metaclass);
    if (objc->superclass) me_emit_ptr(me, sec, objc->superclass);
    else me_emit_u64(me, sec, 0);
    me_emit_ptr(me, sec, "__objc_empty_cache");
    me_emit_u64(me, sec, 0);
    const size_t at = me->secs[sec].len;
    me_emit_ptr(me, sec, objc->data);
    if (me_ok(me)) me->secs[sec].data[at] = 2;              /* added to the address: a class of Swift */
    me_emit_u32(me, sec, (swift ? COUNTED_BY_SWIFT : 0u) | (d->objc_name ? HAS_OBJC_NAME : 0u));
    me_emit_u32(me, sec, 0);                                /* where the address of an object points into it */
    me_emit_u32(me, sec, in->fixed ? in->size : 0);
    me_emit_u16(me, sec, in->fixed ? (uint16_t)(in->align - 1u) : 0);
    me_emit_u16(me, sec, 0);
    me_emit_u32(me, sec, FULL_BEFORE + m->end);                     /* the metadata as a whole, and where its address points */
    me_emit_u32(me, sec, FULL_BEFORE);
    me_emit_ptr(me, sec, descriptor);
    if (destroyer) me_emit_ptr(me, sec, destroyer);
    else me_emit_u64(me, sec, 0);
    for (uint32_t i = CLASS_HEADER / 8u; i < m->end / 8u; i++) {
        if (words[i].symbol) me_emit_ptr(me, sec, words[i].symbol);
        else me_emit_u64(me, sec, words[i].value);
    }
    return done(e);
}

/* What the runtime makes the metadata of an instance of. It copies the vtable from the descriptors, and `objc->data`,
 * which holds metaclass, class data and that of the metaclass, behind the metadata. */
static bool emit_pattern(RtEmit *e, const RtDecl *d, const RtObjcParts *objc) {
    enum { METACLASS_WORDS = 5, DATA_WORDS = 9, HAS_MORE_WORDS = 1 };
    const char *sym = rt_symbol(e, d, RT_SYM_PATTERN), *make = rt_symbol(e, d, RT_SYM_INSTANTIATION);
    const char *complete = rt_symbol(e, d, RT_SYM_COMPLETION), *cache = rt_symbol(e, d, RT_SYM_CACHE);
    const char *end = d->deinit_symbol ? d->deinit_symbol : rt_symbol(e, d, RT_SYM_DEALLOC), *destroyer;
    if (!sym || !make || !complete || !cache || !end || !rt_field_destroyer(e, d, &destroyer)) return false;
    Rec r = begin(e, e->mod->secs.text_const, 3, sym, LINK_LOCAL);
    put_ref(&r, make, 0);
    put_ref(&r, complete, 0);
    put32(&r, HAS_MORE_WORDS);
    put_ref(&r, end, 0);
    put_ref(&r, destroyer, 0);
    put32(&r, rt_counted_by_swift(d) ? COUNTED_BY_SWIFT : 0u);
    put16(&r, METACLASS_WORDS);                             /* where in it the class data is */
    put16(&r, 0);                                           /* the metaclass */
    put16(&r, METACLASS_WORDS + DATA_WORDS);                /* and the data of that */
    put16(&r, 0);
    put_ref(&r, objc->data, 0);
    put16(&r, 0);
    put16(&r, METACLASS_WORDS + 2u * DATA_WORDS);
    rt_reserve(e, cache, 128, 4);
    const Rec code = begin(e, e->mod->secs.text, 2, make, LINK_LOCAL);
    me_emit_b(code.me, code.sec, "_swift_allocateGenericClassMetadata");
    rt_wrote(e, make, code.start);
    return done(e);
}

/* The runtime writes there where the part of the class begins in its metadata, and how large the whole is. */
static bool reserve_bounds(RtEmit *e, const RtDecl *d, const RtClassMembers *m) {
    enum { BOUNDS = 16 };
    if (m->fixed) return true;
    const Link link = rt_link_of(e, d);
    const int sec = link == LINK_LOCAL ? e->mod->secs.bss : me_sec(&e->mod->me, "__DATA", "__common", 3, S_ZEROFILL);
    begin(e, sec, 3, m->base, link);
    me_emit(&e->mod->me, sec, NULL, BOUNDS);
    return done(e);
}

static bool emit_generic(RtEmit *e, const RtDecl *d, const char *descriptor, const RtClassMembers *m, const RtObjcParts *objc) {
    const RtInstance *in = rt_class_instance(e, d);
    return in && offset_variables(e, d, in) && reserve_bounds(e, d, m) && emit_descriptor(e, d, descriptor, m) && emit_pattern(e, d, objc) &&
           rt_emit_generic_accessor(e, d);
}

/* Objective-C may meet the class before Swift does: it calls this one and gets the completed class. */
static bool emit_update(RtEmit *e, const RtDecl *d, const char *accessor) {
    const char *sym = rt_symbol(e, d, RT_SYM_UPDATE);
    if (!sym) return false;
    const Rec code = begin(e, e->mod->secs.text, 2, sym, LINK_LOCAL);
    me_emit_u32(code.me, code.sec, me_movz_x(0, 0));        /* wait until it is complete */
    me_emit_b(code.me, code.sec, accessor);
    rt_wrote(e, sym, code.start);
    return done(e);
}

/* A class that the runtime makes is not in the list of classes. Objective-C finds it through this record, which it
 * takes for a class: `isa` is 1, and then comes the function to call. */
static bool emit_stub(RtEmit *e, const RtDecl *d, RtClassForm form) {
    enum { STUB_ISA = 1 };
    const char *sym = rt_symbol(e, d, RT_SYM_STUB), *update = rt_symbol(e, d, RT_SYM_UPDATE);
    const char *class_sym = form == RT_CLASS_RESILIENT ? rt_symbol(e, d, RT_SYM_STUB_CLASS) : NULL;
    if (!sym || !update || (form == RT_CLASS_RESILIENT && !class_sym)) return false;
    MeBuilder *me = &e->mod->me;
    const Link link = rt_link_of(e, d);
    begin(e, e->mod->secs.data, 3, sym, LINK_LOCAL);
    me_emit_u64(me, e->mod->secs.data, 0);
    if (class_sym) me_def_here_alt(me, class_sym, e->mod->secs.data, link != LINK_LOCAL, false, link == LINK_HIDDEN);
    me_emit_u64(me, e->mod->secs.data, STUB_ISA);
    me_emit_ptr(me, e->mod->secs.data, update);
    if (rt_counted_by_swift(d)) return done(e);
    const int list = me_sec(me, "__DATA", "__objc_stublist", 3, S_REGULAR | S_ATTR_NO_DEAD_STRIP);
    me_align(me, list, 3);
    const size_t at = me->secs[list].len;
    me_emit_ptr(me, list, sym);
    if (me_ok(me)) me->secs[list].data[at] = STUB_CLASS;    /* added to the address */
    return done(e);
}

/* What the runtime makes the metadata from, for which nobody but the runtime knows the room: it copies the entries of the
 * superclass, and takes those of the class from the descriptor. */
static bool emit_resilient(RtEmit *e, const RtDecl *d, const char *descriptor, const RtClassMembers *m, const RtObjcParts *objc) {
    const RtInstance *in = rt_class_instance(e, d);
    const char *sym = rt_symbol(e, d, RT_SYM_PATTERN), *accessor = rt_symbol(e, d, RT_SYM_ACCESSOR), *destroyer;
    const char *end = d->deinit_symbol ? d->deinit_symbol : rt_symbol(e, d, RT_SYM_DEALLOC);
    if (!in || !sym || !accessor || !end || !rt_field_destroyer(e, d, &destroyer)) return false;
    if (!offset_variables(e, d, in) || !reserve_bounds(e, d, m) || !emit_descriptor(e, d, descriptor, m)) return false;
    Rec r = begin(e, e->mod->secs.text_const, 3, sym, LINK_LOCAL);
    put32(&r, 0);                                           /* no function of its own to make room */
    put_ref(&r, end, 0);
    put_ref(&r, destroyer, 0);
    put32(&r, (rt_counted_by_swift(d) ? COUNTED_BY_SWIFT : 0u) | (d->objc_name ? HAS_OBJC_NAME : 0u));
    put_ref(&r, objc->data, 0);
    put_ref(&r, objc->metaclass, 0);
    return done(e) && emit_stub(e, d, RT_CLASS_RESILIENT) && emit_update(e, d, accessor) && rt_emit_singleton_accessor(e, d);
}

bool rt_emit_class(RtEmit *e, const RtDecl *d, const RtObjcParts *objc) {
    const char *sym = rt_symbol(e, d, RT_SYM_DESCRIPTOR), *accessor = rt_symbol(e, d, RT_SYM_ACCESSOR);
    const char *meta = rt_symbol(e, d, RT_SYM_METADATA);
    const bool generic = d->sig.ndepths > 0;
    if (!sym || !accessor || !meta) return false;
    if (d->origin != RT_ORIGIN_FILE) return rt_refuse(e, "'%s' is not declared in this file: its records", d->name);
    if (defined(e, sym)) return true;
    const RtClassMembers *m = rt_class_members(e, d);
    if (!m) return false;
    if (generic) return emit_generic(e, d, sym, m, objc);
    RtClassForm form;
    if (!rt_class_form(e, d, &form)) return false;
    if (form == RT_CLASS_RESILIENT) return emit_resilient(e, d, sym, m, objc);
    if (!emit_descriptor(e, d, sym, m) || !emit_metadata(e, d, sym, m, objc)) return false;
    if (form != RT_CLASS_WHOLE) {
        if (form == RT_CLASS_LINKED && !rt_counted_by_swift(d) && !emit_stub(e, d, form)) return false;
        const bool asked = form == RT_CLASS_UPDATED || !rt_counted_by_swift(d);
        return (!asked || emit_update(e, d, accessor)) && rt_emit_singleton_accessor(e, d);
    }
    /* the Objective-C runtime has to know a class before anyone uses it */
    const int text = e->mod->secs.text;
    MeBuilder *me = &e->mod->me;
    const Rec code = begin(e, text, 2, accessor, rt_link_of(e, d));
    me_emit_u32(me, text, 0xA9BF7BFDu);                     /* stp x29, x30, [sp, #-16]! */
    me_emit_u32(me, text, 0x910003FDu);                     /* mov x29, sp */
    me_emit_adr_sym(me, text, 0, meta);
    me_emit_bl(me, text, "_objc_opt_self");
    me_emit_u32(me, text, me_movz_x(1, 0));                 /* complete */
    me_emit_u32(me, text, 0xA8C17BFDu);                     /* ldp x29, x30, [sp], #16 */
    me_emit_u32(me, text, 0xD65F03C0u);                     /* ret */
    rt_wrote(e, accessor, code.start);
    return done(e);
}
