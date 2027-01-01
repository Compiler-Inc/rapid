/*
 * pattern_check.c: is a switch exhaustive, and which cases can never run (see pattern.h).
 *
 * Two independent parts, because the stock compiler has two:
 *   Spaces. A space is a set of values. The patterns are subtracted from the space of the subject; what is left
 *   is missing. The order of the subtraction decides the text of the messages.
 *   Dispatch. "will never be executed" follows from the order in which the stock compiler tests the clauses,
 *   not from the spaces, so that order is played through.
 */
#include "pattern.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define MAX_DEPTH 1000u
#ifndef MAX_SUBTRACTIONS         /* a test sets a lower one */
#define MAX_SUBTRACTIONS 200000u /* then the stock compiler gives up */
#endif
#define MAX_STEPS 50000000u      /* then this one gives up */
#define MAX_MISSING 1000000u     /* more missing cases, also overlapping ones, are not listed one by one */
#ifndef MAX_COMPARISONS
#define MAX_COMPARISONS 1000000000u /* nor are those that need more comparisons to find the overlapping ones */
#endif
#define NO_CASE UINT32_MAX

typedef enum SpaceKind {
    SPACE_EMPTY = 0,
    SPACE_TYPE,    /* all values of a type */
    SPACE_CASE,    /* an enum case or, with case_index NO_CASE, a tuple; subs: its parts */
    SPACE_ANY_OF,  /* union of subs */
    SPACE_BOOL,    /* one value */
    SPACE_UNKNOWN, /* cases that are not known at compile time */
} SpaceKind;

typedef struct Space Space;
struct Space {
    SpaceKind kind;
    PmType type;
    StrView name;        /* TYPE: label of the value; CASE: name of the case */
    const PmElem *elems; /* CASE of an enum: labels of subs */
    const Space **subs;
    uint32_t count;
    uint32_t case_index;
    bool value;    /* BOOL */
    bool optional; /* UNKNOWN: need not be covered */
    /* A quick test: `a` can only be within `b` if b.has holds all bits of a.needs. Not for an UNKNOWN `b`: what
     * has an unknown part is within it. */
    uint64_t needs, has;
};

typedef struct TypeRec {
    PmType type;
    PmTypeInfo info;
    const Space *parts; /* the space of the type split into its cases; NULL until needed */
} TypeRec;

typedef struct Check {
    PmJob *job;
    Arena mem;
    TypeRec **types; /* hash table by pointer */
    size_t type_count, type_cap;
    uint64_t steps;
    uint32_t depth;
    uint32_t subtractions; /* left */
    bool gave_up;
    bool unsure_cast; /* a cast may cover more than assumed */
} Check;

static const Space empty_space = {.kind = SPACE_EMPTY};

static bool failed(const Check *c) {
    return c->job->error || c->gave_up;
}

static void *get_mem(Check *c, size_t count, size_t size, size_t align) {
    void *mem = count > SIZE_MAX / 2 / size ? NULL : arena_alloc_zero(&c->mem, (count ? count : 1) * size, align);
    if (!mem) pm_refuse(c->job, "out of memory");
    return mem;
}
#define NEW_N(c, T, n) ((T *)get_mem((c), (n), sizeof(T), _Alignof(T)))

/* Every recursive function calls enter and leave. */
static bool enter(Check *c) {
    if (failed(c)) return false;
    if (c->depth >= MAX_DEPTH) return pm_refuse(c->job, "patterns or types are nested too deeply");
    if (++c->steps > MAX_STEPS) return pm_refuse(c->job, "the patterns are too complex to check");
    c->depth++;
    return true;
}

static void leave(Check *c) {
    c->depth--;
}

/* ---- Types ---- */

static bool same_type(const Check *c, PmType a, PmType b) {
    const PmTypes *types = c->job->types;
    return a == b || (a && b && types->same && types->same(types->user, a, b));
}

static TypeRec **type_slot(const Check *c, PmType type) {
    size_t mask = c->type_cap - 1;
    size_t i = (size_t)(((uint64_t)(uintptr_t)type * 0x9E3779B97F4A7C15u) >> 20) & mask;
    while (c->types[i] && c->types[i]->type != type) i = (i + 1) & mask;
    return &c->types[i];
}

static bool grow_types(Check *c) {
    if (c->type_count + 1 <= c->type_cap / 2) return true;
    TypeRec **old = c->types;
    size_t old_cap = c->type_cap, cap = old_cap ? old_cap * 2 : 64;
    TypeRec **types = NEW_N(c, TypeRec *, cap);
    if (!types) return false;
    c->types = types;
    c->type_cap = cap;
    for (size_t i = 0; i < old_cap; i++) {
        if (old[i]) *type_slot(c, old[i]->type) = old[i];
    }
    return true;
}

static TypeRec *type_rec(Check *c, PmType type) {
    if (failed(c) || !grow_types(c)) return NULL;
    TypeRec **slot = type_slot(c, type);
    if (*slot) return *slot;
    TypeRec *rec = NEW_N(c, TypeRec, 1);
    if (!rec) return NULL;
    rec->type = type;
    const PmTypes *types = c->job->types;
    if (!type || !types->info(types->user, type, &rec->info)) {
        pm_refuse(c->job, "the type of a matched value is not known");
        return NULL;
    }
    c->type_count++;
    *slot = rec;
    return rec;
}

/* An enum without cases, or a tuple with such an element. */
static bool has_no_values(Check *c, PmType type) {
    if (!enter(c)) return false;
    const TypeRec *rec = type_rec(c, type);
    bool none = rec && rec->info.shape == PM_SHAPE_ENUM && rec->info.case_count == 0 && !rec->info.open;
    if (rec && rec->info.shape == PM_SHAPE_TUPLE) {
        for (uint32_t i = 0; i < rec->info.elem_count && !none; i++) none = has_no_values(c, rec->info.elems[i].type);
    }
    leave(c);
    return none;
}

/* ---- Making spaces ---- */

static uint64_t case_bit(uint32_t index) {
    return (uint64_t)1 << index % 63;
}

/* Bits of the cases of a type that have no payload. */
static uint64_t type_needs(Check *c, PmType type) {
    const TypeRec *rec = type_rec(c, type);
    if (!rec || rec->info.shape == PM_SHAPE_OTHER || rec->info.shape == PM_SHAPE_TUPLE) return 0;
    if (rec->info.shape == PM_SHAPE_BOOL) return case_bit(0) | case_bit(1);
    if (rec->info.shape == PM_SHAPE_OPTIONAL) return case_bit(0);
    uint64_t bits = 0;
    for (uint32_t i = 0; i < rec->info.case_count; i++) {
        const PmCase *one = &rec->info.cases[i];
        if (!one->unavailable && !one->payload_count) bits |= case_bit(i);
    }
    return bits;
}

static uint64_t fold(uint64_t bits, uint32_t width) {
    uint64_t folded = 0;
    for (; bits; bits = width < 64 ? bits >> width : 0) folded |= bits;
    return width < 64 ? folded & (((uint64_t)1 << width) - 1) : folded;
}

/* Every element of a tuple gets the same number of bits. */
static void set_tuple_bits(Space *space) {
    if (space->count == 0 || space->count > 32) {
        space->has = UINT64_MAX;
        return;
    }
    uint32_t width = 64 / space->count;
    for (uint32_t i = 0; i < space->count; i++) {
        space->needs |= fold(space->subs[i]->needs, width) << (i * width);
        space->has |= fold(space->subs[i]->has, width) << (i * width);
    }
}

static void set_bits(Check *c, Space *space) {
    space->needs = space->has = 0;
    if (space->kind == SPACE_TYPE) {
        space->needs = type_needs(c, space->type);
        space->has = UINT64_MAX;
    } else if (space->kind == SPACE_BOOL) {
        space->needs = space->has = case_bit(space->value);
    } else if (space->kind == SPACE_UNKNOWN) {
        space->needs = space->has = (uint64_t)1 << 63;
    } else if (space->kind == SPACE_CASE && space->case_index == NO_CASE) {
        set_tuple_bits(space);
    } else if (space->kind == SPACE_CASE) {
        space->has = case_bit(space->case_index);
        space->needs = space->count ? 0 : space->has; /* with a payload it may be within SPACE_UNKNOWN */
    } else if (space->kind == SPACE_ANY_OF) {
        for (uint32_t i = 0; i < space->count; i++) {
            space->needs |= space->subs[i]->needs;
            space->has |= space->subs[i]->has;
        }
    }
}

static const Space *new_space(Check *c, Space space) {
    Space *made = NEW_N(c, Space, 1);
    if (!made) return &empty_space;
    *made = space;
    set_bits(c, made);
    return made;
}

static const Space *type_space(Check *c, PmType type, StrView label) {
    if (has_no_values(c, type)) return &empty_space;
    return new_space(c, (Space){.kind = SPACE_TYPE, .type = type, .name = label});
}

static const Space *bool_space(Check *c, bool value) {
    return new_space(c, (Space){.kind = SPACE_BOOL, .value = value});
}

/* Keeps `subs`. A case with a part that has no values has none itself. */
static const Space *case_space(Check *c, Space head, const Space **subs, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        if (subs[i]->kind == SPACE_EMPTY) return &empty_space;
    }
    head.kind = SPACE_CASE;
    head.subs = subs;
    head.count = count;
    return new_space(c, head);
}

/* Keeps and changes `subs`. */
static const Space *any_of(Check *c, const Space **subs, uint32_t count) {
    uint32_t kept = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (subs[i]->kind != SPACE_EMPTY) subs[kept++] = subs[i];
    }
    if (kept == 0) return &empty_space;
    if (kept == 1) return subs[0];
    return new_space(c, (Space){.kind = SPACE_ANY_OF, .subs = subs, .count = kept});
}

static const Space *tuple_space(Check *c, PmType type, const PmElem *elems, uint32_t count) {
    const Space **subs = NEW_N(c, const Space *, count);
    if (!subs) return &empty_space;
    for (uint32_t i = 0; i < count; i++) subs[i] = type_space(c, elems[i].type, elems[i].label);
    return case_space(c, (Space){.type = type, .case_index = NO_CASE}, subs, count);
}

static const Space *enum_case_space(Check *c, PmType type, StrView name, uint32_t index, const PmElem *payload,
                                    uint32_t count) {
    const Space **subs = NEW_N(c, const Space *, count);
    if (!subs) return &empty_space;
    for (uint32_t i = 0; i < count; i++) subs[i] = type_space(c, payload[i].type, payload[i].label);
    if (count == 1 && payload[0].label.len == 0 && subs[0]->kind == SPACE_TYPE) {
        /* A single tuple is shown with its elements: `.a((_, _))`. */
        const TypeRec *rec = type_rec(c, payload[0].type);
        if (rec && rec->info.shape == PM_SHAPE_TUPLE) {
            subs[0] = tuple_space(c, payload[0].type, rec->info.elems, rec->info.elem_count);
        }
    }
    Space head = {.type = type, .name = name, .elems = payload, .case_index = index};
    return case_space(c, head, subs, count);
}

static const Space *split_optional(Check *c, const TypeRec *rec) {
    const Space **subs = NEW_N(c, const Space *, 2);
    PmElem *wrapped = NEW_N(c, PmElem, 1);
    if (!subs || !wrapped) return NULL;
    wrapped->type = rec->info.wrapped;
    subs[0] = enum_case_space(c, rec->type, sv_from_cstr("none"), 0, NULL, 0);
    subs[1] = enum_case_space(c, rec->type, sv_from_cstr("some"), 1, wrapped, 1);
    return any_of(c, subs, 2);
}

static const Space *split_enum(Check *c, const TypeRec *rec) {
    const PmTypeInfo *info = &rec->info;
    const Space **subs = NEW_N(c, const Space *, (size_t)info->case_count + 1);
    if (!subs) return NULL;
    for (uint32_t i = 0; i < info->case_count; i++) {
        const PmCase *one = &info->cases[i];
        subs[i] = one->unavailable ? &empty_space
                                   : enum_case_space(c, rec->type, one->name, i, one->payload, one->payload_count);
    }
    subs[info->case_count] = new_space(c, (Space){.kind = SPACE_UNKNOWN, .optional = !info->open});
    return any_of(c, subs, info->case_count + 1);
}

/* The cases of a Bool, Optional, tuple or enum; NULL for other types. */
static const Space *split(Check *c, PmType type) {
    TypeRec *rec = type_rec(c, type);
    if (!rec || rec->info.shape == PM_SHAPE_OTHER) return NULL;
    if (rec->parts) return rec->parts;
    if (rec->info.shape == PM_SHAPE_BOOL) {
        const Space **subs = NEW_N(c, const Space *, 2);
        if (!subs) return NULL;
        subs[0] = bool_space(c, true);
        subs[1] = bool_space(c, false);
        rec->parts = any_of(c, subs, 2);
    } else if (rec->info.shape == PM_SHAPE_TUPLE) {
        rec->parts = tuple_space(c, type, rec->info.elems, rec->info.elem_count);
    } else if (rec->info.shape == PM_SHAPE_OPTIONAL) {
        rec->parts = split_optional(c, rec);
    } else {
        rec->parts = split_enum(c, rec);
    }
    return rec->parts;
}

/* ---- Comparing and subtracting ---- */

static bool same_case(const Space *a, const Space *b) {
    return a->case_index == b->case_index && sv_eq(a->name, b->name);
}

static bool equal(Check *c, const Space *a, const Space *b) {
    if (a == b) return true;
    if (a->kind != b->kind || a->count != b->count || !enter(c)) return false;
    bool same = true;
    if (a->kind == SPACE_TYPE) same = same_type(c, a->type, b->type);
    else if (a->kind == SPACE_BOOL) same = a->value == b->value;
    else if (a->kind == SPACE_UNKNOWN) same = a->optional == b->optional;
    else if (a->kind == SPACE_CASE) same = same_case(a, b);
    for (uint32_t i = 0; i < a->count && same; i++) same = equal(c, a->subs[i], b->subs[i]);
    leave(c);
    return same;
}

static bool is_within(Check *c, const Space *a, const Space *b);

static bool within_any(Check *c, const Space *a, const Space *b) {
    for (uint32_t i = 0; i < b->count; i++) {
        if (is_within(c, a, b->subs[i])) return true;
    }
    return false;
}

static bool type_is_within(Check *c, const Space *a, const Space *b) {
    if (b->kind == SPACE_UNKNOWN) return false;
    if (b->kind == SPACE_TYPE && same_type(c, a->type, b->type)) return true;
    if (b->kind == SPACE_ANY_OF && within_any(c, a, b)) return true;
    const Space *parts = split(c, a->type);
    return parts && is_within(c, parts, b);
}

static bool case_is_within(Check *c, const Space *a, const Space *b) {
    if (b->kind == SPACE_UNKNOWN) {
        for (uint32_t i = 0; i < a->count; i++) {
            if (is_within(c, a->subs[i], b)) return true;
        }
        return false;
    }
    if (b->kind != SPACE_CASE || !same_case(a, b)) return false;
    for (uint32_t i = 0; i < a->count && i < b->count; i++) {
        if (!is_within(c, a->subs[i], b->subs[i])) return false;
    }
    return true;
}

static bool is_bool(Check *c, PmType type) {
    const TypeRec *rec = type_rec(c, type);
    return rec && rec->info.shape == PM_SHAPE_BOOL;
}

static bool compare_within(Check *c, const Space *a, const Space *b) {
    if (a->kind == SPACE_EMPTY) return true;
    if (b->kind == SPACE_EMPTY) return false;
    if (a->kind == SPACE_ANY_OF) {
        for (uint32_t i = 0; i < a->count; i++) {
            if (!is_within(c, a->subs[i], b)) return false;
        }
        return true;
    }
    if (a->kind == SPACE_TYPE) return type_is_within(c, a, b);
    if (b->kind == SPACE_TYPE) return a->kind != SPACE_BOOL || is_bool(c, b->type); /* the rest is well typed */
    if (b->kind == SPACE_ANY_OF) return within_any(c, a, b);
    if (a->kind == SPACE_CASE) return case_is_within(c, a, b);
    if (a->kind != b->kind) return false;
    return a->kind == SPACE_BOOL ? a->value == b->value : a->optional || !b->optional;
}

/* Is every value of `a` also in `b`? */
static bool is_within(Check *c, const Space *a, const Space *b) {
    if ((a->needs & ~b->has && b->kind != SPACE_UNKNOWN) || !enter(c)) return false;
    bool within = compare_within(c, a, b);
    leave(c);
    return within;
}

static const Space *subtract(Check *c, const Space *a, const Space *b);

typedef struct List {
    const Space **items;
    size_t count, cap, limit;
    bool too_long;
} List;

static void add_item(Check *c, List *list, const Space *space) {
    if (list->count >= list->limit) {
        list->too_long = true;
        return;
    }
    if (list->count == list->cap) {
        size_t cap = list->cap ? list->cap * 2 : 16;
        const Space **bigger = NEW_N(c, const Space *, cap);
        if (!bigger) return;
        if (list->count) memcpy(bigger, list->items, list->count * sizeof(*bigger));
        list->items = bigger;
        list->cap = cap;
    }
    list->items[list->count++] = space;
}

static bool covered_by_list(Check *c, const List *list, const Space *space) {
    c->steps += list->count / 16;
    for (size_t i = 0; i < list->count; i++) {
        if (is_within(c, space, list->items[i])) return true;
    }
    return false;
}

static void add_uncovered(Check *c, List *list, const Space *space) {
    if (space->kind != SPACE_EMPTY && !covered_by_list(c, list, space)) add_item(c, list, space);
}

static const Space *subtract_from_each(Check *c, const Space *a, const Space *b) {
    List left = {.limit = SIZE_MAX};
    for (uint32_t i = 0; i < a->count && !failed(c); i++) {
        const Space *part = subtract(c, a->subs[i], b);
        if (part->kind != SPACE_ANY_OF) {
            add_uncovered(c, &left, part);
            continue;
        }
        for (uint32_t j = 0; j < part->count; j++) add_uncovered(c, &left, part->subs[j]);
    }
    return left.count > UINT32_MAX ? a : any_of(c, left.items, (uint32_t)left.count);
}

static const Space *with_part(Check *c, const Space *a, uint32_t index, const Space *part) {
    const Space **subs = NEW_N(c, const Space *, a->count);
    if (!subs) return a;
    memcpy(subs, a->subs, a->count * sizeof(*subs));
    subs[index] = part;
    return case_space(c, *a, subs, a->count);
}

/* `(a, b) - (x, y)` is `(a - x, b) | (a, b - y)`. */
static const Space *subtract_case(Check *c, const Space *a, const Space *b) {
    if (!same_case(a, b)) return a;
    if (b->count == 0) return &empty_space;
    const Space **left = NEW_N(c, const Space *, a->count);
    if (!left) return a;
    uint32_t count = 0;
    bool covered = true;
    for (uint32_t i = 0; i < a->count && i < b->count; i++) {
        if (b->subs[i]->kind == SPACE_EMPTY) return a;
        if (!is_within(c, a->subs[i], b->subs[i])) covered = false;
        const Space *part = subtract(c, a->subs[i], b->subs[i]);
        if (failed(c)) return a;
        if (part->kind == SPACE_EMPTY) continue;
        if (equal(c, part, a->subs[i])) return a; /* nothing in common */
        left[count++] = with_part(c, a, i, part);
    }
    return covered ? &empty_space : any_of(c, left, count);
}

static const Space *subtract_unknown(Check *c, const Space *a, const Space *b) {
    if (a->kind == SPACE_UNKNOWN) return b->optional && !a->optional ? a : &empty_space;
    if (a->kind != SPACE_CASE) return a;
    const Space **subs = NEW_N(c, const Space *, a->count);
    if (!subs) return a;
    for (uint32_t i = 0; i < a->count; i++) subs[i] = subtract(c, a->subs[i], b);
    return case_space(c, *a, subs, a->count);
}

/* `parts` without the cases that `b` lists and that have no payload. Large enums need few steps this way, and the
 * count of steps stays that of the stock compiler, which decides when it gives up. */
static const Space *drop_listed_cases(Check *c, const Space *parts, const Space *b) {
    if (parts->kind != SPACE_ANY_OF) return parts;
    const Space **left = NEW_N(c, const Space *, parts->count);
    bool *listed = NEW_N(c, bool, parts->count + 1);
    if (!left || !listed) return parts;
    for (uint32_t i = 0; i < b->count; i++) {
        const Space *one = b->subs[i];
        /* The parts of an enum are its cases in order, without some that have no values. */
        if (one->kind != SPACE_CASE || one->count) continue;
        for (uint32_t j = one->case_index < parts->count ? one->case_index + 1 : parts->count; j-- > 0;) {
            const Space *part = parts->subs[j];
            if (part->kind != SPACE_CASE || !same_case(part, one)) continue;
            listed[j] = part->count == 0;
            break;
        }
    }
    uint32_t count = 0;
    for (uint32_t i = 0; i < parts->count; i++) {
        if (!listed[i]) left[count++] = parts->subs[i];
    }
    return any_of(c, left, count);
}

static const Space *subtract_kinds(Check *c, const Space *a, const Space *b) {
    if (a->kind == SPACE_EMPTY || b->kind == SPACE_EMPTY) return a;
    if (b->kind == SPACE_ANY_OF && a->kind == SPACE_TYPE) {
        const Space *parts = split(c, a->type);
        if (parts) return subtract(c, drop_listed_cases(c, parts, b), b);
    }
    if (b->kind == SPACE_ANY_OF) {
        for (uint32_t i = 0; i < b->count && !failed(c); i++) a = subtract(c, a, b->subs[i]);
        return a;
    }
    if (a->kind == SPACE_ANY_OF) return subtract_from_each(c, a, b);
    if (b->kind == SPACE_UNKNOWN) return subtract_unknown(c, a, b);
    if (a->kind == SPACE_TYPE && b->kind == SPACE_TYPE) return same_type(c, a->type, b->type) ? &empty_space : a;
    if (b->kind == SPACE_TYPE) return &empty_space;
    if (a->kind == SPACE_TYPE) {
        const Space *parts = split(c, a->type);
        return parts ? subtract(c, parts, b) : a;
    }
    if (a->kind != b->kind) return a;
    if (a->kind == SPACE_BOOL) return a->value == b->value ? &empty_space : a;
    return subtract_case(c, a, b);
}

/* The values of `a` that are not in `b`. */
static const Space *subtract(Check *c, const Space *a, const Space *b) {
    if (!enter(c)) return a;
    if (c->subtractions == 0) c->gave_up = true;
    else c->subtractions--;
    const Space *left = failed(c) ? a : subtract_kinds(c, a, b);
    leave(c);
    return left;
}

/* ---- Patterns to spaces ---- */

static PmType unwrap(Check *c, PmType type) {
    const TypeRec *rec = type_rec(c, type);
    return rec && rec->info.shape == PM_SHAPE_OPTIONAL ? rec->info.wrapped : NULL;
}

static uint32_t optional_depth(Check *c, PmType type) {
    uint32_t depth = 0;
    while (depth < MAX_DEPTH && (type = unwrap(c, type)) != NULL) depth++;
    return depth;
}

/* The type a cast pattern covers completely; NULL if it may fail. `is T` on a `T?` looks through the Optional. */
static PmType covered_by_cast(Check *c, const PmPat *pat) {
    if (!pat->cast_type) {
        c->unsure_cast = true;
        return NULL;
    }
    if (same_type(c, pat->type, pat->cast_type)) return pat->type;
    PmType from = pat->type;
    uint32_t have = optional_depth(c, from), want = optional_depth(c, pat->cast_type);
    for (; have > want; have--) from = unwrap(c, from);
    if (failed(c)) return NULL;
    if (same_type(c, from, pat->cast_type)) return from;
    const PmTypes *types = c->job->types;
    if (!types->always_casts) c->unsure_cast = true;
    return types->always_casts && types->always_casts(types->user, from, pat->cast_type) ? from : NULL;
}

static const Space *pattern_space(Check *c, const PmPat *pat);

static const Space *cast_space(Check *c, const PmPat *pat) {
    PmType type = covered_by_cast(c, pat);
    if (!type) return &empty_space;
    const Space *inner = pat->sub_count ? pattern_space(c, pat->subs[0]) : NULL;
    return !inner || inner->kind == SPACE_TYPE ? type_space(c, type, sv_empty()) : inner;
}

static StrView case_name(Check *c, const PmPat *pat) {
    const TypeRec *rec = type_rec(c, pat->type);
    if (!rec) return sv_empty();
    if (rec->info.shape == PM_SHAPE_OPTIONAL && pat->case_index < 2) {
        return sv_from_cstr(pat->case_index ? "some" : "none");
    }
    if (rec->info.shape == PM_SHAPE_ENUM && pat->case_index < rec->info.case_count) {
        return rec->info.cases[pat->case_index].name;
    }
    pm_refuse(c->job, "a pattern names a case that its type does not have");
    return sv_empty();
}

/* The stock compiler sees `.a(_)` and `.a` as `.a(_, _)` if the only payload is a tuple without a label, but not
 * `_?`. This matters only for the warning about a repeated case. NULL if `pat` is no such pattern. */
static const Space *whole_tuple_space(Check *c, const PmPat *pat, Space head) {
    if (pat->kind != PM_PAT_CASE || pat->sub_count != 1 || pat->subs[0]->kind != PM_PAT_ANY) return NULL;
    if (pat->ast && pat->ast->kind == PAT_OPTIONAL) return NULL;
    const TypeRec *outer = type_rec(c, pat->type), *rec = type_rec(c, pat->subs[0]->type);
    if (!outer || !rec || rec->info.shape != PM_SHAPE_TUPLE) return NULL;
    if (outer->info.shape == PM_SHAPE_ENUM && pat->case_index < outer->info.case_count) {
        const PmCase *one = &outer->info.cases[pat->case_index];
        if (one->payload_count != 1 || one->payload[0].label.len) return NULL;
    }
    const Space *tuple = tuple_space(c, rec->type, rec->info.elems, rec->info.elem_count);
    return tuple->kind == SPACE_EMPTY ? tuple : case_space(c, head, tuple->subs, tuple->count);
}

static const Space *parts_space(Check *c, const PmPat *pat) {
    const Space **subs = NEW_N(c, const Space *, pat->sub_count);
    if (!subs) return &empty_space;
    for (uint32_t i = 0; i < pat->sub_count; i++) subs[i] = pattern_space(c, pat->subs[i]);
    Space head = {.type = pat->type, .case_index = NO_CASE};
    if (pat->kind == PM_PAT_CASE) {
        head.name = case_name(c, pat);
        head.case_index = pat->case_index;
    }
    const Space *whole = whole_tuple_space(c, pat, head);
    if (whole) return whole;
    return case_space(c, head, subs, pat->sub_count);
}

/* The values that `pat` matches for certain. */
static const Space *pattern_space(Check *c, const PmPat *pat) {
    if (!enter(c)) return &empty_space;
    const Space *space = &empty_space;
    switch (pat->kind) {
        case PM_PAT_ANY: space = type_space(c, pat->type, sv_empty()); break;
        case PM_PAT_BOOL: space = bool_space(c, pat->case_index != 0); break;
        case PM_PAT_TUPLE:
        case PM_PAT_CASE: space = parts_space(c, pat); break;
        case PM_PAT_IS: space = cast_space(c, pat); break;
        case PM_PAT_EXPR: break;
    }
    leave(c);
    return space;
}

/* ---- Text ---- */

typedef struct Text {
    char *data;
    size_t len, cap;
} Text;

static void add_text(Check *c, Text *text, const char *data, size_t len) {
    if (text->len + len + 1 > text->cap) {
        size_t cap = (text->len + len + 1) * 2;
        char *bigger = NEW_N(c, char, cap);
        if (!bigger) return;
        if (text->len) memcpy(bigger, text->data, text->len);
        text->data = bigger;
        text->cap = cap;
    }
    if (len) memcpy(text->data + text->len, data, len);
    text->len += len;
    text->data[text->len] = '\0';
}

static void add_cstr(Check *c, Text *text, const char *data) {
    add_text(c, text, data, strlen(data));
}

static void show(Check *c, Text *text, const Space *space);

static void show_case(Check *c, Text *text, const Space *space) {
    if (space->case_index != NO_CASE) {
        add_cstr(c, text, ".");
        add_text(c, text, space->name.ptr, space->name.len);
    }
    if (space->count == 0) return;
    add_cstr(c, text, "(");
    for (uint32_t i = 0; i < space->count; i++) {
        if (i) add_cstr(c, text, ", ");
        if (space->elems && space->elems[i].label.len) {
            add_text(c, text, space->elems[i].label.ptr, space->elems[i].label.len);
            add_cstr(c, text, ": ");
        }
        show(c, text, space->subs[i]);
    }
    add_cstr(c, text, ")");
}

static void show(Check *c, Text *text, const Space *space) {
    if (!enter(c)) return;
    if (space->kind == SPACE_CASE) {
        show_case(c, text, space);
    } else if (space->kind == SPACE_BOOL) {
        add_cstr(c, text, space->value ? "true" : "false");
    } else if (space->kind == SPACE_TYPE && space->name.len) {
        add_cstr(c, text, "let ");
        add_text(c, text, space->name.ptr, space->name.len);
    } else {
        add_cstr(c, text, "_");
    }
    leave(c);
}

/* ---- Missing cases ---- */

static void flatten(Check *c, const Space *space, List *out);

/* One case for every combination of the alternatives of its parts; the first part changes fastest. */
static void flatten_case(Check *c, const Space *space, List *out) {
    List *parts = NEW_N(c, List, space->count);
    size_t total = 1;
    for (uint32_t i = 0; parts && i < space->count; i++) {
        parts[i].limit = out->limit;
        flatten(c, space->subs[i], &parts[i]);
        if (parts[i].too_long) out->too_long = true;
        if (failed(c) || out->too_long) return;
        total *= parts[i].count;
        if (total > out->limit) {
            out->too_long = true;
            return;
        }
    }
    for (size_t row = 0; row < total && !failed(c) && !out->too_long; row++) {
        const Space **subs = NEW_N(c, const Space *, space->count);
        if (!subs) return;
        size_t rest = row;
        for (uint32_t i = 0; i < space->count; i++) {
            subs[i] = parts[i].items[rest % parts[i].count];
            rest /= parts[i].count;
        }
        add_item(c, out, case_space(c, *space, subs, space->count));
    }
}

/* Removes unions from inside a space: `(a | b, c)` gives `(a, c)` and `(b, c)`. */
static void flatten(Check *c, const Space *space, List *out) {
    if (!enter(c)) return;
    if (space->kind == SPACE_ANY_OF) {
        for (uint32_t i = 0; i < space->count && !out->too_long; i++) flatten(c, space->subs[i], out);
    } else if (space->kind == SPACE_CASE && space->count) {
        flatten_case(c, space, out);
    } else if (space->kind != SPACE_EMPTY) {
        add_item(c, out, space);
    }
    leave(c);
}

/* Adds `item` unless another one covers it, and drops those that it covers. */
static void add_largest(Check *c, List *list, const Space *item) {
    if (covered_by_list(c, list, item)) return;
    size_t kept = 0;
    for (size_t i = 0; i < list->count; i++) {
        if (!is_within(c, list->items[i], item)) list->items[kept++] = list->items[i];
    }
    list->count = kept;
    add_item(c, list, item);
}

static List list_missing(Check *c, const Space *missing) {
    List list = {.limit = MAX_MISSING};
    uint32_t count = missing->kind == SPACE_ANY_OF ? missing->count : 1;
    size_t left = MAX_MISSING;
    uint64_t comparisons = 0;
    for (uint32_t i = 0; i < count && !list.too_long && !failed(c); i++) {
        List part = {.limit = left};
        flatten(c, missing->kind == SPACE_ANY_OF ? missing->subs[i] : missing, &part);
        list.too_long = part.too_long;
        left -= part.count;
        for (size_t j = 0; j < part.count && !list.too_long && !failed(c); j++) {
            comparisons += list.count;
            if (comparisons > MAX_COMPARISONS) list.too_long = true;
            else add_largest(c, &list, part.items[j]);
        }
    }
    return list;
}

static void note(PmJob *job, SrcLoc loc, const char *message) {
    size_t before = job->diag_count;
    pm_diag(job, loc, false, "%s", message);
    if (job->diag_count > before) job->diags[job->diag_count - 1].is_note = true;
}

/* Is the space missing only because of cases that are not known at compile time? */
static bool only_unknown(Check *c, const Space *space) {
    if (!enter(c)) return false;
    bool unknown = space->kind == SPACE_UNKNOWN;
    if (space->kind == SPACE_CASE) {
        for (uint32_t i = 0; i < space->count && !unknown; i++) unknown = only_unknown(c, space->subs[i]);
    } else if (space->kind == SPACE_ANY_OF) {
        unknown = true;
        for (uint32_t i = 0; i < space->count && unknown; i++) unknown = only_unknown(c, space->subs[i]);
    }
    leave(c);
    return unknown;
}

static void report_only_unknown(Check *c) {
    PmJob *job = c->job;
    const TypeRec *rec = type_rec(c, job->subject_type);
    const char *name = job->types->name ? job->types->name(job->types->user, job->subject_type) : NULL;
    if (!rec) return;
    if (!name) {
        pm_refuse(job, "the type of the switch has no name for a message");
        return;
    }
    bool from_library = rec->info.shape == PM_SHAPE_OPTIONAL || (rec->info.shape == PM_SHAPE_ENUM && rec->info.open);
    pm_diag(job, job->loc, job->swift6,
            "switch covers known cases, but '%s' may have additional unknown values%s%s", name,
            from_library ? ", possibly added in future versions" : "",
            job->swift6 ? "" : "; this is an error in the Swift 6 language mode");
}

static void report_missing(Check *c, const Space *missing, const PmClause *unknown) {
    PmJob *job = c->job;
    List list = list_missing(c, missing);
    if (failed(c)) return;

    if (!unknown && only_unknown(c, missing)) report_only_unknown(c);
    else pm_diag(job, job->loc, !unknown, "switch must be exhaustive");

    for (size_t i = 0; i < list.count && !list.too_long && !failed(c); i++) {
        Text text = {0};
        if (list.items[i]->kind == SPACE_UNKNOWN) {
            add_cstr(c, &text, "handle unknown values using \"@unknown default\"");
        } else {
            add_cstr(c, &text, "add missing case: '");
            show(c, &text, list.items[i]);
            add_cstr(c, &text, "'");
        }
        if (!failed(c)) note(job, job->loc, text.data);
    }
    if (list.count > 1 || list.too_long) note(job, job->loc, "add missing cases");
}

/* For a type whose values cannot be listed, or if the check takes too long. */
static void report_needs_default(PmJob *job, const PmClause *unknown, const char *message) {
    pm_diag(job, job->loc, true, "%s", message);
    if (unknown) note(job, unknown->loc, "remove '@unknown' to handle remaining values");
    else note(job, job->loc, "add a default clause");
}

/* ---- Equal literals ---- */

typedef struct Key {
    StrView text; /* kind and value; ptr NULL: not a literal that can be compared */
    SrcLoc loc;
} Key;

static uint32_t digit_value(char ch) {
    if (ch >= '0' && ch <= '9') return (uint32_t)(ch - '0');
    if (ch >= 'a' && ch <= 'f') return (uint32_t)(ch - 'a') + 10;
    if (ch >= 'A' && ch <= 'F') return (uint32_t)(ch - 'A') + 10;
    return 16;
}

static StrView finish_key(Check *c, const Text *text) {
    return failed(c) ? (StrView){0} : sv_make(text->data, (uint32_t)text->len);
}

/* 128 bits, like the stock compiler; larger numbers are not compared. */
static StrView int_key(Check *c, StrView lit, bool negative) {
    uint64_t high = 0, low = 0;
    uint32_t base = 10, i = 0;
    if (lit.len > 2 && lit.ptr[0] == '0') {
        base = lit.ptr[1] == 'x' ? 16 : lit.ptr[1] == 'o' ? 8 : lit.ptr[1] == 'b' ? 2 : 10;
        if (base != 10) i = 2;
    }
    for (; i < lit.len; i++) {
        if (lit.ptr[i] == '_') continue;
        uint32_t digit = digit_value(lit.ptr[i]);
        if (digit >= base || high > UINT64_MAX / 32) return (StrView){0};
        uint64_t lower = (low & UINT32_MAX) * base + digit;
        uint64_t upper = (low >> 32) * base + (lower >> 32);
        low = (upper << 32) | (lower & UINT32_MAX);
        high = high * base + (upper >> 32);
    }
    char buffer[48];
    snprintf(buffer, sizeof(buffer), "i%s%llx.%llx", negative && (high || low) ? "-" : "", (unsigned long long)high,
             (unsigned long long)low);
    Text text = {0};
    add_cstr(c, &text, buffer);
    return finish_key(c, &text);
}

/* Digits without zeros at either end, and the power of ten of the last digit. */
static StrView decimal_key(Check *c, const char *lit, size_t len, bool negative) {
    char *digits = NEW_N(c, char, len + 1);
    if (!digits) return (StrView){0};
    size_t count = 0, i = 0;
    long power = 0;
    bool fraction = false;
    for (; i < len && lit[i] != 'e' && lit[i] != 'E'; i++) {
        if (lit[i] == '.') fraction = true;
        if (lit[i] < '0' || lit[i] > '9') continue;
        if (fraction) power--;
        if (count || lit[i] != '0') digits[count++] = lit[i];
    }
    if (i < len) {
        bool minus = i + 1 < len && lit[i + 1] == '-';
        long exponent = 0;
        for (i++; i < len; i++) {
            if (lit[i] >= '0' && lit[i] <= '9' && exponent < 1000000) exponent = exponent * 10 + (lit[i] - '0');
        }
        power += minus ? -exponent : exponent;
    }
    while (count && digits[count - 1] == '0') {
        count--;
        power++;
    }
    digits[count] = '\0';
    long magnitude = power + (long)count;
    /* Out of the range of a 128-bit float: infinity or zero. Close to the ends it is left open. */
    if (count && magnitude > 4940) return sv_from_cstr(negative ? "f-inf" : "finf");
    if (count && magnitude < -4970) count = 0;
    else if (count && (magnitude > 4930 || magnitude < -4930)) return (StrView){0};
    char number[32];
    snprintf(number, sizeof(number), "e%ld", count ? power : 0);
    Text text = {0};
    add_cstr(c, &text, negative ? "f-" : "f");
    add_text(c, &text, digits, count);
    add_cstr(c, &text, number);
    return finish_key(c, &text);
}

/* A hexadecimal float whose value a double holds exactly is compared by its decimal digits. */
static StrView float_key(Check *c, StrView lit, bool negative) {
    char *plain = NEW_N(c, char, (size_t)lit.len + 1);
    if (!plain) return (StrView){0};
    size_t len = 0, digits = 0;
    for (uint32_t i = 0; i < lit.len; i++) {
        if (lit.ptr[i] != '_') plain[len++] = lit.ptr[i];
    }
    if (len < 3 || plain[1] != 'x') return decimal_key(c, plain, len, negative);
    for (size_t i = 2; i < len && plain[i] != 'p' && plain[i] != 'P'; i++) digits += plain[i] != '.';
    double value = strtod(plain, NULL);
    if (digits > 13 || (value != 0 && !isnormal(value))) return (StrView){0};
    const size_t room = 1200;
    char *exact = NEW_N(c, char, room);
    if (!exact) return (StrView){0};
    snprintf(exact, room, "%.1100e", value);
    return decimal_key(c, exact, strlen(exact), negative);
}

static void add_utf8(Check *c, Text *text, uint32_t scalar) {
    char out[4];
    size_t len = scalar < 0x80 ? 1 : scalar < 0x800 ? 2 : scalar < 0x10000 ? 3 : 4;
    static const unsigned char lead[] = {0, 0, 0xC0, 0xE0, 0xF0};
    for (size_t i = len; i-- > 1; scalar >>= 6) out[i] = (char)(0x80 | (scalar & 0x3F));
    out[0] = (char)(lead[len] | scalar);
    add_text(c, text, out, len);
}

/* The escape after the backslash and its `#`s. Returns its length, 0 if it is not known. */
static size_t add_escape(Check *c, Text *text, const char *at, size_t len) {
    static const char names[] = "ntr0\\\"'", values[] = "\n\t\r\0\\\"'";
    if (len == 0) return 0;
    const char *known = memchr(names, at[0], sizeof(names) - 1);
    if (known) {
        add_text(c, text, &values[known - names], 1);
        return 1;
    }
    if (at[0] != 'u' || len < 3 || at[1] != '{') return 0;
    uint32_t scalar = 0;
    size_t i = 2;
    for (; i < len && at[i] != '}'; i++) {
        uint32_t digit = digit_value(at[i]);
        if (digit > 15 || scalar > 0x10FFFF) return 0;
        scalar = scalar * 16 + digit;
    }
    if (i >= len || scalar > 0x10FFFF) return 0;
    add_utf8(c, text, scalar);
    return i + 1;
}

/* `lit` is the source with quotes. Multi-line literals are equal only if they are spelled the same. */
static StrView string_key(Check *c, StrView lit) {
    size_t hashes = 0;
    while (hashes < lit.len && lit.ptr[hashes] == '#') hashes++;
    Text text = {0};
    if (lit.len >= 2 * hashes + 6 && memcmp(lit.ptr + hashes, "\"\"\"", 3) == 0) {
        add_cstr(c, &text, "m");
        add_text(c, &text, lit.ptr, lit.len);
        return finish_key(c, &text);
    }
    if (lit.len < 2 * hashes + 2 || lit.ptr[hashes] != '"') return (StrView){0};
    add_cstr(c, &text, "s");
    size_t end = lit.len - hashes - 1;
    for (size_t i = hashes + 1; i < end;) {
        size_t after = i + 1;
        while (after < end && after - i <= hashes && lit.ptr[after] == '#') after++;
        if (lit.ptr[i] != '\\' || after - i <= hashes) {
            add_text(c, &text, &lit.ptr[i++], 1);
            continue;
        }
        size_t used = add_escape(c, &text, &lit.ptr[after], end - after);
        if (!used) return (StrView){0};
        i = after + used;
    }
    return finish_key(c, &text);
}

static StrView literal_key(Check *c, const AstExpr *expr) {
    bool negative = false;
    if (expr->kind == EXPR_PREFIX && sv_eq_cstr(expr->as.op_expr.op, "-") && expr->as.op_expr.rhs) {
        expr = expr->as.op_expr.rhs;
        negative = true;
    }
    if (expr->kind == EXPR_INT) return int_key(c, expr->as.lit, negative);
    if (expr->kind == EXPR_FLOAT) return float_key(c, expr->as.lit, negative);
    if (expr->kind == EXPR_STRING && !negative) return string_key(c, expr->as.lit);
    return (StrView){0};
}

/* ---- Clauses of a switch ---- */

static SrcLoc pattern_loc(const PmClause *clause) {
    return clause->pat->ast ? clause->pat->ast->loc : clause->loc;
}

/* `case 1:`; not `case (1):`, which the stock compiler does not look into. */
static bool is_plain_expr(const PmClause *clause) {
    const PmPat *pat = clause->pat;
    const AstExpr *expr = pat->expr;
    return pat->kind == PM_PAT_EXPR && (!pat->ast || pat->ast->kind == PAT_EXPR) && !(expr && expr->kind == EXPR_TUPLE);
}

typedef struct Covered {
    const Space **spaces;
    uint32_t space_count;
    Key *keys; /* hash table */
    size_t key_cap;
} Covered;

static bool init_covered(Check *c, Covered *covered) {
    size_t cap = 16;
    while (cap < c->job->clause_count * 2) cap *= 2;
    covered->key_cap = cap;
    covered->spaces = NEW_N(c, const Space *, c->job->clause_count);
    covered->keys = NEW_N(c, Key, cap);
    return covered->spaces && covered->keys;
}

/* Warns if the literal was there before. */
static bool repeats_literal(Check *c, Covered *covered, const PmClause *clause) {
    if (!is_plain_expr(clause) || !clause->pat->expr) return false;
    Key key = {literal_key(c, clause->pat->expr), pattern_loc(clause)};
    if (!key.text.ptr) return false;
    size_t i = sv_hash(key.text) & (covered->key_cap - 1);
    while (covered->keys[i].text.ptr && !sv_eq(covered->keys[i].text, key.text)) i = (i + 1) & (covered->key_cap - 1);
    if (!covered->keys[i].text.ptr) {
        covered->keys[i] = key;
        return false;
    }
    pm_diag(c->job, key.loc, false, "literal value is already handled by previous pattern; consider removing it");
    note(c->job, covered->keys[i].loc, "first occurrence of identical literal pattern is here");
    return true;
}

static void add_clause(Check *c, Covered *covered, const PmClause *clause) {
    if (clause->where) return;
    const Space *space = pattern_space(c, clause->pat);
    if (space->kind != SPACE_EMPTY) {
        for (uint32_t i = 0; i < covered->space_count; i++) {
            if (!is_within(c, space, covered->spaces[i])) continue;
            pm_diag(c->job, pattern_loc(clause), false,
                    "case is already handled by previous patterns; consider removing it");
            return;
        }
    }
    if (!failed(c) && !repeats_literal(c, covered, clause)) covered->spaces[covered->space_count++] = space;
}

static void check_missing(Check *c, Covered *covered, const PmClause *unknown) {
    PmJob *job = c->job;
    const Space *left = type_space(c, job->subject_type, sv_empty());
    c->subtractions = MAX_SUBTRACTIONS;
    left = subtract(c, left, any_of(c, covered->spaces, covered->space_count));
    if (c->gave_up) {
        report_needs_default(job, unknown, "the compiler is unable to check that this switch is exhaustive in "
                                           "reasonable time");
        return;
    }
    const Space *skip = new_space(c, (Space){.kind = SPACE_UNKNOWN, .optional = !unknown});
    c->subtractions = UINT32_MAX;
    left = subtract(c, left, skip);
    if (failed(c)) return;
    job->exhaustive = left->kind == SPACE_EMPTY || unknown;
    if (left->kind == SPACE_EMPTY) return;
    if (c->unsure_cast) {
        pm_refuse(job, "it is not known whether a cast in the switch always works");
        return;
    }
    if (left->kind == SPACE_TYPE) {
        const Space *parts = split(c, left->type);
        if (parts) left = subtract(c, parts, skip);
        else if (!failed(c)) job->exhaustive = false;
        if (failed(c)) return;
        if (!parts) {
            report_needs_default(job, unknown, "switch must be exhaustive");
            return;
        }
    }
    report_missing(c, left, unknown);
}

static void check_switch(Check *c) {
    PmJob *job = c->job;
    if (has_no_values(c, job->subject_type)) {
        job->exhaustive = true;
        return;
    }
    const TypeRec *rec = type_rec(c, job->subject_type);
    if (rec && job->clause_count == 0 && rec->info.shape == PM_SHAPE_OTHER) {
        pm_diag(job, job->loc, true,
                "'switch' statement body must have at least one 'case' or 'default' block; add a default case");
        return;
    }
    Covered covered = {0};
    if (!rec || !init_covered(c, &covered)) return;
    const PmClause *unknown = NULL;
    bool has_default = false;
    for (size_t i = 0; i < job->clause_count && !failed(c); i++) {
        const PmClause *clause = &job->clauses[i];
        if (clause->is_unknown) unknown = clause;
        else if (clause->is_default) has_default = true;
        else add_clause(c, &covered, clause);
    }
    if (failed(c)) return;
    if (has_default) job->exhaustive = true;
    else check_missing(c, &covered, unknown);
}

/* ---- Clauses that never run ----
 * Rows are clauses, columns the values still to test. Neighbouring rows that test the same column in the same
 * way are handled together. If such a group always finds a match, the row after it cannot be reached. Later rows
 * are still played through, as if they could be. */

typedef struct Row {
    const PmClause *clause;
    const PmPat **cols; /* NULL: nothing to test */
} Row;

static const PmPat *test_at(const Row *row, uint32_t col) {
    const PmPat *pat = row->cols[col];
    return pat && pat->kind != PM_PAT_ANY && pat->kind != PM_PAT_EXPR ? pat : NULL;
}

static bool same_test(const Check *c, const PmPat *a, const PmPat *b) {
    if (!a || !b || a->kind != b->kind) return false;
    return a->kind != PM_PAT_IS || (a->cast_type && same_type(c, a->cast_type, b->cast_type));
}

static size_t group_len(const Check *c, const Row *rows, size_t count, uint32_t col) {
    const PmPat *first = test_at(&rows[0], col);
    size_t len = first ? 1 : 0;
    while (first && len < count && same_test(c, first, test_at(&rows[len], col))) len++;
    return len;
}

/* The column that the most rows in a row can test together. */
static size_t choose_column(const Check *c, const Row *rows, size_t count, uint32_t cols, uint32_t *best) {
    size_t longest = 0;
    for (uint32_t col = 0; col < cols; col++) {
        size_t len = group_len(c, rows, count, col);
        if (len <= longest) continue;
        longest = len;
        *best = col;
    }
    return longest;
}

/* Does `case a, b:`, where `clause` is one of the patterns, hold an expression? */
static bool case_has_expr(const PmJob *job, const PmClause *clause) {
    const PmClause *end = job->clauses + job->clause_count;
    while (clause > job->clauses && clause[-1].body == clause->body) clause--;
    for (uint32_t body = clause->body; clause < end && clause->body == body; clause++) {
        if (is_plain_expr(clause)) return true;
    }
    return false;
}

/* In a switch the stock compiler warns only about these, and once for each pattern. */
static void warn_never_runs(PmJob *job, const PmClause *clause) {
    if (clause->is_unknown) return;
    if (job->form == PM_FORM_SWITCH && !clause->is_default && !case_has_expr(job, clause)) return;
    bool is_default = clause->is_default && job->form == PM_FORM_SWITCH;
    size_t before = job->diag_count;
    pm_diag(job, clause->loc, false, "%s will never be executed", is_default ? "default" : "case");
    if (job->diag_count > before) job->diags[job->diag_count - 1].is_late = true;
}

static bool can_fail(Check *c, const Row *rows, size_t count, uint32_t cols);

/* Replaces column `col` by the parts of its pattern. */
static bool open_column(Check *c, Row *out, const Row *row, uint32_t col, uint32_t cols) {
    const PmPat *pat = row->cols[col];
    out->clause = row->clause;
    out->cols = NEW_N(c, const PmPat *, (size_t)cols + pat->sub_count);
    if (!out->cols) return false;
    memcpy(out->cols, row->cols, col * sizeof(*out->cols));
    for (uint32_t i = 0; i < pat->sub_count; i++) out->cols[col + i] = pat->subs[i];
    memcpy(&out->cols[col + pat->sub_count], &row->cols[col + 1], (cols - col - 1) * sizeof(*out->cols));
    return true;
}

/* The rows of a group that need the same case as row `first`, with that column opened. */
static bool case_can_fail(Check *c, const Row *rows, size_t count, uint32_t col, uint32_t cols, size_t first) {
    const PmPat *pat = rows[first].cols[col];
    Row *part = NEW_N(c, Row, count - first);
    size_t len = 0;
    for (size_t i = first; part && i < count; i++) {
        const PmPat *other = rows[i].cols[col];
        if (other->case_index != pat->case_index) continue;
        if (other->sub_count != pat->sub_count) return !pm_refuse(c->job, "patterns of one case differ in size");
        if (!open_column(c, &part[len++], &rows[i], col, cols)) return true;
    }
    return !part || can_fail(c, part, len, cols - 1 + pat->sub_count);
}

/* 0 if not every value has a case, as with enums of libraries and C. */
static uint32_t count_of_cases(Check *c, const PmPat *pat) {
    if (pat->kind == PM_PAT_BOOL) return 2;
    const TypeRec *rec = type_rec(c, pat->type);
    if (!rec) return 0;
    if (rec->info.shape == PM_SHAPE_OPTIONAL) return 2;
    return rec->info.open || rec->info.any_raw ? 0 : rec->info.case_count;
}

static bool cases_can_fail(Check *c, const Row *rows, size_t count, uint32_t col, uint32_t cols) {
    uint32_t total = count_of_cases(c, rows[0].cols[col]), found = 0, seen_cap = 0;
    bool fails = false;
    for (size_t i = 0; i < count; i++) {
        uint32_t index = rows[i].cols[col]->case_index;
        if (index >= seen_cap) seen_cap = index + 1;
    }
    bool *seen = NEW_N(c, bool, seen_cap);
    for (size_t i = 0; seen && i < count && !failed(c); i++) {
        uint32_t index = rows[i].cols[col]->case_index;
        if (seen[index]) continue;
        seen[index] = true;
        found++;
        if (case_can_fail(c, rows, count, col, cols, i)) fails = true;
    }
    return fails || found != total;
}

static bool group_can_fail(Check *c, const Row *rows, size_t count, uint32_t col, uint32_t cols) {
    PmPatKind kind = rows[0].cols[col]->kind;
    if (kind == PM_PAT_CASE || kind == PM_PAT_BOOL) return cases_can_fail(c, rows, count, col, cols);
    bool fails = case_can_fail(c, rows, count, col, cols, 0);
    return fails || kind == PM_PAT_IS;
}

static bool row_can_fail(const Row *row, uint32_t cols) {
    bool fails = row->clause->where != NULL;
    for (uint32_t i = 0; i < cols && !fails; i++) fails = row->cols[i] && row->cols[i]->kind == PM_PAT_EXPR;
    return fails;
}

static bool can_fail(Check *c, const Row *rows, size_t count, uint32_t cols) {
    if (!enter(c)) return true;
    bool fails = true;
    for (size_t i = 0; i < count && !failed(c);) {
        uint32_t col = 0;
        size_t len = choose_column(c, &rows[i], count - i, cols, &col);
        fails = len ? group_can_fail(c, &rows[i], len, col, cols) : row_can_fail(&rows[i], cols);
        i += len ? len : 1;
        if (!fails && i < count && !failed(c)) warn_never_runs(c->job, rows[i].clause);
    }
    leave(c);
    return fails;
}

static void check_dispatch(Check *c) {
    PmJob *job = c->job;
    Row *rows = NEW_N(c, Row, job->clause_count);
    for (size_t i = 0; rows && i < job->clause_count; i++) {
        rows[i].clause = &job->clauses[i];
        rows[i].cols = NEW_N(c, const PmPat *, 1);
        if (!rows[i].cols) return;
        rows[i].cols[0] = job->clauses[i].pat;
    }
    if (rows) can_fail(c, rows, job->clause_count, 1);
}

/* ---- Entry ---- */

/* Does the pattern match every value, by its form alone? */
static bool matches_all(Check *c, const PmPat *pat) {
    if (!enter(c)) return false;
    bool all = pat->kind == PM_PAT_ANY || pat->kind == PM_PAT_TUPLE ||
               (pat->kind == PM_PAT_IS && pat->type && covered_by_cast(c, pat) == pat->type);
    for (uint32_t i = 0; i < pat->sub_count && all; i++) all = matches_all(c, pat->subs[i]);
    leave(c);
    return all;
}

static bool has_errors(const PmJob *job) {
    for (size_t i = 0; i < job->diag_count; i++) {
        if (job->diags[i].is_error) return true;
    }
    return false;
}

static void check_job(Check *c) {
    PmJob *job = c->job;
    if (job->form == PM_FORM_SWITCH) {
        check_switch(c);
    } else {
        for (size_t i = 0; i < job->clause_count && !job->exhaustive; i++) {
            job->exhaustive = !job->clauses[i].where && matches_all(c, job->clauses[i].pat);
        }
    }
    bool warns = job->form == PM_FORM_SWITCH || job->form == PM_FORM_CATCH;
    if (warns && !failed(c) && !has_errors(job) && !has_no_values(c, job->subject_type)) check_dispatch(c);
}

bool pm_check(PmJob *job) {
    if (job->error) return false;
    if (!job->types || !job->types->info) return pm_refuse(job, "the types of the matched values are not known");
    for (size_t i = 0; i < job->clause_count; i++) {
        if (!job->clauses[i].pat) return pm_refuse(job, "a clause has no pattern");
    }
    Check check = {.job = job};
    arena_init(&check.mem, 16 * 1024);
    job->exhaustive = false;
    check_job(&check);
    arena_free(&check.mem);
    return !job->error && !has_errors(job);
}
