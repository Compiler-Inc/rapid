#define _POSIX_C_SOURCE 200809L

#include "typecheck_internal.h"

/* Indexes over the types and the global names of a module, so that a lookup does not
 * cost more in a larger module. They are brought up to date by the lookups themselves: code that
 * adds a type or a name does not have to know about them. */

/* The slot of a name, or the free slot where it belongs. */
static TcNameSlot *find_slot(const TcNameIndex *index, StrView name) {
    uint32_t mask = index->cap - 1u;
    for (uint32_t i = sv_hash(name) & mask;; i = (i + 1u) & mask) {
        TcNameSlot *slot = &index->slots[i];
        if (!slot->used || sv_eq(slot->name, name)) return slot;
    }
}

static TcNameSlot *add_slot(TcNameIndex *index, StrView name) {
    if ((index->count + 1u) * 2u > index->cap) {
        TcNameIndex larger = {.cap = index->cap ? index->cap * 2u : 256u, .count = index->count};
        larger.slots = calloc(larger.cap, sizeof(*larger.slots));
        if (!larger.slots) abort();
        for (uint32_t i = 0; i < index->cap; ++i)
            if (index->slots[i].used) *find_slot(&larger, index->slots[i].name) = index->slots[i];
        free(index->slots);
        *index = larger;
    }
    TcNameSlot *slot = find_slot(index, name);
    if (!slot->used) {
        slot->used = true;
        slot->name = name;
        index->count++;
    }
    return slot;
}

/* The first type with this full name after the type `after`, or from the start for TC_NO_INDEX. */
uint32_t tc_next_type_named(const TcContext *ctx, StrView name, uint32_t after) {
    uint32_t best = TC_NO_INDEX;
    for (uint32_t i = tc_first_in_bucket(ctx, name); i; i = ctx->typedefs[i - 1u].next_named)
        if (i - 1u < best && (after == TC_NO_INDEX || i - 1u > after) && sv_eq(ctx->typedefs[i - 1u].name, name))
            best = i - 1u;
    return best;
}

uint32_t tc_first_type_named(const TcContext *ctx, StrView name) {
    return tc_next_type_named(ctx, name, TC_NO_INDEX);
}

/* Most queries for a global symbol are misses. A length absent for this
 * first byte rules the name out before hashing any of the remaining bytes. */
static uint32_t initial(StrView name) {
    return name.len ? (uint8_t)name.ptr[0] & 63u : 0;
}

static void index_symbols(TcIndexes *ix, const TcScope *scope) {
    /* Usually names were added since. A guard statement also hides some for a while, and then
     * the last known one is no longer in the list and the index starts over. */
    uint32_t added = 0;
    TcSymbol *known = scope->syms;
    for (; known && known != ix->newest; known = known->next) ++added;
    if (!known && ix->symbols.cap) {
        memset(ix->symbols.slots, 0, ix->symbols.cap * sizeof(*ix->symbols.slots));
        memset(ix->symbol_lengths, 0, sizeof(ix->symbol_lengths));
        ix->symbols.count = 0;
    }
    TcSymbol *small[16], **order = added <= 16u ? small : malloc(added * sizeof(*order));
    if (!order) abort();
    TcSymbol *sym = scope->syms;
    for (uint32_t i = 0; i < added; ++i, sym = sym->next) order[i] = sym;
    while (added) {
        sym = order[--added];
        ix->symbol_lengths[initial(sym->name)] |= UINT64_C(1) << (sym->name.len & 63u);
        TcNameSlot *slot = add_slot(&ix->symbols, sym->name);
        sym->next_same_name = slot->newest_symbol;
        slot->newest_symbol = sym;
    }
    if (order != small) free(order);
    ix->newest = scope->syms;
}

/* The newest symbol of a scope with this name, or NULL. Only the global
 * scope is large enough to need an index. */
TcSymbol *tc_first_symbol_named(const TcContext *ctx, const TcScope *scope, StrView name) {
    if (scope != &ctx->global_scope) {
        TcSymbol *sym = scope->syms;
        while (sym && (!sv_eq(sym->name, name) || (scope->is_later && (sym->kind != TC_SYM_VAR || sym->is_guard))))
            sym = sym->next;
        return sym;
    }
    TcIndexes *ix = ctx->indexes;
    if (ix->newest != scope->syms) index_symbols(ix, scope);
    if (!(ix->symbol_lengths[initial(name)] & (UINT64_C(1) << (name.len & 63u)))) return NULL;
    return find_slot(&ix->symbols, name)->newest_symbol;
}

TcSymbol *tc_next_symbol_named(const TcContext *ctx, const TcScope *scope, const TcSymbol *sym) {
    if (scope == &ctx->global_scope) return sym->next_same_name;
    TcSymbol *next = sym->next;
    while (next && (!sv_eq(next->name, sym->name) || (scope->is_later && (next->kind != TC_SYM_VAR || next->is_guard))))
        next = next->next;
    return next;
}

/* Extensions all over a module can add hundreds of members to one type. `first` and `last` are
 * found by name, `next` leads from a member to the next one with its name; all plus 1. */
struct TcMemberNames {
    struct { uint32_t first, last; } *slots;
    uint32_t *next;
    uint32_t cap, count;           /* members indexed so far */
};

static uint32_t member_name_slot(const TcTypeDef *td, StrView name) {
    const struct TcMemberNames *ix = td->member_names;
    uint32_t i = sv_hash(name) & (ix->cap - 1u);
    while (ix->slots[i].first && !sv_eq(td->members[ix->slots[i].first - 1u].name, name)) i = (i + 1u) & (ix->cap - 1u);
    return i;
}

/* The first member with this name at or after `from`, in the order of their declarations.
 * `from` is 0 or follows an earlier answer for the same name. Pointers to members stay valid. */
uint32_t tc_next_member_named(TcTypeDef *td, StrView name, uint32_t from) {
    if (td->member_count < 16u) {
        for (uint32_t i = from; i < td->member_count; ++i)
            if (sv_eq(td->members[i].name, name)) return i;
        return TC_NO_INDEX;
    }
    struct TcMemberNames *ix = td->member_names;
    if (!ix) ix = td->member_names = calloc(1, sizeof(*ix));
    if (!ix) abort();
    if (ix->cap < td->member_count * 2u) {
        free(ix->slots);
        ix->count = 0;
        ix->cap = ix->cap ? ix->cap : 32u;
        while (ix->cap < td->member_count * 2u) ix->cap *= 2u;
        ix->slots = calloc(ix->cap, sizeof(*ix->slots));
        ix->next = realloc(ix->next, ix->cap / 2u * sizeof(*ix->next));
        if (!ix->slots || !ix->next) abort();
    }
    for (; ix->count < td->member_count; ++ix->count) {
        uint32_t at = member_name_slot(td, td->members[ix->count].name);
        ix->next[ix->count] = 0;
        if (ix->slots[at].first) ix->next[ix->slots[at].last - 1u] = ix->count + 1u;
        else ix->slots[at].first = ix->count + 1u;
        ix->slots[at].last = ix->count + 1u;
    }
    uint32_t found = from ? ix->next[from - 1u] : ix->slots[member_name_slot(td, name)].first;
    return found ? found - 1u : TC_NO_INDEX;
}

void tc_free_member_names(TcTypeDef *td) {
    if (!td->member_names) return;
    free(td->member_names->slots);
    free(td->member_names->next);
    free(td->member_names);
    td->member_names = NULL;
}

/* The type made for an entry of a library table. `table` tells the tables apart. */
uint32_t tc_type_of_entry(const TcContext *ctx, TcTableKind table, uint32_t entry) {
    const TcEntryIndex *index = &ctx->indexes->entries[table];
    return entry < index->cap && index->types[entry] ? index->types[entry] - 1u : TC_NO_INDEX;
}

void tc_set_type_of_entry(TcContext *ctx, TcTableKind table, uint32_t entry, uint32_t type) {
    if (entry == TC_NO_INDEX) return;
    TcEntryIndex *index = &ctx->indexes->entries[table];
    if (entry >= index->cap) {
        uint32_t cap = index->cap ? index->cap : 1024u;
        while (cap <= entry) cap *= 2u;
        uint32_t *types = realloc(index->types, cap * sizeof(*types));
        if (!types) abort();
        memset(types + index->cap, 0, (cap - index->cap) * sizeof(*types));
        index->types = types;
        index->cap = cap;
    }
    /* The first type wins, as in a search from the start of the list. */
    if (!index->types[entry] || index->types[entry] > type + 1u) index->types[entry] = type + 1u;
}

static uint64_t mix(uint64_t h, uint64_t v) {
    h = (h ^ v) * 0x9E3779B97F4A7C15u;
    return h ^ (h >> 29);
}

static uint64_t mix_name(uint64_t h, StrView name) {
    for (uint32_t i = 0; i < name.len; ++i) h = (h ^ (unsigned char)name.ptr[i]) * 1099511628211u;
    return mix(h, name.len);
}

/* A search of the library for a name it does not have visits every import, and
 * most names of a program are not in the library. The answer holds for the
 * imports known at the time. */
uint64_t tc_miss_key(const TcContext *ctx, StrView module, StrView outer, StrView name) {
    uint64_t key = mix_name(mix_name(mix_name(mix(1469598103934665603u, tc_import_key(ctx)), module), outer), name);
    return key ? key : 1u;
}

bool tc_is_miss(const TcContext *ctx, uint64_t key) {
    const TcIndexes *ix = ctx->indexes;
    if (!ix->miss_cap) return false;
    uint32_t i = (uint32_t)key & (ix->miss_cap - 1u);
    while (ix->misses[i] && ix->misses[i] != key) i = (i + 1u) & (ix->miss_cap - 1u);
    return ix->misses[i] == key;
}

static void insert_miss(uint64_t *slots, uint32_t cap, uint64_t key) {
    uint32_t i = (uint32_t)key & (cap - 1u);
    while (slots[i] && slots[i] != key) i = (i + 1u) & (cap - 1u);
    slots[i] = key;
}

void tc_add_miss(TcContext *ctx, uint64_t key) {
    TcIndexes *ix = ctx->indexes;
    if (tc_is_miss(ctx, key)) return;
    if ((ix->miss_count + 1u) * 2u > ix->miss_cap) {
        uint32_t cap = ix->miss_cap ? ix->miss_cap * 2u : 1024u;
        uint64_t *slots = calloc(cap, sizeof(*slots));
        if (!slots) abort();
        for (uint32_t i = 0; i < ix->miss_cap; ++i)
            if (ix->misses[i]) insert_miss(slots, cap, ix->misses[i]);
        free(ix->misses);
        ix->misses = slots;
        ix->miss_cap = cap;
    }
    insert_miss(ix->misses, ix->miss_cap, key);
    ++ix->miss_count;
}

/* The parts of a type are shared already, so comparing one level is enough. */
static uint64_t type_hash(const TcType *t) {
    uint64_t h = mix(mix((uint64_t)t->kind + 1u, t->exist * 2u + t->implicit_unwrap), (uint64_t)(uintptr_t)t->opaque);
    switch (t->kind) {
        case TC_TY_PRIM: return mix(h, (uint64_t)t->as.prim);
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: case TC_TY_METATYPE:
            return mix(h, (uint64_t)(uintptr_t)t->as.inner);
        case TC_TY_DICT:
            return mix(mix(h, (uint64_t)(uintptr_t)t->as.dict.key), (uint64_t)(uintptr_t)t->as.dict.val);
        case TC_TY_GEN_PARAM: return mix(h, t->as.gen_param.id);
        case TC_TY_NOMINAL:
            h = mix_name(mix_name(mix(h, t->as.nominal.type_def_idx), t->as.nominal.name), t->as.nominal.module);
            for (uint32_t i = 0; i < t->as.nominal.type_arg_count; ++i)
                h = mix(h, (uint64_t)(uintptr_t)t->as.nominal.type_args[i]);
            return h;
        default: return h;
    }
}

static bool same_type(const TcType *a, const TcType *b) {
    if (a->kind != b->kind || a->exist != b->exist || a->implicit_unwrap != b->implicit_unwrap || a->opaque != b->opaque)
        return false;
    switch (a->kind) {
        case TC_TY_PRIM: return a->as.prim == b->as.prim;
        case TC_TY_OPTIONAL: case TC_TY_ARRAY: case TC_TY_SET: case TC_TY_METATYPE: return a->as.inner == b->as.inner;
        case TC_TY_DICT: return a->as.dict.key == b->as.dict.key && a->as.dict.val == b->as.dict.val;
        case TC_TY_GEN_PARAM: return a->as.gen_param.id == b->as.gen_param.id && sv_eq(a->as.gen_param.name, b->as.gen_param.name);
        case TC_TY_NOMINAL:
            return a->as.nominal.type_def_idx == b->as.nominal.type_def_idx &&
                   a->as.nominal.type_arg_count == b->as.nominal.type_arg_count &&
                   a->as.nominal.sendable_keypath == b->as.nominal.sendable_keypath &&
                   !a->as.nominal.type_args == !b->as.nominal.type_args &&
                   sv_eq(a->as.nominal.name, b->as.nominal.name) && sv_eq(a->as.nominal.module, b->as.nominal.module) &&
                   (!a->as.nominal.type_args || !a->as.nominal.type_arg_count ||
                    !memcmp(a->as.nominal.type_args, b->as.nominal.type_args,
                            a->as.nominal.type_arg_count * sizeof(TcType *)));
        default: return true;
    }
}

TcType *tc_own(TcContext *ctx, const TcType *type) {
    TcType *own = ARENA_ALLOC(&ctx->arena, TcType);
    *own = *type;
    own->closed = false;
    own->shape = 0;
    return own;
}

static void grow_types(TcIndexes *ix) {
    if ((ix->type_count + 1u) * 2u > ix->type_cap) {
        uint32_t cap = ix->type_cap ? ix->type_cap * 2u : 4096u;
        TcType **slots = calloc(cap, sizeof(*slots));
        if (!slots) abort();
        for (uint32_t i = 0; i < ix->type_cap; ++i) {
            if (!ix->types[i]) continue;
            uint32_t at = (uint32_t)type_hash(ix->types[i]) & (cap - 1u);
            while (slots[at]) at = (at + 1u) & (cap - 1u);
            slots[at] = ix->types[i];
        }
        free(ix->types);
        ix->types = slots;
        ix->type_cap = cap;
    }
}

/* The declaration of a type that was named before it was read. The type keeps its identity, so
 * the table has to find it by its new contents too. */
void tc_bind_nominal(TcContext *ctx, TcType *type, uint32_t tid) {
    TcIndexes *ix = ctx->indexes;
    type->as.nominal.type_def_idx = tid;
    if (type->shape) tc_note_shape(ctx, type);
    grow_types(ix);
    uint32_t at = (uint32_t)type_hash(type) & (ix->type_cap - 1u);
    for (; ix->types[at]; at = (at + 1u) & (ix->type_cap - 1u))
        if (same_type(ix->types[at], type)) return;
    ++ix->type_count;
    ix->types[at] = type;
}

TcType *tc_intern(TcContext *ctx, const TcType *type) {
    TcIndexes *ix = ctx->indexes;
    grow_types(ix);
    uint32_t at = (uint32_t)type_hash(type) & (ix->type_cap - 1u);
    for (; ix->types[at]; at = (at + 1u) & (ix->type_cap - 1u))
        if (same_type(ix->types[at], type)) return ix->types[at];
    TcType *made = tc_own(ctx, type);
    if (made->kind == TC_TY_GEN_PARAM) {
        made->as.gen_param.name = arena_copy_sv(&ctx->arena, type->as.gen_param.name);
    } else if (made->kind == TC_TY_NOMINAL) {
        made->as.nominal.name = arena_copy_sv(&ctx->arena, type->as.nominal.name);
        made->as.nominal.module = arena_copy_sv(&ctx->arena, type->as.nominal.module);
        if (type->as.nominal.type_args && type->as.nominal.type_arg_count) {
            made->as.nominal.type_args = ARENA_ALLOC_N(&ctx->arena, TcType *, type->as.nominal.type_arg_count);
            memcpy(made->as.nominal.type_args, type->as.nominal.type_args,
                   type->as.nominal.type_arg_count * sizeof(TcType *));
        }
    }
    ++ix->type_count;
    tc_note_shape(ctx, made);
    return ix->types[at] = made;
}

/* The library table holds signatures as text. */
struct TcReadMember {
    const void *entry;
    const TcType *self;
    uint32_t owner, imports;
    TcMemberDef def;
};

static uint32_t member_slot(struct TcReadMember *const *slots, uint32_t cap, const void *entry, uint32_t owner,
                            const TcType *self, uint32_t imports) {
    uint64_t h = mix(mix(mix((uint64_t)(uintptr_t)entry, (uint64_t)(uintptr_t)self), owner), imports);
    uint32_t i = (uint32_t)h & (cap - 1u);
    for (; slots[i]; i = (i + 1u) & (cap - 1u))
        if (slots[i]->entry == entry && slots[i]->self == self && slots[i]->owner == owner && slots[i]->imports == imports)
            break;
    return i;
}

const TcMemberDef *tc_read_member(const TcContext *ctx, const void *entry, uint32_t owner, const TcType *self) {
    const TcIndexes *ix = ctx->indexes;
    if (!ix->member_cap) return NULL;
    const struct TcReadMember *m = ix->members[member_slot(ix->members, ix->member_cap, entry, owner, self, tc_import_key(ctx))];
    return m ? &m->def : NULL;
}

void tc_keep_member(TcContext *ctx, const void *entry, uint32_t owner, const TcType *self, const TcMemberDef *def) {
    TcIndexes *ix = ctx->indexes;
    if ((ix->member_count + 1u) * 2u > ix->member_cap) {
        uint32_t cap = ix->member_cap ? ix->member_cap * 2u : 1024u;
        struct TcReadMember **slots = calloc(cap, sizeof(*slots));
        if (!slots) abort();
        for (uint32_t i = 0; i < ix->member_cap; ++i) {
            struct TcReadMember *m = ix->members[i];
            if (m) slots[member_slot(slots, cap, m->entry, m->owner, m->self, m->imports)] = m;
        }
        free(ix->members);
        ix->members = slots;
        ix->member_cap = cap;
    }
    uint32_t at = member_slot(ix->members, ix->member_cap, entry, owner, self, tc_import_key(ctx));
    if (ix->members[at]) return;
    struct TcReadMember *kept = ARENA_ALLOC(&ctx->arena, struct TcReadMember);
    *kept = (struct TcReadMember){entry, self, owner, tc_import_key(ctx), *def};
    ix->members[at] = kept;
    ++ix->member_count;
}

static uint64_t opaque_base_hash(const TcType *base, StrView member) {
    return mix_name(mix(0x9e3779b97f4a7c15ull, (uint64_t)(uintptr_t)base), member);
}

const TcOpaque *tc_opaque_base_find(const TcContext *ctx, const TcType *base, StrView member) {
    const TcIndexes *ix = ctx->indexes;
    if (!ix->opaque_base_cap) return NULL;
    uint32_t mask = ix->opaque_base_cap - 1u;
    uint32_t i = (uint32_t)opaque_base_hash(base, member) & mask;
    for (const TcOpaque *o; (o = ix->opaque_bases[i]) != NULL; i = (i + 1u) & mask)
        if (o->base == base && sv_eq(o->member, member)) return o;
    return NULL;
}

void tc_opaque_base_insert(TcContext *ctx, const TcOpaque *entry) {
    TcIndexes *ix = ctx->indexes;
    if ((ix->opaque_base_count + 1u) * 2u > ix->opaque_base_cap) {
        uint32_t ncap = ix->opaque_base_cap ? ix->opaque_base_cap * 2u : 256u;
        const TcOpaque **slots = calloc(ncap, sizeof(*slots));
        if (!slots) abort();
        for (uint32_t i = 0; i < ix->opaque_base_cap; ++i) {
            const TcOpaque *o = ix->opaque_bases[i];
            if (!o) continue;
            uint32_t at = (uint32_t)opaque_base_hash(o->base, o->member) & (ncap - 1u);
            while (slots[at]) at = (at + 1u) & (ncap - 1u);
            slots[at] = o;
        }
        free(ix->opaque_bases);
        ix->opaque_bases = slots;
        ix->opaque_base_cap = ncap;
    }
    uint32_t mask = ix->opaque_base_cap - 1u;
    uint32_t i = (uint32_t)opaque_base_hash(entry->base, entry->member) & mask;
    while (ix->opaque_bases[i]) {
        if (ix->opaque_bases[i]->base == entry->base && sv_eq(ix->opaque_bases[i]->member, entry->member)) return;
        i = (i + 1u) & mask;
    }
    ix->opaque_bases[i] = entry;
    ++ix->opaque_base_count;
}

static uint64_t opaque_arg_key_hash(const TcOpaque *place, uint64_t args_hash) {
    return mix((uint64_t)(uintptr_t)place, args_hash);
}

const TcOpaque *tc_opaque_args_find(const TcContext *ctx, const TcOpaque *place,
                                    TcType *const *args, uint32_t count, uint64_t hash) {
    const TcIndexes *ix = ctx->indexes;
    if (!ix->opaque_arg_cap) return NULL;
    uint32_t mask = ix->opaque_arg_cap - 1u;
    uint32_t i = (uint32_t)opaque_arg_key_hash(place, hash) & mask;
    for (const TcOpaque *o; (o = ix->opaque_args[i]) != NULL; i = (i + 1u) & mask) {
        if (o->place == place && o->args_hash == hash && o->arg_count == count &&
            !memcmp(o->args, args, count * sizeof(*args))) return o;
    }
    return NULL;
}

void tc_opaque_args_insert(TcContext *ctx, const TcOpaque *entry) {
    TcIndexes *ix = ctx->indexes;
    if ((ix->opaque_arg_count + 1u) * 2u > ix->opaque_arg_cap) {
        uint32_t ncap = ix->opaque_arg_cap ? ix->opaque_arg_cap * 2u : 256u;
        const TcOpaque **slots = calloc(ncap, sizeof(*slots));
        if (!slots) abort();
        for (uint32_t i = 0; i < ix->opaque_arg_cap; ++i) {
            const TcOpaque *o = ix->opaque_args[i];
            if (!o) continue;
            uint32_t at = (uint32_t)opaque_arg_key_hash(o->place, o->args_hash) & (ncap - 1u);
            while (slots[at]) at = (at + 1u) & (ncap - 1u);
            slots[at] = o;
        }
        free(ix->opaque_args);
        ix->opaque_args = slots;
        ix->opaque_arg_cap = ncap;
    }
    uint32_t mask = ix->opaque_arg_cap - 1u;
    uint32_t i = (uint32_t)opaque_arg_key_hash(entry->place, entry->args_hash) & mask;
    while (ix->opaque_args[i]) {
        const TcOpaque *o = ix->opaque_args[i];
        if (o->place == entry->place && o->args_hash == entry->args_hash && o->arg_count == entry->arg_count &&
            !memcmp(o->args, entry->args, entry->arg_count * sizeof(*entry->args))) return;
        i = (i + 1u) & mask;
    }
    ix->opaque_args[i] = entry;
    ++ix->opaque_arg_count;
}

void tc_free_indexes(TcContext *ctx) {
    if (!ctx->indexes) return;
    free(ctx->indexes->misses);
    free(ctx->indexes->types);
    free(ctx->indexes->members);
    free(ctx->indexes->opaque_bases);
    free(ctx->indexes->opaque_args);
    free(ctx->indexes->symbols.slots);
    for (unsigned i = 0; i < TC_TABLE_COUNT; ++i) free(ctx->indexes->entries[i].types);
    free(ctx->indexes);
    ctx->indexes = NULL;
}
