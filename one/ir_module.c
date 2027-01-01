/*
 * ir_module.c: the module, its functions and globals, and the hash tables of the IR.
 */
#include "ir_priv.h"

/* ---- Tables ---- */

uint64_t ir_hash_bytes(const char *p, uint32_t len) {
    uint64_t h = len + 0x51ED270B0A1F39C1u;
    for (; len >= 8; p += 8, len -= 8) {
        uint64_t word;
        memcpy(&word, p, 8);
        h = ir_hash_mix(h, word);
    }
    uint64_t rest = 0;
    memcpy(&rest, p, len);
    return ir_hash_mix(h, rest);
}

static uint64_t map_hash(const void *a, const void *b, const void *c) {
    return ir_hash_mix(ir_hash_mix((uint64_t)(uintptr_t)a, (uint64_t)(uintptr_t)b), (uint64_t)(uintptr_t)c);
}

static IrMapSlot *map_find(const IrMap *map, const void *a, const void *b, const void *c) {
    uint32_t at = (uint32_t)map_hash(a, b, c) & (map->cap - 1);
    for (;; at = (at + 1) & (map->cap - 1)) {
        IrMapSlot *s = &map->slots[at];
        if (!s->a || (s->a == a && s->b == b && s->c == c)) return s;
    }
}

uint64_t *ir_map_at(Arena *arena, IrMap *map, const void *a, const void *b, const void *c) {
    if (map->count * 2 >= map->cap) {
        IrMap bigger = {NULL, map->count, map->cap ? map->cap * 2 : 64};
        bigger.slots = ONE_NEW_N(arena, IrMapSlot, bigger.cap);
        for (uint32_t i = 0; i < map->cap; i++) {
            const IrMapSlot *s = &map->slots[i];
            if (s->a) *map_find(&bigger, s->a, s->b, s->c) = *s;
        }
        *map = bigger;
    }
    IrMapSlot *s = map_find(map, a, b, c);
    if (!s->a) {
        *s = (IrMapSlot){a, b, c, 0};
        map->count++;
    }
    return &s->value;
}

/* ---- Symbols ---- */

static uint32_t name_place(const struct IrNames *n, const char *symbol, uint64_t hash) {
    uint32_t at = (uint32_t)hash & (n->cap - 1);
    while (n->slots[at].symbol && (n->slots[at].hash != hash || strcmp(n->slots[at].symbol, symbol) != 0)) {
        at = (at + 1) & (n->cap - 1);
    }
    return at;
}

static void grow_names(Arena *arena, struct IrNames *n) {
    struct IrNames old = *n;
    n->cap = old.cap ? old.cap * 2 : 64;
    n->slots = one_alloc(arena, sizeof(*n->slots) * n->cap);
    for (uint32_t i = 0; i < old.cap; i++) {
        if (old.slots[i].symbol) n->slots[name_place(n, old.slots[i].symbol, old.slots[i].hash)] = old.slots[i];
    }
}

/* Index of the slot for that symbol, made if it is new. */
static uint32_t name_slot(IrModule *m, const char *symbol) {
    struct IrNames *n = m->names;
    if (n->count * 2 >= n->cap) grow_names(m->cx->arena, n);
    uint64_t hash = ir_hash_bytes(symbol, (uint32_t)strlen(symbol));
    uint32_t at = name_place(n, symbol, hash);
    if (!n->slots[at].symbol) {
        n->slots[at].symbol = one_printf(m->cx->arena, "%s", symbol);
        n->slots[at].hash = hash;
        n->count++;
    }
    return at;
}

IrModule *ir_module_new(OneCx *cx) {
    IrModule *m = ONE_NEW(cx->arena, IrModule);
    m->cx = cx;
    m->names = ONE_NEW(cx->arena, struct IrNames);
    return m;
}

static bool is_external(IrLinkage linkage) { return linkage == IR_EXTERNAL || linkage == IR_EXTERNAL_WEAK; }

IrFunc *ir_func(IrModule *m, const char *symbol, IrLinkage linkage, const IrSig *sig, const Dcl *decl) {
    OneCx *cx = m->cx;
    uint32_t at = name_slot(m, symbol);
    IrFunc *f = m->names->slots[at].func;
    if (m->names->slots[at].global) {
        one_refuse(cx, ONE_LOWER, ONE_WHY_BUG, ONE_CAP_BASE, one_no_loc(), "a function has the symbol of a global");
        return NULL;
    }
    if (!f) {
        f = ONE_NEW(cx->arena, IrFunc);
        f->symbol = m->names->slots[at].symbol;
        f->linkage = linkage;
        f->sig = sig;
        f->generics = sig->generics;
        f->decl = decl;
        f->file = decl ? decl->file : cx->file;
        f->is_declaration = true;
        f->module = m;
        f->id = m->funcs.count;
        *ONE_PUSH(cx->arena, &m->funcs) = f;
        m->names->slots[at].func = f;
        return f;
    }
    if (f->sig != sig) {
        one_refuse(cx, ONE_LOWER, ONE_WHY_BUG, ONE_CAP_BASE, one_no_loc(), "one symbol has two signatures");
        return NULL;
    }
    /* Used first and defined later. */
    if (f->is_declaration && is_external(f->linkage)) f->linkage = linkage;
    if (!f->decl && decl) {
        f->decl = decl;
        f->file = decl->file;
    }
    return f;
}

IrFunc *ir_find_func(IrModule *m, const char *symbol) {
    const struct IrNames *n = m->names;
    if (!n->cap) return NULL;
    return n->slots[name_place(n, symbol, ir_hash_bytes(symbol, (uint32_t)strlen(symbol)))].func;
}

IrGlobal *ir_find_global(IrModule *m, const char *symbol) {
    const struct IrNames *n = m->names;
    if (!n->cap) return NULL;
    return n->slots[name_place(n, symbol, ir_hash_bytes(symbol, (uint32_t)strlen(symbol)))].global;
}

IrGlobal *ir_global(IrModule *m, const char *symbol, IrLinkage linkage, const Ty *ty, const Dcl *decl) {
    OneCx *cx = m->cx;
    uint32_t at = name_slot(m, symbol);
    IrGlobal *g = m->names->slots[at].global;
    if (m->names->slots[at].func) {
        one_refuse(cx, ONE_LOWER, ONE_WHY_BUG, ONE_CAP_GLOBALS, one_no_loc(), "a global has the symbol of a function");
        return NULL;
    }
    if (!g) {
        g = ONE_NEW(cx->arena, IrGlobal);
        g->symbol = m->names->slots[at].symbol;
        g->file = decl && decl->file != ONE_NO_FILE ? decl->file : cx->file;
        g->linkage = linkage;
        g->ty = ty;
        g->decl = decl;
        g->is_declaration = is_external(linkage);
        g->id = m->globals.count;
        *ONE_PUSH(cx->arena, &m->globals) = g;
        m->names->slots[at].global = g;
        return g;
    }
    if (g->ty != ty) {
        one_refuse(cx, ONE_LOWER, ONE_WHY_BUG, ONE_CAP_GLOBALS, one_no_loc(), "one global has two types");
        return NULL;
    }
    if (is_external(g->linkage) && !is_external(linkage)) {
        g->linkage = linkage;
        g->file = cx->file;
        g->is_declaration = false;
    }
    if (!g->decl) g->decl = decl;
    return g;
}

/* Optimized bodies may share a cache within an object. Each copy can
 * start empty, unlike source storage or the token for a lazy initializer. */
IrGlobal *ir_cache_word(IrModule *m, const char *symbol) {
    const Ty *word = ty_builtin(m->cx, "Word");
    IrGlobal *g = word ? ir_global(m, symbol, IR_PRIVATE, word, NULL) : NULL;
    if (g) g->per_object = true;
    return g;
}

/* The driver forks workers after preparing the IR. Each worker emits its
 * partitions serially. Reusing the value graph preserves the identity of
 * function and global references, including those in data and key paths.
 * Late requests and fresh name slots live only as long as this object. */
IrModule *ir_partition_begin(OneCx *cx, IrModule *whole, const bool *local, const bool *storage, IrPartition *save) {
    IrModule *m = ir_module_new(cx);
    m->specs_closed = true;
    save->whole = whole;
    save->funcs = ONE_NEW_N(cx->arena, IrFunc, whole->funcs.count + 1u);
    save->globals = ONE_NEW_N(cx->arena, IrGlobal, whole->globals.count + 1u);
    for (uint32_t i = 0; i < whole->funcs.count; ++i) {
        IrFunc *f = whole->funcs.items[i];
        save->funcs[i] = *f;
        f->module = m;
        if (!local[i] && !f->is_declaration) {
            /* A late witness request can give this declaration a fresh raw body.
             * Keep the symbol and calling convention, but no stage, numbering or
             * scope storage from the other partition's canonical body. */
            *f = (IrFunc){.symbol = f->symbol, .linkage = IR_EXTERNAL, .sig = f->sig, .generics = f->generics,
                          .decl = f->decl, .entry = f->entry, .file = f->file, .loc = f->loc, .end = f->end,
                          .is_declaration = true, .is_thunk = f->is_thunk, .is_transparent = f->is_transparent,
                          .is_dynamic_replaceable = f->is_dynamic_replaceable, .is_autoclosure = f->is_autoclosure,
                          .module = m, .id = i, .context = f->context};
        }
        *ONE_PUSH(cx->arena, &m->funcs) = f;
        const uint32_t slot = name_slot(m, f->symbol);
        m->names->slots[slot].func = f;
    }
    for (uint32_t i = 0; i < whole->globals.count; ++i) {
        IrGlobal *g = whole->globals.items[i];
        save->globals[i] = *g;
        if (!storage[i] && !g->is_declaration) {
            g->linkage = IR_EXTERNAL;
            g->is_declaration = true;
        }
        *ONE_PUSH(cx->arena, &m->globals) = g;
        const uint32_t slot = name_slot(m, g->symbol);
        m->names->slots[slot].global = g;
    }
    for (uint32_t i = 0; i < whole->keypaths.count; ++i)
        *ONE_PUSH(cx->arena, &m->keypaths) = whole->keypaths.items[i];
    return m;
}

void ir_partition_end(IrPartition *save) {
    IrModule *m = save->whole;
    for (uint32_t i = 0; i < m->funcs.count; ++i) *m->funcs.items[i] = save->funcs[i];
    for (uint32_t i = 0; i < m->globals.count; ++i) *m->globals.items[i] = save->globals[i];
}

/* ---- Key path patterns ---- */

static const void *copied(Arena *arena, const void *items, uint32_t count, size_t size) {
    if (!count) return NULL;
    void *copy = one_alloc(arena, count * size);
    memcpy(copy, items, count * size);
    return copy;
}

uint32_t ir_add_keypath(IrModule *m, const IrKeyPath *kp) {
    Arena *arena = m->cx->arena;
    IrKeyPath *copy = ONE_NEW(arena, IrKeyPath);
    *copy = *kp;
    IrKeyPathPart *parts = ONE_NEW_N(arena, IrKeyPathPart, kp->part_count ? kp->part_count : 1);
    for (uint32_t i = 0; i < kp->part_count; i++) {
        parts[i] = kp->parts[i];
        parts[i].arg_types = copied(arena, parts[i].arg_types, parts[i].arg_count, sizeof(Ty *));
        if (parts[i].hashable) parts[i].hashable = copied(arena, parts[i].hashable, parts[i].arg_count, sizeof(Conf *));
    }
    copy->parts = parts;
    *ONE_PUSH(arena, &m->keypaths) = copy;
    return m->keypaths.count - 1;
}

/* ---- Key paths ---- */

static const Conf *hashable(const IrKeyPathPart *p, uint32_t i) { return p->hashable ? p->hashable[i] : NULL; }

static bool same_part(const IrKeyPathPart *a, const IrKeyPathPart *b) {
    if (a->kind != b->kind || a->decl != b->decl || a->subs != b->subs || a->ty != b->ty || a->index != b->index ||
        a->arg_count != b->arg_count) {
        return false;
    }
    for (uint32_t i = 0; i < a->arg_count; i++) {
        if (a->arg_types[i] != b->arg_types[i] || hashable(a, i) != hashable(b, i)) return false;
    }
    return true;
}

bool ir_keypath_same(const IrKeyPath *a, const IrKeyPath *b) {
    if (a == b) return true;
    if (a->generics != b->generics || a->root != b->root || a->value != b->value || a->part_count != b->part_count) {
        return false;
    }
    for (uint32_t i = 0; i < a->part_count; i++) if (!same_part(&a->parts[i], &b->parts[i])) return false;
    return true;
}

uint64_t ir_keypath_hash(const IrKeyPath *kp) {
    uint64_t h = ir_hash_mix(map_hash(kp->generics, kp->root, kp->value), kp->part_count);
    for (uint32_t i = 0; i < kp->part_count; i++) {
        const IrKeyPathPart *p = &kp->parts[i];
        h = ir_hash_mix(h, (uint64_t)p->kind << 32 | p->index);
        h = ir_hash_mix(h, map_hash(p->decl, p->subs, p->ty));
        for (uint32_t n = 0; n < p->arg_count; n++) h = ir_hash_mix(h, map_hash(p->arg_types[n], hashable(p, n), NULL));
    }
    return h;
}
