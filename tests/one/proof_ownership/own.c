/*
 * own.c: follows EVERY way through a function, or through two functions side by side, with names in the place of objects.
 *
 * A state is: where the function is; what each value that is still needed stands for; what each piece of memory of the
 * function holds, or that it holds nothing; and for each name how many references the function itself owns. A way ends when it
 * leaves the function or comes to a state that was seen before (compared in full, byte by byte, never by a hash alone), so
 * loops are done for any number of rounds. If all ways end, the answer is PROVEN.
 *
 * One function, PROVEN: on every way, each reference that is owned is given up exactly once; memory of the function is read,
 * taken and destroyed only while it is set, set only while it holds no reference, and holds none when it goes away; what is
 * handed to a call or copied is held at that moment.
 *
 * Two functions, PROVEN: both are right as above, and on every way both do the same visible things in the same order with the
 * same arguments. Visible are calls, checks that can trap, dynamic accesses, hops, writes to memory that others see, the way
 * out with its results, and each LAST RELEASE: the point where the function gives up its last reference to a name. At each of
 * them both functions hold the same names. Order.lean proves that then the deinits run in the same order, whatever the rest
 * of the program holds and whichever names turn out to be the same object.
 *
 * It rests on: ir_verify_func said yes to both functions; the callee keeps to its signature; the address of a local variable is
 * not looked at; memory of an @inout argument is seen by nobody else meanwhile; this file and what it asks (tl_class, tl_parts)
 * are right. An instruction that it does not know gives UNKNOWN, and so does a function with too many states. WRONG is shown
 * by a way that is there if each call may return any value of its type.
 */
#include "own.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Terms: what a value stands for. Equal terms have equal numbers. ---- */

typedef uint32_t Term;                   /* 0: nothing */
typedef enum TermKind {
    T_NAME = 1,      /* a: number of the name. A value with references that nobody has looked into */
    T_NUMBER,        /* a: number of the name. Trivial */
    T_PARTS,         /* kids: of a struct or tuple */
    T_CASE,          /* p: the case; kids: the payload, if any */
    T_ADDR,          /* a: region, b: first leaf; p: type */
    T_SHARED,        /* memory that others see. a: op, b: index, p: field; kids[0]: the object, or the address that it is part of */
    T_OP,            /* a: op, b: number; p, q: attributes; kids: operands. Trivial, and the same wherever it stands */
    T_TEXT,          /* anything else that has to be equal */
} TermKind;
typedef struct TermInfo { TermKind kind; uint32_t a, b; const void *p, *q; uint32_t first, count; } TermInfo;

typedef struct Region {
    uint8_t kind;                        /* R_* */
    IrConv conv;                         /* PARAM */
    const Ty *ty;
    Term *leaf;                          /* 0: not set */
    uint32_t count;
    uint32_t box;                        /* BOX: the name of the box */
} Region;
enum { R_LOCAL, R_BOX, R_PARAM, R_GONE };

typedef enum EventKind { E_CALL, E_TRY, E_LAST, E_TRAP, E_ACCESS, E_END_ACCESS, E_HOP, E_WRITE, E_LEAVE, E_STOP } EventKind;
typedef struct Event {
    EventKind kind;
    const IrInst *inst;
    Term *key; uint32_t key_count;       /* what must be equal on both sides */
    uint32_t *held; uint32_t held_count; /* names that this side holds, by number */
} Event;

typedef struct Side {
    const IrFunc *f;
    const IrInst *at;                    /* next instruction; NULL: gone */
    Term *value;                         /* by value id */
    Region *regions; uint32_t region_count;
    uint32_t *owns;                      /* by name */
    Event queue[24]; uint32_t head, tail;
    const IrInst *called;                /* the call that the last event of the queue stands for */
} Side;

typedef struct Name {
    bool trivial;
    bool lent;                           /* the caller holds it as long as the function runs */
    bool from_memory;                    /* read from memory that others see; `epoch`: when */
    uint32_t epoch;
    Term is;                             /* found out since: a case with payload, or a number. 0: no */
} Name;
typedef struct Read { Term addr, value; } Read;
typedef struct Asked { const struct Asked *before; Term value; bool threw; } Asked;     /* value 0: a call that can throw */

typedef struct State {
    Side side[2];
    Name *names; uint32_t name_count, name_cap;
    Read *reads; uint32_t read_count;    /* memory that others see, since the last event */
    uint32_t epoch;
    const Asked *asked;                  /* what the calls of this way gave back, the last one first; no part of what is compared */
} State;

typedef struct Live { uint8_t *out; uint32_t bytes; } Live;      /* by block: values needed behind it */
typedef struct Seen { char *bytes; uint32_t len; uint64_t hash; } Seen;

typedef struct Own {
    OneCx *cx;
    Arena arena;
    uint32_t sides;
    const GenSig *generics;
    ONE_VEC(TermInfo) terms;
    ONE_VEC(Term) kids;
    uint32_t *table, table_cap;
    Live live[2];
    Seen *seen; uint32_t seen_cap, seen_count;
    ONE_VEC(State *) work;
    ONE_VEC(StrView) texts;
    size_t bytes;                        /* of all states that were written down; the rest is counted by the arena */
    OwnAnswer answer;
    bool stop;
    State *s;
    int who;                             /* side that is worked on, for messages */
} Own;

enum { MOST_STATES = 4000, MOST_STEPS = 20000, MOST_LEAVES = 256, MOST_WRITTEN = 1024 * 1024, MOST_BYTES = 256 * 1024 * 1024 };

static bool say(Own *o, OwnSays says, const char *fmt, va_list args) {
    if (o->stop) return false;
    o->stop = true;
    o->answer.says = says;
    char text[180];
    vsnprintf(text, sizeof text, fmt, args);
    const IrInst *at = o->s ? o->s->side[o->who].at : NULL;
    snprintf(o->answer.why, sizeof o->answer.why, "%s%s in bb%u: %s", o->sides == 1 ? "" : o->who ? "after: " : "before: ",
             at ? ir_op_info[at->op].name : "end", at ? at->block->id : 0, text);
    return false;
}
static bool wrong(Own *o, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void write_way(Own *o);
static bool wrong(Own *o, const char *fmt, ...) { va_list a; va_start(a, fmt); const bool first = !o->stop; say(o, OWN_WRONG, fmt, a); va_end(a); if (first) write_way(o); return false; }
static bool unknown(Own *o, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static bool unknown(Own *o, const char *fmt, ...) { va_list a; va_start(a, fmt); say(o, OWN_UNKNOWN, fmt, a); va_end(a); return false; }

static uint64_t mix(uint64_t h, uint64_t x) {
    h ^= x + UINT64_C(0x9e3779b97f4a7c15) + (h << 6) + (h >> 2);
    return h * UINT64_C(0xbf58476d1ce4e5b9) ^ h >> 29;
}

static const TermInfo *info(const Own *o, Term t) { return &o->terms.items[t]; }
static Term kid(const Own *o, Term t, uint32_t n) { return o->kids.items[info(o, t)->first + n]; }

static void grow_table(Own *o);
static Term term(Own *o, TermInfo t, const Term *kids) {
    if (!o->terms.count) *ONE_PUSH(&o->arena, &o->terms) = (TermInfo){0};
    if (o->terms.count * 2 >= o->table_cap) grow_table(o);
    uint64_t h = mix(mix(mix(mix(t.kind, t.a), t.b), (uintptr_t)t.p), (uintptr_t)t.q);
    for (uint32_t n = 0; n < t.count; n++) h = mix(h, kids[n]);
    uint32_t at = (uint32_t)h & (o->table_cap - 1);
    for (; o->table[at]; at = (at + 1) & (o->table_cap - 1)) {
        const TermInfo *x = info(o, o->table[at]);
        if (x->kind != t.kind || x->a != t.a || x->b != t.b || x->p != t.p || x->q != t.q || x->count != t.count) continue;
        if (!t.count || !memcmp(&o->kids.items[x->first], kids, t.count * sizeof *kids)) return o->table[at];
    }
    t.first = o->kids.count;
    for (uint32_t n = 0; n < t.count; n++) *ONE_PUSH(&o->arena, &o->kids) = kids[n];
    *ONE_PUSH(&o->arena, &o->terms) = t;
    return o->table[at] = o->terms.count - 1;
}
static void grow_table(Own *o) {
    uint32_t cap = o->table_cap ? o->table_cap * 2 : 1024;
    uint32_t *old = o->table;
    o->table = calloc(cap, sizeof *o->table);
    if (!o->table) abort();
    o->table_cap = cap;
    for (uint32_t t = 1; t < o->terms.count; t++) {
        const TermInfo *x = info(o, t);
        uint64_t h = mix(mix(mix(mix(x->kind, x->a), x->b), (uintptr_t)x->p), (uintptr_t)x->q);
        for (uint32_t n = 0; n < x->count; n++) h = mix(h, o->kids.items[x->first + n]);
        uint32_t at = (uint32_t)h & (cap - 1);
        while (o->table[at]) at = (at + 1) & (cap - 1);
        o->table[at] = t;
    }
    free(old);
}

/* The term with everything put in that was found out about its names. */
static Term now(Own *o, Term t) {
    if (!t) return 0;
    const TermInfo x = *info(o, t);
    if (x.kind == T_NAME || x.kind == T_NUMBER) return x.a < o->s->name_count && o->s->names[x.a].is ? now(o, o->s->names[x.a].is) : t;
    if (!x.count) return t;
    Term kids[MOST_LEAVES];
    bool same = true;
    if (x.count > MOST_LEAVES) { unknown(o, "too many parts"); return t; }
    for (uint32_t n = 0; n < x.count; n++) { kids[n] = now(o, kid(o, t, n)); same &= kids[n] == kid(o, t, n); }
    return same ? t : term(o, x, kids);
}

/* ---- Types as leaves ---- */

static TlClass class_of(Own *o, const Ty *t) {
    TlClass c = tl_class(o->cx, t, o->generics);
    if (!c.known) unknown(o, "how a type is held");
    return c;
}

/* The parts of a struct or tuple; false: a leaf. */
static bool parts_of(Own *o, const Ty *t, const Ty *const **types, uint32_t *count) {
    if (t->kind == TY_TUPLE) {
        const Ty **all = ONE_NEW_N(&o->arena, const Ty *, t->as.tuple.count + 1);
        for (uint32_t n = 0; n < t->as.tuple.count; n++) all[n] = t->as.tuple.elems[n].type;
        *types = all;
        *count = t->as.tuple.count;
        return true;
    }
    const Dcl *d = ty_decl(t);
    if (!d || d->kind != DCL_STRUCT || !tl_parts(o->cx, t, o->generics, types, count)) return false;
    DclList fields;
    if (!dcl_fields(o->cx, d, &fields)) return false;
    for (uint32_t n = 0; n < fields.count; n++) {
        DclStorage s;
        if (!dcl_storage(o->cx, fields.items[n], &s) || s.is_ref) return unknown(o, "a weak or unowned property");
    }
    return fields.count == *count;
}

static uint32_t leaves(Own *o, const Ty *t) {
    const Ty *const *types;
    uint32_t count, all = 0;
    if (o->stop || !parts_of(o, t, &types, &count)) return 1;
    for (uint32_t n = 0; n < count; n++) all += leaves(o, types[n]);
    if (all > MOST_LEAVES) unknown(o, "a type with too many parts");
    return all;
}

static uint32_t flatten(Own *o, Term t, const Ty *ty, Term *out) {
    const Ty *const *types;
    uint32_t count, at = 0;
    if (o->stop) return 0;
    if (!parts_of(o, ty, &types, &count)) { *out = t; return 1; }
    if (info(o, t)->kind != T_PARTS || info(o, t)->count != count) return unknown(o, "a struct whose parts are not known"), 0;
    for (uint32_t n = 0; n < count; n++) at += flatten(o, kid(o, t, n), types[n], out + at);
    return at;
}

static Term gather(Own *o, const Term *leaf, const Ty *ty, uint32_t *used) {
    const Ty *const *types;
    uint32_t count;
    if (o->stop || !parts_of(o, ty, &types, &count)) return leaf[(*used)++];
    Term *kids = ONE_NEW_N(&o->arena, Term, count + 1);
    for (uint32_t n = 0; n < count; n++) kids[n] = gather(o, leaf, types[n], used);
    return term(o, (TermInfo){.kind = T_PARTS, .count = count}, kids);
}

/* ---- Names ---- */

static uint32_t new_name(Own *o) {
    State *s = o->s;
    if (s->name_count == s->name_cap) {
        uint32_t cap = s->name_cap ? s->name_cap * 2 : 32;
        Name *names = ONE_NEW_N(&o->arena, Name, cap);
        if (s->name_count) memcpy(names, s->names, s->name_count * sizeof *names);
        s->names = names;
        for (uint32_t k = 0; k < o->sides; k++) {
            uint32_t *owns = ONE_NEW_N(&o->arena, uint32_t, cap);
            if (s->name_count) memcpy(owns, s->side[k].owns, s->name_count * sizeof *owns);
            s->side[k].owns = owns;
        }
        s->name_cap = cap;
    }
    s->names[s->name_count] = (Name){0};
    return s->name_count++;
}

/* A value of that type that nobody has seen, the same one for both sides. `count`: references that each side owns. */
static Term fresh(Own *o, const Ty *ty, uint32_t count, Name what) {
    const Ty *const *types;
    uint32_t parts;
    if (parts_of(o, ty, &types, &parts)) {
        Term *kids = ONE_NEW_N(&o->arena, Term, parts + 1);
        for (uint32_t n = 0; n < parts; n++) kids[n] = fresh(o, types[n], count, what);
        return term(o, (TermInfo){.kind = T_PARTS, .count = parts}, kids);
    }
    bool trivial = class_of(o, ty).trivial;
    uint32_t n = new_name(o);
    o->s->names[n].trivial = trivial;
    if (!trivial) {
        o->s->names[n] = what;
        for (uint32_t k = 0; k < o->sides; k++) o->s->side[k].owns[n] = count;
    }
    return term(o, (TermInfo){.kind = trivial ? T_NUMBER : T_NAME, .a = n}, NULL);
}

static bool is_held(const Own *o, const Side *me, uint32_t name) {
    const Name *n = &o->s->names[name];
    return n->lent || me->owns[name] || (n->from_memory && n->epoch == o->s->epoch && me->head == me->tail);
}

/* Everything in it has a holder at this moment. */
static bool must_hold(Own *o, Side *me, Term t) {
    t = now(o, t);
    const TermInfo x = *info(o, t);
    if (x.kind == T_NAME && !is_held(o, me, x.a))
        return o->s->names[x.a].from_memory ? unknown(o, "borrowed from memory that others may have changed") : wrong(o, "an object is used that is not held any more");
    if (x.kind != T_PARTS && x.kind != T_CASE) return !o->stop;
    for (uint32_t n = 0; n < x.count; n++) if (!must_hold(o, me, kid(o, t, n))) return false;
    return !o->stop;
}

static bool copy(Own *o, Side *me, Term t) {
    if (!must_hold(o, me, t)) return false;
    t = now(o, t);
    const TermInfo x = *info(o, t);
    if (x.kind == T_NAME) me->owns[x.a]++;
    for (uint32_t n = 0; (x.kind == T_PARTS || x.kind == T_CASE) && n < x.count; n++) if (!copy(o, me, kid(o, t, n))) return false;
    return !o->stop;
}

/* ---- Events ---- */

static bool is_box(const Side *me, uint32_t name) {
    for (uint32_t r = 0; r < me->region_count; r++) if (me->regions[r].kind == R_BOX && me->regions[r].box == name) return true;
    return false;
}

static Event *event(Own *o, Side *me, EventKind kind, const Term *key, uint32_t count) {
    if (me->tail == sizeof me->queue / sizeof *me->queue) { unknown(o, "one instruction does too many things"); return NULL; }
    Event *e = &me->queue[me->tail];
    *e = (Event){.kind = kind, .inst = me->at, .key_count = count};
    e->key = ONE_NEW_N(&o->arena, Term, count + 1);
    for (uint32_t n = 0; n < count; n++) e->key[n] = now(o, key[n]);
    e->held = ONE_NEW_N(&o->arena, uint32_t, o->s->name_count + 1);
    for (uint32_t n = 0; n < o->s->name_count; n++) if (me->owns[n] && !o->s->names[n].lent && !is_box(me, n)) e->held[e->held_count++] = n;
    me->tail++;
    return e;
}

/* The references go to somebody else, who is told in the event that follows. */
static bool give(Own *o, Side *me, Term t) {
    t = now(o, t);
    const TermInfo x = *info(o, t);
    if (x.kind == T_NAME) {
        if (!me->owns[x.a]) return wrong(o, "a reference is given away that the function does not own");
        me->owns[x.a]--;
    }
    for (uint32_t n = 0; (x.kind == T_PARTS || x.kind == T_CASE) && n < x.count; n++) if (!give(o, me, kid(o, t, n))) return false;
    return !o->stop;
}

static bool destroy(Own *o, Side *me, Term t);
static bool destroy_at(Own *o, Side *me, Term a);
static Term address(Own *o, uint32_t region, uint32_t first, const Ty *ty);

/* A box is ours alone, so nobody sees it go: only what lies in it. */
static bool empty_box(Own *o, Side *me, uint32_t name) {
    for (uint32_t r = 0; r < me->region_count; r++) {
        Region *b = &me->regions[r];
        if (b->kind != R_BOX || b->box != name) continue;
        if (!destroy_at(o, me, address(o, r, 0, b->ty))) return false;       /* all of it must be set */
        me->regions[r].kind = R_GONE;
        return true;
    }
    return false;
}

static bool destroy(Own *o, Side *me, Term t) {
    t = now(o, t);
    const TermInfo x = *info(o, t);
    if (x.kind == T_NAME) {
        if (!me->owns[x.a]) return wrong(o, "an object is released more often than it is owned");
        if (--me->owns[x.a]) return true;
        if (is_box(me, x.a)) return empty_box(o, me, x.a);
        /* The last release. It is none if somebody else is known to hold the object at this moment. */
        const Name *n = &o->s->names[x.a];
        if (n->lent || (n->from_memory && n->epoch == o->s->epoch && me->head == me->tail)) return true;
        return event(o, me, E_LAST, &t, 1) != NULL;
    }
    for (uint32_t n = 0; (x.kind == T_PARTS || x.kind == T_CASE) && n < x.count; n++) if (!destroy(o, me, kid(o, t, n))) return false;
    return !o->stop;
}

static bool has_references(const Own *o, Term t) {
    const TermInfo *x = info(o, t);
    if (x->kind == T_NAME) return true;
    if (x->kind != T_PARTS && x->kind != T_CASE) return false;
    for (uint32_t n = 0; n < x->count; n++) if (has_references(o, kid(o, t, n))) return true;
    return false;
}

/* ---- Memory ---- */

static uint32_t new_region(Own *o, Side *me, Region r) {
    Region *all = ONE_NEW_N(&o->arena, Region, me->region_count + 1);
    if (me->region_count) memcpy(all, me->regions, me->region_count * sizeof *all);
    me->regions = all;
    r.count = leaves(o, r.ty);
    r.leaf = ONE_NEW_N(&o->arena, Term, r.count + 1);
    memset(r.leaf, 0, (r.count + 1) * sizeof *r.leaf);
    all[me->region_count] = r;
    return me->region_count++;
}
static Term address(Own *o, uint32_t region, uint32_t first, const Ty *ty) { return term(o, (TermInfo){.kind = T_ADDR, .a = region, .b = first, .p = ty}, NULL); }

/* The leaves behind an address of our own; NULL: it is not ours. */
static Term *leaves_at(Own *o, Side *me, Term a, uint32_t *count, const Ty **ty) {
    const TermInfo x = *info(o, a);
    if (x.kind != T_ADDR) return NULL;
    Region *r = &me->regions[x.a];
    if (r->kind == R_GONE) { wrong(o, "memory is used that is gone"); return NULL; }
    *ty = x.p;
    *count = leaves(o, x.p);
    return &r->leaf[x.b];
}

static bool read_only(Own *o, const Side *me, Term a) {
    const TermInfo *x = info(o, a);
    return x->kind == T_ADDR && me->regions[x->a].kind == R_PARAM && me->regions[x->a].conv == IR_INDIRECT_IN_GUARANTEED &&
           !wrong(o, "memory changes that the caller lends");
}

static Term read_at(Own *o, Side *me, Term a, bool take, const Ty *shared_ty) {
    uint32_t count, used = 0;
    const Ty *ty;
    if (info(o, a)->kind == T_SHARED) {
        if (take) return unknown(o, "a value is taken out of memory that others see"), 0;
        State *s = o->s;
        for (uint32_t n = 0; n < s->read_count; n++) if (s->reads[n].addr == a) return s->reads[n].value;
        Term v = fresh(o, shared_ty, 0, (Name){.from_memory = true, .epoch = s->epoch});
        Read *all = ONE_NEW_N(&o->arena, Read, s->read_count + 1);
        if (s->read_count) memcpy(all, s->reads, s->read_count * sizeof *all);
        s->reads = all;
        all[s->read_count++] = (Read){a, v};
        return v;
    }
    Term *at = leaves_at(o, me, a, &count, &ty);
    if (!at) return unknown(o, "an address of unknown origin"), 0;
    if (take && read_only(o, me, a)) return 0;
    for (uint32_t n = 0; n < count; n++) if (!at[n]) return wrong(o, "memory is read that is not set"), 0;
    Term v = gather(o, at, ty, &used);
    for (uint32_t n = 0; take && n < count; n++) at[n] = 0;
    return v;
}

/* The last releases of the old value come after the write, as in SIL. */
static bool write_at(Own *o, Side *me, Term a, Term v, bool init) {
    uint32_t count;
    const Ty *ty;
    if (info(o, a)->kind == T_SHARED) {
        if (init) return unknown(o, "memory that others see is set for the first time");
        if (!give(o, me, v)) return false;
        return event(o, me, E_WRITE, (Term[]){a, v}, 2) != NULL;
    }
    Term *at = leaves_at(o, me, a, &count, &ty), old[MOST_LEAVES], new[MOST_LEAVES];
    if (!at) return unknown(o, "an address of unknown origin");
    if (read_only(o, me, a) || o->stop || flatten(o, v, ty, new) != count) return false;
    for (uint32_t n = 0; n < count; n++) {
        old[n] = now(o, at[n]);
        if (init && old[n] && has_references(o, old[n])) return wrong(o, "memory is set for the first time that still holds an object: it leaks");
        if (!init && !old[n] && has_references(o, now(o, new[n]))) return wrong(o, "memory is assigned that is not set");
        at[n] = new[n];
    }
    for (uint32_t n = 0; !init && n < count; n++) if (old[n] && !destroy(o, me, old[n])) return false;
    return !o->stop;
}

static bool destroy_at(Own *o, Side *me, Term a) {
    uint32_t count, k = 0;
    const Ty *ty;
    if (info(o, a)->kind == T_SHARED) return unknown(o, "memory that others see is destroyed");
    Term *at = leaves_at(o, me, a, &count, &ty), old[MOST_LEAVES];
    if (!at) return unknown(o, "an address of unknown origin");
    if (read_only(o, me, a) || o->stop) return false;
    const Ty *all[MOST_LEAVES];
    /* Trivial leaves need not be set. */
    ONE_VEC(const Ty *) open = {0};
    *ONE_PUSH(&o->arena, &open) = ty;
    while (open.count && !o->stop) {
        const Ty *t = open.items[--open.count], *const *types;
        uint32_t parts;
        if (!parts_of(o, t, &types, &parts)) { all[k++] = t; continue; }
        while (parts) *ONE_PUSH(&o->arena, &open) = types[--parts];
    }
    for (uint32_t n = 0; n < count; n++) {
        if (!at[n] && !class_of(o, all[n]).trivial) return wrong(o, "memory is destroyed that is not set");
        old[n] = at[n];
        at[n] = 0;
    }
    for (uint32_t n = 0; n < count; n++) if (old[n] && !destroy(o, me, old[n])) return false;
    return !o->stop;
}

static bool must_be_empty(Own *o, Side *me, Term a) {
    uint32_t count;
    const Ty *ty;
    Term *at = leaves_at(o, me, a, &count, &ty);
    for (uint32_t n = 0; at && n < count; n++)
        if (at[n] && has_references(o, now(o, at[n]))) return wrong(o, "memory goes away and still holds an object: it leaks");
    return at != NULL;
}

static Term part_address(Own *o, Term base, const Ty *base_ty, const IrInst *i) {
    const TermInfo x = *info(o, base);
    const Ty *ty = i->results[0]->ty, *const *types;
    if (x.kind == T_SHARED) return term(o, (TermInfo){.kind = T_SHARED, .a = i->op, .b = i->at.index, .p = i->at.decl, .count = 1}, &base);
    uint32_t count, at = x.b, want = i->at.index;
    if (x.kind != T_ADDR || !parts_of(o, base_ty, &types, &count)) return unknown(o, "a part of an address of unknown origin"), 0;
    if (i->op == IR_STRUCT_ELEMENT_ADDR_OP) {
        DclList fields;
        if (!dcl_fields(o->cx, ty_decl(base_ty), &fields)) return unknown(o, "the fields of a struct"), 0;
        for (want = 0; want < fields.count && fields.items[want] != i->at.decl; want++) {}
    }
    if (want >= count) return unknown(o, "a part that is not there"), 0;
    for (uint32_t n = 0; n < want; n++) at += leaves(o, types[n]);
    return address(o, x.a, at, ty);
}

/* ---- Instructions ---- */

static Term val(Own *o, const Side *me, const IrInst *i, uint32_t n) {
    Term t = me->value[i->operands[n]->id];
    if (!t) { unknown(o, "a value that was not followed"); return 0; }
    return now(o, t);
}

static uint32_t text(Own *o, StrView s) {
    for (uint32_t n = 0; n < o->texts.count; n++)
        if (o->texts.items[n].len == s.len && (!s.len || !memcmp(o->texts.items[n].ptr, s.ptr, s.len))) return n;
    *ONE_PUSH(&o->arena, &o->texts) = s;
    return o->texts.count - 1;
}

/* A trivial result that depends on the operands and the attributes alone. */
static Term pure(Own *o, const Side *me, const IrInst *i) {
    Term kids[MOST_LEAVES];
    if (i->operand_count + 3 > MOST_LEAVES) return unknown(o, "too many operands"), 0;
    for (uint32_t n = 0; n < i->operand_count; n++) kids[n] = val(o, me, i, n);
    if (o->stop) return 0;
    if (i->at.conf_count > 1 || (i->operand_count && i->operands[0]->is_addr)) return unknown(o, "this operand or attribute"), 0;
    /* The attributes that do not fit in the head are terms of their own. */
    kids[i->operand_count] = term(o, (TermInfo){.kind = T_TEXT, .a = i->at.flags, .p = i->at.func ? (const void *)i->at.func : i->at.global, .q = i->at.sig}, NULL);
    kids[i->operand_count + 1] = term(o, (TermInfo){.kind = T_TEXT, .a = text(o, i->at.text), .q = i->at.subs}, NULL);
    kids[i->operand_count + 2] = term(o, (TermInfo){.kind = T_TEXT, .a = (uint32_t)i->at.number, .b = (uint32_t)(i->at.number >> 32), .p = i->at.ty2,
                                                    .q = i->at.conf_count ? (const void *)i->at.confs[0] : NULL}, NULL);
    return term(o, (TermInfo){.kind = T_OP, .a = i->op, .b = i->at.index, .p = i->at.ty, .q = i->at.decl, .count = i->operand_count + 3}, kids);
}

static Term number(Own *o, bool one) { return term(o, (TermInfo){.kind = T_NUMBER, .a = UINT32_MAX - one}, NULL); }
static bool is_number(Own *o, Term t, bool *one) {
    *one = t == number(o, true);
    return *one || t == number(o, false);
}

/* An answer that no branch has asked for may be either; it is written as false. */
static void write_way(Own *o) {
    uint32_t count = 0;
    for (const Asked *a = o->s->asked; a; a = a->before) count++;
    if (count > sizeof o->answer.way) return;
    o->answer.way_count = count;
    for (const Asked *a = o->s->asked; a; a = a->before) o->answer.way[--count] = a->value ? now(o, a->value) == number(o, true) : a->threw;
}
static void note_answer(Own *o, Term value, bool threw) {
    Asked *a = ONE_NEW(&o->arena, Asked);
    *a = (Asked){.before = o->s->asked, .value = value, .threw = threw};
    o->s->asked = a;
}

/* Operands are used up or borrowed as the signature says; then the event. The results come when it is matched. */
static bool begin_call(Own *o, Side *me, const IrInst *i) {
    const IrSig *sig = ir_call_sig(o->cx, i, o->generics);
    if (!sig) return unknown(o, "a call whose signature is not known");
    ONE_VEC(Term) key = {0};
    *ONE_PUSH(&o->arena, &key) = val(o, me, i, 0);
    *ONE_PUSH(&o->arena, &key) = term(o, (TermInfo){.kind = T_TEXT, .a = i->at.flags & IR_F_AWAIT, .p = i->at.subs, .q = sig}, NULL);
    const uint32_t own = ir_own_operands(i);
    if (sig->coro != IR_CORO_NONE || ir_sig_error_addr(sig)) return unknown(o, "a call of this kind");
    for (uint32_t r = 0; r < sig->result_count; r++) {
        const IrConv c = sig->results[r].conv;
        if (c != IR_OUT_OWNED && c != IR_OUT_TRIVIAL && c != IR_INDIRECT_OUT) return unknown(o, "a result of this kind");
    }
    for (uint32_t n = 1; n < own && !o->stop; n++) {
        const IrSlotTy *slot = ir_arg_slot(sig, n - 1);
        Term t = val(o, me, i, n);
        if (o->stop) return false;
        if (info(o, t)->kind == T_SHARED) return unknown(o, "memory that others see is handed to a call");
        if (info(o, t)->kind == T_NAME && is_box(me, info(o, t)->a)) return unknown(o, "a box is handed to a call");
        switch (slot->conv) {
        case IR_IN_TRIVIAL: *ONE_PUSH(&o->arena, &key) = t; break;
        case IR_IN_GUARANTEED: must_hold(o, me, t); *ONE_PUSH(&o->arena, &key) = t; break;
        case IR_IN_OWNED: must_hold(o, me, t); *ONE_PUSH(&o->arena, &key) = t; break;
        case IR_INDIRECT_IN: case IR_INDIRECT_IN_GUARANTEED: case IR_INDIRECT_INOUT: {
            if (slot->conv == IR_INDIRECT_INOUT && read_only(o, me, t)) return false;
            t = now(o, read_at(o, me, t, slot->conv == IR_INDIRECT_IN, NULL));
            if (!o->stop) *ONE_PUSH(&o->arena, &key) = t;
            break;
        }
        case IR_INDIRECT_OUT: must_be_empty(o, me, t); break;
        default: return unknown(o, "an argument of this kind");
        }
    }
    /* All are looked at before the first is given away. */
    for (uint32_t n = 1, k = 2; n < own && !o->stop; n++) {
        const IrConv c = ir_arg_slot(sig, n - 1)->conv;
        if (c == IR_INDIRECT_OUT) continue;
        if (c == IR_IN_OWNED || c == IR_INDIRECT_IN || c == IR_INDIRECT_INOUT) give(o, me, key.items[k]);
        k++;
    }
    if (o->stop || !event(o, me, i->op == IR_TRY_APPLY_OP ? E_TRY : E_CALL, key.items, key.count)) return false;
    me->called = i;
    return true;
}

static bool load(Own *o, Side *me, const IrInst *i, Term a) {
    const bool take = i->op == IR_LOAD_OP && (i->at.flags & IR_F_TAKE);
    Term v = read_at(o, me, a, take, i->results[0]->ty);
    if (o->stop) return false;
    me->value[i->results[0]->id] = v;
    return !(i->op == IR_LOAD_OP && (i->at.flags & IR_F_COPY)) || copy(o, me, v);
}

static bool copy_memory(Own *o, Side *me, const IrInst *i, Term from, Term to) {
    if (info(o, from)->kind == T_ADDR && info(o, to)->kind == T_ADDR && info(o, from)->a == info(o, to)->a) return unknown(o, "a copy within one piece of memory");
    Term v = read_at(o, me, from, (i->at.flags & IR_F_TAKE) != 0, i->operands[0]->ty);
    if (o->stop || (!(i->at.flags & IR_F_TAKE) && !copy(o, me, v))) return false;
    return write_at(o, me, to, v, (i->at.flags & IR_F_INIT) != 0);
}

static bool field(Own *o, Side *me, const IrInst *i, Term x) {
    uint32_t n = i->at.index;
    if (i->op == IR_STRUCT_EXTRACT_OP) {
        DclList fields;
        if (!dcl_fields(o->cx, ty_decl(i->operands[0]->ty), &fields)) return unknown(o, "the fields of a struct");
        for (n = 0; n < fields.count && fields.items[n] != i->at.decl; n++) {}
    }
    if (info(o, x)->kind != T_PARTS || n >= info(o, x)->count) return unknown(o, "a part of something whole");
    me->value[i->results[0]->id] = kid(o, x, n);
    return true;
}

static bool all_operands(Own *o, Side *me, const IrInst *i, TermInfo t) {
    Term *kids = ONE_NEW_N(&o->arena, Term, i->operand_count + 1);
    for (uint32_t n = 0; n < i->operand_count; n++) kids[n] = val(o, me, i, n);
    if (o->stop) return false;
    t.count = i->operand_count;
    me->value[i->results[0]->id] = term(o, t, kids);
    return true;
}

static bool leave(Own *o, Side *me, const IrInst *i) {
    ONE_VEC(Term) key = {0};
    *ONE_PUSH(&o->arena, &key) = term(o, (TermInfo){.kind = T_TEXT, .a = i->op}, NULL);
    for (uint32_t n = 0; n < i->operand_count; n++) {
        Term t = val(o, me, i, n);
        if (o->stop || !must_hold(o, me, t)) return false;
        if (info(o, t)->kind == T_NAME && is_box(me, info(o, t)->a)) return unknown(o, "a box leaves the function");
        *ONE_PUSH(&o->arena, &key) = t;
        if (i->operands[n]->own == IR_OWNED && !give(o, me, t)) return false;
    }
    for (uint32_t r = 0; r < me->region_count; r++) {
        Region *g = &me->regions[r];
        if (g->kind != R_PARAM) continue;
        const bool filled = g->conv == IR_INDIRECT_INOUT || g->conv == IR_INDIRECT_IN_GUARANTEED || (g->conv == IR_INDIRECT_OUT && i->op == IR_RETURN_OP);
        for (uint32_t n = 0; n < g->count; n++) {
            Term t = now(o, g->leaf[n]);
            if (filled && !t) return wrong(o, "memory of the caller is not set at the end");
            if (!filled && t && has_references(o, t)) return wrong(o, "memory of the caller still holds an object: it leaks");
            if (!filled) continue;
            *ONE_PUSH(&o->arena, &key) = t;
            if (g->conv != IR_INDIRECT_IN_GUARANTEED && !give(o, me, t)) return false;
        }
    }
    for (uint32_t n = 0; n < o->s->name_count; n++) if (me->owns[n]) return wrong(o, "an object is never released: it leaks");
    return event(o, me, E_LEAVE, key.items, key.count) != NULL;
}

/* One instruction that does not end the block. */
static bool step(Own *o, Side *me, const IrInst *i) {
    Term none = 0, *out = i->result_count ? &me->value[i->results[0]->id] : &none;
    Term x = i->operand_count ? val(o, me, i, 0) : 0;
    bool one;
    if (o->stop) return false;
    switch (i->op) {
    case IR_ALLOC_STACK_OP: *out = address(o, new_region(o, me, (Region){.kind = R_LOCAL, .ty = i->at.ty}), 0, i->at.ty); return !o->stop;
    case IR_ALLOC_BOX_OP: {
        /* The name of a box is made for one side only; the other one owns nothing of it. */
        uint32_t name = new_name(o);
        me->owns[name] = 1;
        new_region(o, me, (Region){.kind = R_BOX, .ty = i->at.ty, .box = name});
        *out = term(o, (TermInfo){.kind = T_NAME, .a = name}, NULL);
        return !o->stop;
    }
    case IR_PROJECT_BOX_OP:
        for (uint32_t r = 0; info(o, x)->kind == T_NAME && r < me->region_count; r++)
            if (me->regions[r].kind == R_BOX && me->regions[r].box == info(o, x)->a) return *out = address(o, r, 0, me->regions[r].ty), true;
        return unknown(o, "a box that somebody else made");
    case IR_DEALLOC_STACK_OP:
        if (!must_be_empty(o, me, x)) return false;
        me->regions[info(o, x)->a].kind = R_GONE;
        return true;
    case IR_DEALLOC_BOX_OP:
        for (uint32_t r = 0; info(o, x)->kind == T_NAME && r < me->region_count; r++) {
            Region *b = &me->regions[r];
            if (b->kind != R_BOX || b->box != info(o, x)->a) continue;
            if (!must_be_empty(o, me, address(o, r, 0, b->ty))) return false;
            if (me->owns[b->box] != 1) return wrong(o, "a box is freed that somebody still holds");
            me->owns[b->box] = 0;
            b->kind = R_GONE;
            return true;
        }
        return unknown(o, "a box that somebody else made");
    case IR_STRUCT_ELEMENT_ADDR_OP: case IR_TUPLE_ELEMENT_ADDR_OP: return (*out = part_address(o, x, i->operands[0]->ty, i)) != 0;
    case IR_REF_ELEMENT_ADDR_OP:
        if (!must_hold(o, me, x)) return false;
        *out = term(o, (TermInfo){.kind = T_SHARED, .a = i->op, .p = i->at.decl, .count = 1}, &x);
        return true;
    case IR_BEGIN_ACCESS_OP:
        *out = x;
        if ((i->at.flags & IR_F_DYNAMIC) && info(o, x)->kind == T_ADDR && me->regions[info(o, x)->a].kind != R_PARAM) return unknown(o, "a dynamic access to memory of the function");
        return !(i->at.flags & IR_F_DYNAMIC) || event(o, me, E_ACCESS, (Term[]){x, term(o, (TermInfo){.kind = T_TEXT, .a = (uint32_t)i->at.number}, NULL)}, 2);
    case IR_END_ACCESS_OP: {
        const IrInst *b = i->operands[0]->def;
        return !b || !(b->at.flags & IR_F_DYNAMIC) || event(o, me, E_END_ACCESS, &x, 1);
    }
    case IR_LOAD_OP: case IR_LOAD_BORROW_OP: return load(o, me, i, x);
    case IR_STORE_OP: {
        /* `[trivial]` never holds a reference, so it may be either. */
        Term a = val(o, me, i, 1);
        return !o->stop && write_at(o, me, a, x, (i->at.flags & IR_F_INIT) != 0);
    }
    case IR_COPY_ADDR_OP: { Term a = val(o, me, i, 1); return !o->stop && copy_memory(o, me, i, x, a); }
    case IR_DESTROY_ADDR_OP: return destroy_at(o, me, x);
    case IR_COPY_VALUE_OP: *out = x; return copy(o, me, x);
    case IR_DESTROY_VALUE_OP: return destroy(o, me, x);
    case IR_BEGIN_BORROW_OP: *out = x; return must_hold(o, me, x);
    case IR_MOVE_VALUE_OP: case IR_UPCAST_OP: case IR_UNCHECKED_REF_CAST_OP: *out = x; return true;
    case IR_END_BORROW_OP: case IR_DEBUG_VALUE_OP: return true;
    case IR_FIX_LIFETIME_OP: return i->operands[0]->is_addr || must_hold(o, me, x);
    case IR_STRUCT_OP: case IR_TUPLE_OP: return all_operands(o, me, i, (TermInfo){.kind = T_PARTS});
    case IR_ENUM_OP: return all_operands(o, me, i, (TermInfo){.kind = T_CASE, .p = i->at.decl});
    case IR_STRUCT_EXTRACT_OP: case IR_TUPLE_EXTRACT_OP: return field(o, me, i, x);
    case IR_DESTRUCTURE_STRUCT_OP: case IR_DESTRUCTURE_TUPLE_OP:
        if (info(o, x)->kind != T_PARTS || info(o, x)->count != i->result_count) return unknown(o, "the parts of something whole");
        for (uint32_t n = 0; n < i->result_count; n++) me->value[i->results[n]->id] = kid(o, x, n);
        return true;
    case IR_INIT_FLAG_SET_OP: { Term v = val(o, me, i, 1); return !o->stop && write_at(o, me, x, v, true); }
    case IR_INIT_FLAG_GET_OP: *out = read_at(o, me, x, false, NULL); return !o->stop;
    case IR_INTEGER_LITERAL_OP:
        if (i->at.ty->kind == TY_BUILTIN && sv_eq_cstr(i->at.ty->as.builtin, "Int1")) { *out = number(o, !sv_eq_cstr(i->at.text, "0")); return true; }
        return (*out = pure(o, me, i)) != 0;
    case IR_FLOAT_LITERAL_OP: case IR_STRING_LITERAL_OP: case IR_FUNCTION_REF_OP: case IR_METATYPE_OP:
    case IR_CLASS_METHOD_OP: case IR_WITNESS_METHOD_OP: case IR_VALUE_METATYPE_OP:
        return (*out = pure(o, me, i)) != 0;
    case IR_COND_FAIL_OP:
        if (is_number(o, x, &one) && !one) return true;
        return event(o, me, E_TRAP, (Term[]){x, term(o, (TermInfo){.kind = T_TEXT, .a = 1, .b = text(o, i->at.text)}, NULL)}, 2);
    case IR_HOP_TO_EXECUTOR_OP: return must_hold(o, me, x) && event(o, me, E_HOP, &x, 1);
    case IR_APPLY_OP: return begin_call(o, me, i);
    default: return unknown(o, "this instruction is not known here");
    }
}

/* ---- From block to block ---- */

static void go(Own *o, Side *me, const IrInst *t, uint32_t s, const Term *given, uint32_t given_count) {
    const IrSucc *e = &t->at.succs[s];
    Term *args = ONE_NEW_N(&o->arena, Term, e->count + 1);
    for (uint32_t n = 0; n < e->count; n++) args[n] = val(o, me, t, e->first + n);
    if (given_count + e->count != e->block->params.count) { unknown(o, "an edge with other parameters"); return; }
    for (uint32_t n = 0; n < given_count; n++) me->value[e->block->params.items[n]->id] = given[n];
    for (uint32_t n = 0; n < e->count; n++) me->value[e->block->params.items[given_count + n]->id] = args[n];
    me->at = e->block->first;
}

/* The successor for a value whose case is known. */
static bool switch_known(Own *o, Side *me, const IrInst *t, Term x) {
    const TermInfo c = *info(o, x);
    uint32_t s = UINT32_MAX;
    for (uint32_t n = 0; n < t->at.case_count; n++) if (t->at.cases[n].is_default ? s == UINT32_MAX : t->at.cases[n].decl == c.p) s = n;
    if (s == UINT32_MAX) return unknown(o, "a case without a way");
    if (t->at.cases[s].is_default) { go(o, me, t, s, &x, t->at.succs[s].block->params.count > t->at.succs[s].count); return !o->stop; }
    Term payload = c.count ? kid(o, x, 0) : 0;
    go(o, me, t, s, &payload, c.count && t->at.succs[s].block->params.count > t->at.succs[s].count);
    return !o->stop;
}

/* Runs one side until it does something visible or needs to know more. `asks`: the name it asks about. */
static bool run(Own *o, Side *me, Term *asks, const IrInst **question) {
    bool one;
    for (uint32_t steps = 0; me->at && me->head == me->tail; steps++) {
        const IrInst *i = me->at;
        if (steps > MOST_STEPS) return unknown(o, "goes on and on without doing anything visible");
        if (i->next) {
            if (!step(o, me, i)) return false;
            if (!me->called) me->at = i->next;
            continue;
        }
        switch (i->op) {
        case IR_BR_OP: go(o, me, i, 0, NULL, 0); break;
        case IR_COND_BR_OP: {
            Term x = val(o, me, i, 0);
            if (o->stop) return false;
            if (is_number(o, x, &one)) { go(o, me, i, one ? 0 : 1, NULL, 0); break; }
            if (info(o, x)->kind != T_NUMBER) return unknown(o, "a condition that is worked out");
            *asks = x; *question = i;
            return true;
        }
        case IR_SWITCH_ENUM_OP: {
            Term x = val(o, me, i, 0);
            if (o->stop) return false;
            if (info(o, x)->kind == T_CASE) { if (!switch_known(o, me, i, x)) return false; break; }
            if (info(o, x)->kind != T_NAME) return unknown(o, "a trivial enum");
            *asks = x; *question = i;
            return true;
        }
        case IR_TRY_APPLY_OP: if (!begin_call(o, me, i)) return false; break;
        case IR_RETURN_OP: case IR_THROW_OP: if (!leave(o, me, i)) return false; me->at = i; break;
        case IR_UNREACHABLE_OP: if (!event(o, me, E_STOP, NULL, 0)) return false; break;
        default: return unknown(o, "this end of a block is not known here");
        }
        if (o->stop) return false;
    }
    return !o->stop;
}

/* ---- States ---- */

static void *twin(Own *o, const void *from, size_t size) {
    void *to = arena_alloc(&o->arena, size + 8, 8);
    if (size) memcpy(to, from, size);
    return to;
}

static State *copy_state(Own *o, const State *s) {
    State *c = twin(o, s, sizeof *s);
    c->names = twin(o, s->names, s->name_cap * sizeof *s->names);
    c->reads = twin(o, s->reads, s->read_count * sizeof *s->reads);
    for (uint32_t k = 0; k < o->sides; k++) {
        Side *a = &c->side[k];
        a->value = twin(o, a->value, (a->f->value_count + 1) * sizeof *a->value);
        a->owns = twin(o, a->owns, s->name_cap * sizeof *a->owns);
        a->regions = twin(o, a->regions, a->region_count * sizeof *a->regions);
        for (uint32_t r = 0; r < a->region_count; r++) a->regions[r].leaf = twin(o, a->regions[r].leaf, (a->regions[r].count + 1) * sizeof(Term));
    }
    return c;
}

/* The state written down with names and regions numbered in the order in which one meets them. */
typedef struct Writer { Own *o; char *bytes; uint32_t len, cap, *name_no, names, *region_no, regions, *order; Side *me; } Writer;

static void put(Writer *w, uint32_t x) {
    if (w->o->stop) return;
    if (w->len >= MOST_WRITTEN) { unknown(w->o, "a state that is too large"); return; }
    if (w->len + 4 > w->cap) { w->cap = w->cap ? w->cap * 2 : 1024; w->bytes = realloc(w->bytes, w->cap); if (!w->bytes) abort(); }
    memcpy(w->bytes + w->len, &x, 4);
    w->len += 4;
}
static void put_ptr(Writer *w, const void *p) { uint64_t x = (uintptr_t)p; put(w, (uint32_t)x); put(w, (uint32_t)(x >> 32)); }

static void put_name(Writer *w, uint32_t name) {
    Own *o = w->o;
    const bool first = w->name_no[name] == UINT32_MAX;
    if (first) { w->order[w->names] = name; w->name_no[name] = w->names++; }
    put(w, w->name_no[name]);
    if (!first) return;
    const Name *n = &o->s->names[name];
    put(w, n->lent | n->from_memory << 1 | (n->from_memory && n->epoch == o->s->epoch) << 2);
    for (uint32_t k = 0; k < o->sides; k++) put(w, o->s->side[k].owns[name]);
}

static void put_term(Writer *w, Term t);
static void put_region(Writer *w, uint32_t r) {
    const bool first = w->region_no[r] == UINT32_MAX;
    if (first) w->region_no[r] = w->regions++;
    put(w, w->region_no[r]);
    if (!first) return;
    const Region *g = &w->me->regions[r];
    put(w, g->kind); put(w, g->conv); put_ptr(w, g->ty);
    for (uint32_t n = 0; n < g->count; n++) put_term(w, g->leaf[n]);
    if (g->kind == R_BOX) put_name(w, g->box);
}

static void put_term(Writer *w, Term t) {
    t = now(w->o, t);
    if (!t) { put(w, 0); return; }
    const TermInfo x = *info(w->o, t);
    put(w, x.kind);
    if ((x.kind == T_NAME || x.kind == T_NUMBER) && x.a < w->o->s->name_count) {
        put_name(w, x.a);
        for (uint32_t r = 0; x.kind == T_NAME && r < w->me->region_count; r++)
            if (w->me->regions[r].kind == R_BOX && w->me->regions[r].box == x.a) put_region(w, r);
        return;
    }
    if (x.kind == T_ADDR) { put_region(w, x.a); put(w, x.b); put_ptr(w, x.p); return; }
    put(w, x.a); put(w, x.b); put_ptr(w, x.p); put_ptr(w, x.q); put(w, x.count);
    for (uint32_t n = 0; n < x.count; n++) put_term(w, kid(w->o, t, n));
}

static bool bit(const uint8_t *set, uint32_t n) { return set[n / 8] >> (n % 8) & 1; }

static const uint8_t *needed(Own *o, const Live *l, const IrInst *at) {
    uint8_t *set = twin(o, l->out + (size_t)at->block->id * l->bytes, l->bytes);
    for (const IrInst *i = at; i; i = i->next) for (uint32_t n = 0; n < i->operand_count; n++) set[i->operands[n]->id / 8] |= (uint8_t)(1u << i->operands[n]->id % 8);
    return set;
}

static bool seen_before(Own *o) {
    State *s = o->s;
    Writer w = {.o = o};
    w.name_no = ONE_NEW_N(&o->arena, uint32_t, s->name_count + 1);
    w.order = ONE_NEW_N(&o->arena, uint32_t, s->name_count + 1);
    memset(w.name_no, 0xff, (s->name_count + 1) * sizeof *w.name_no);
    for (uint32_t k = 0; k < o->sides; k++) {
        Side *a = w.me = &s->side[k];
        w.region_no = ONE_NEW_N(&o->arena, uint32_t, a->region_count + 1);
        memset(w.region_no, 0xff, (a->region_count + 1) * sizeof *w.region_no);
        w.regions = 0;
        put_ptr(&w, a->at);
        for (uint32_t r = 0; r < a->region_count; r++) if (a->regions[r].kind == R_PARAM) put_region(&w, r);
        const uint8_t *need = needed(o, &o->live[k], a->at);
        for (uint32_t id = 0; id < a->f->value_count; id++) {
            if (!a->value[id] || !bit(need, id)) continue;
            put(&w, id + 1);
            put_term(&w, a->value[id]);
        }
        put(&w, 0);
        put(&w, a->tail - a->head);
        for (uint32_t e = a->head; e < a->tail; e++) {
            put(&w, a->queue[e].kind); put(&w, a->queue[e].key_count);
            for (uint32_t n = 0; n < a->queue[e].key_count; n++) put_term(&w, a->queue[e].key[n]);
            for (uint32_t n = 0; n < a->queue[e].held_count; n++) put_name(&w, a->queue[e].held[n]);
            put(&w, UINT32_MAX);
        }
    }
    w.me = &s->side[0];
    for (uint32_t n = 0; n < s->read_count; n++) { put_term(&w, s->reads[n].addr); put_term(&w, s->reads[n].value); }
    put(&w, UINT32_MAX);
    /* What is owned but can no longer be reached: on ways that end in `unreachable`. */
    for (uint32_t n = 0; n < s->name_count; n++)
        if (w.name_no[n] == UINT32_MAX && !s->names[n].is && (s->side[0].owns[n] || (o->sides > 1 && s->side[1].owns[n]))) put_name(&w, n);
    if (o->stop) { free(w.bytes); return false; }
    uint64_t h = 7;
    for (uint32_t n = 0; n + 4 <= w.len; n += 4) { uint32_t x; memcpy(&x, w.bytes + n, 4); h = mix(h, x); }
    if ((o->seen_count + 1) * 2 > o->seen_cap) {
        uint32_t cap = o->seen_cap ? o->seen_cap * 2 : 256;
        Seen *all = calloc(cap, sizeof *all);
        if (!all) abort();
        for (uint32_t n = 0; n < o->seen_cap; n++) {
            if (!o->seen[n].bytes) continue;
            uint32_t at = (uint32_t)o->seen[n].hash & (cap - 1);
            while (all[at].bytes) at = (at + 1) & (cap - 1);
            all[at] = o->seen[n];
        }
        free(o->seen);
        o->seen = all;
        o->seen_cap = cap;
    }
    uint32_t at = (uint32_t)h & (o->seen_cap - 1);
    for (; o->seen[at].bytes; at = (at + 1) & (o->seen_cap - 1))
        if (o->seen[at].hash == h && o->seen[at].len == w.len && !memcmp(o->seen[at].bytes, w.bytes, w.len)) { free(w.bytes); return true; }
    o->seen[at] = (Seen){w.bytes, w.len, h};
    o->seen_count++;
    o->bytes += w.cap;
    return false;
}

/* ---- Both sides ---- */

static bool differ(Own *o, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static bool differ(Own *o, const char *fmt, ...) { va_list a; va_start(a, fmt); o->who = 1; say(o, OWN_DIFFERS, fmt, a); va_end(a); return false; }

static const char *const event_names[] = {"a call", "a call that can throw", "the last release of an object", "a check", "an access", "the end of an access",
                                          "a hop", "a write", "the way out", "a stop"};

static bool same_event(Own *o, const Event *a, const Event *b) {
    if (a->kind != b->kind) return differ(o, "%s comes where %s came before", event_names[b->kind], event_names[a->kind]);
    if (a->key_count != b->key_count) return differ(o, "%s has other arguments", event_names[a->kind]);
    for (uint32_t n = 0; n < a->key_count; n++) if (now(o, a->key[n]) != now(o, b->key[n])) return differ(o, "%s: value %u is another one", event_names[a->kind], n);
    if (a->kind == E_STOP) return true;
    if (a->held_count != b->held_count || (a->held_count && memcmp(a->held, b->held, a->held_count * sizeof *a->held)))
        return differ(o, "at %s other objects are held", event_names[a->kind]);
    return true;
}

/* What a call gives back: names that are the same on both sides. The inout memory of each side has the new values. */
static bool finish_call(Own *o, bool threw) {
    State *s = o->s;
    const IrInst *first = s->side[0].called;
    const IrSig *sig = ir_call_sig(o->cx, first, o->generics);
    ONE_VEC(Term) made = {0}, direct = {0};
    if (first->op == IR_TRY_APPLY_OP) note_answer(o, 0, threw);
    for (uint32_t r = 0; r < sig->result_count && !threw; r++) {
        Term t = fresh(o, sig->results[r].ty, 1, (Name){0});
        *ONE_PUSH(&o->arena, sig->results[r].conv == IR_INDIRECT_OUT ? &made : &direct) = t;
        const Ty *ty = sig->results[r].ty;
        if (sig->results[r].conv != IR_INDIRECT_OUT && ty->kind == TY_BUILTIN && sv_eq_cstr(ty->as.builtin, "Int1")) note_answer(o, t, false);
    }
    if (threw) *ONE_PUSH(&o->arena, &direct) = fresh(o, sig->error->ty, 1, (Name){0});
    const uint32_t outs = made.count;
    for (uint32_t n = 1; n < ir_own_operands(first); n++) {
        const IrSlotTy *slot = ir_arg_slot(sig, n - 1);
        if (slot->conv == IR_INDIRECT_INOUT) *ONE_PUSH(&o->arena, &made) = fresh(o, slot->ty, 1, (Name){0});
    }
    if (o->stop) return false;
    for (uint32_t k = 0; k < o->sides; k++) {
        Side *me = &s->side[k];
        const IrInst *i = me->called;
        uint32_t out = 0, inout = outs;
        o->who = (int)k;
        for (uint32_t n = 1; n < ir_own_operands(i) && !o->stop; n++) {
            const IrConv c = ir_arg_slot(sig, n - 1)->conv;
            if (c != IR_INDIRECT_INOUT && (c != IR_INDIRECT_OUT || threw)) continue;
            uint32_t count;
            const Ty *ty;
            Term *at = leaves_at(o, me, val(o, me, i, n), &count, &ty);
            if (at) flatten(o, made.items[c == IR_INDIRECT_OUT ? out++ : inout++], ty, at);
        }
        me->called = NULL;
        if (i->op == IR_TRY_APPLY_OP) { go(o, me, i, threw, direct.items, direct.count); continue; }
        for (uint32_t r = 0; r < i->result_count; r++) me->value[i->results[r]->id] = direct.items[r];
        me->at = i->next;
    }
    return !o->stop;
}

static void later(Own *o, State *s) { *ONE_PUSH(&o->arena, &o->work) = s; }

/* What waits to be compared says that `name` was held: now it was what lies in it, the names from `from` on. */
static void in_its_place(Own *o, Side *me, uint32_t name, uint32_t from) {
    for (uint32_t e = me->head; e < me->tail; e++) {
        Event *q = &me->queue[e];
        uint32_t *held = ONE_NEW_N(&o->arena, uint32_t, o->s->name_count + 1), count = 0;
        bool was = false;
        for (uint32_t n = 0; n < q->held_count; n++) if (q->held[n] == name) was = true; else held[count++] = q->held[n];
        for (uint32_t p = from; was && p < o->s->name_count; p++) if (!o->s->names[p].trivial) held[count++] = p;
        q->held = held;
        q->held_count = count;
    }
}

/* The state goes on once for each answer. */
static bool fork_on(Own *o, Term x, const IrInst *q) {
    State *s = o->s;
    const uint32_t name = info(o, x)->a;
    if (q->op == IR_COND_BR_OP) {
        for (uint32_t one = 0; one < 2; one++) {
            State *c = copy_state(o, s);
            c->names[name].is = number(o, one);
            later(o, c);
        }
        return true;
    }
    DclList cases;
    const Ty *ty = q->operands[0]->ty;
    if (!dcl_cases(o->cx, ty_decl(ty), &cases)) return unknown(o, "the cases of an enum");
    for (uint32_t n = 0; n < cases.count; n++) {
        State *c = copy_state(o, s);
        o->s = c;
        const Ty *payload = dcl_type(o->cx, cases.items[n])->as.func.param_count ? ty_of_member(o->cx, ty, cases.items[n], o->generics) : NULL;
        Term kids[1];
        if (payload) {
            const uint32_t from = c->name_count;
            const Name was = c->names[name];
            kids[0] = fresh(o, payload, 0, (Name){.lent = was.lent, .from_memory = was.from_memory, .epoch = was.epoch});
            /* Holding the enum was holding what is in it. */
            for (uint32_t k = 0; k < o->sides; k++)
                for (uint32_t p = from; p < c->name_count; p++) c->side[k].owns[p] = c->names[p].trivial ? 0 : c->side[k].owns[name];
            for (uint32_t k = 0; k < o->sides; k++) in_its_place(o, &c->side[k], name, from);
        } else {
            for (uint32_t k = 0; k < o->sides; k++) in_its_place(o, &c->side[k], name, c->name_count);
        }
        for (uint32_t k = 0; k < o->sides; k++) c->side[k].owns[name] = 0;
        c->names[name].is = term(o, (TermInfo){.kind = T_CASE, .p = cases.items[n], .count = payload != NULL}, kids);
        o->s = s;
        if (o->stop) return false;
        later(o, c);
    }
    return true;
}

/* One state until it is known, ends or forks. */
static void follow(Own *o, State *s) {
    o->s = s;
    for (;;) {
        Term asks = 0;
        const IrInst *question = NULL;
        for (uint32_t k = 0; k < o->sides && !asks; k++) {
            o->who = (int)k;
            if (!run(o, &s->side[k], &asks, &question)) return;
        }
        o->who = 0;
        if (o->sides > 1 && !asks && !same_event(o, &s->side[0].queue[s->side[0].head], &s->side[1].queue[s->side[1].head])) return;
        if (o->answer.states >= MOST_STATES || o->bytes + o->arena.total_allocated > MOST_BYTES) { unknown(o, "too many states"); return; }
        if (seen_before(o)) { o->answer.ways++; return; }
        if (o->stop) return;
        o->answer.states++;
        if (asks) { fork_on(o, asks, question); return; }
        const Event e = s->side[0].queue[s->side[0].head];
        for (uint32_t k = 0; k < o->sides; k++) if (++s->side[k].head == s->side[k].tail) s->side[k].head = s->side[k].tail = 0;
        s->epoch++;
        s->read_count = 0;
        switch (e.kind) {
        case E_LEAVE: case E_STOP: o->answer.ways++; return;
        case E_CALL: if (!finish_call(o, false)) return; break;
        case E_TRY: {
            State *other = copy_state(o, s);
            later(o, other);
            o->s = other;
            if (!finish_call(o, true)) return;
            o->s = s;
            if (!finish_call(o, false)) return;
            break;
        }
        case E_TRAP:
            if (info(o, now(o, e.key[0]))->kind == T_NUMBER && info(o, now(o, e.key[0]))->a < s->name_count) s->names[info(o, now(o, e.key[0]))->a].is = number(o, false);
            break;
        default: break;
        }
    }
}

/* ---- Start ---- */

static Live find_live(Own *o, const IrFunc *f) {
    Live l = {.bytes = f->value_count / 8 + 1};
    const size_t size = (size_t)l.bytes * (f->block_count + 1);
    uint8_t *in = ONE_NEW_N(&o->arena, uint8_t, size);
    l.out = ONE_NEW_N(&o->arena, uint8_t, size);
    memset(in, 0, size);
    memset(l.out, 0, size);
    for (bool more = true; more;) {
        more = false;
        for (uint32_t n = f->blocks.count; n--;) {
            const IrBlock *b = f->blocks.items[n];
            uint8_t *mine = in + (size_t)b->id * l.bytes, *out = l.out + (size_t)b->id * l.bytes;
            for (uint32_t s = 0; s < b->last->at.succ_count; s++) for (uint32_t k = 0; k < l.bytes; k++) out[k] |= in[(size_t)b->last->at.succs[s].block->id * l.bytes + k];
            uint8_t *next = twin(o, out, l.bytes);
            for (const IrInst *i = b->last; i; i = i->prev) {
                for (uint32_t r = 0; r < i->result_count; r++) next[i->results[r]->id / 8] &= (uint8_t)~(1u << i->results[r]->id % 8);
                for (uint32_t k = 0; k < i->operand_count; k++) next[i->operands[k]->id / 8] |= (uint8_t)(1u << i->operands[k]->id % 8);
            }
            for (uint32_t p = 0; p < b->params.count; p++) next[b->params.items[p]->id / 8] &= (uint8_t)~(1u << b->params.items[p]->id % 8);
            if (memcmp(next, mine, l.bytes)) { more = true; memcpy(mine, next, l.bytes); }
        }
    }
    return l;
}

static bool start(Own *o, const IrFunc *const f[2]) {
    State *s = ONE_NEW(&o->arena, State);
    memset(s, 0, sizeof *s);
    o->s = s;
    s->epoch = 1;
    for (uint32_t k = 0; k < o->sides; k++) {
        Side *me = &s->side[k];
        me->f = f[k];
        me->at = f[k]->blocks.items[0]->first;
        me->value = ONE_NEW_N(&o->arena, Term, f[k]->value_count + 1);
        memset(me->value, 0, (f[k]->value_count + 1) * sizeof *me->value);
        o->live[k] = find_live(o, f[k]);
        if (f[k]->stage != IR_CANONICAL) return unknown(o, "not canonical");
        if (f[k]->decl && f[k]->decl->kind == DCL_INIT && f[k]->sig->param_count && ty_decl(f[k]->sig->params[f[k]->sig->param_count - 1].ty) &&
            ty_decl(f[k]->sig->params[f[k]->sig->param_count - 1].ty)->kind != DCL_STRUCT) return unknown(o, "the init of a class");
    }
    const IrSig *sig = f[0]->sig;
    if (o->sides > 1 && (f[1]->sig != sig || f[1]->generics != f[0]->generics)) return unknown(o, "the functions have other signatures");
    if (sig->coro != IR_CORO_NONE || ir_sig_error_addr(sig)) return unknown(o, "a function of this kind");
    const IrBlock *entry = f[0]->blocks.items[0];
    for (uint32_t p = 0; p < entry->params.count && !o->stop; p++) {
        const IrValue *x = entry->params.items[p];
        const IrSlotTy *slot = ir_arg_slot(sig, p);
        const bool lent = slot->conv == IR_IN_GUARANTEED || slot->conv == IR_INDIRECT_IN_GUARANTEED, unset = slot->conv == IR_INDIRECT_OUT;
        if (slot->conv > IR_INDIRECT_INOUT && !unset) return unknown(o, "a parameter of this kind");
        if (x->own == IR_UNOWNED) return unknown(o, "an unowned parameter");
        const Term t = unset ? 0 : fresh(o, x->ty, !lent, (Name){.lent = lent});
        for (uint32_t k = 0; k < o->sides && !o->stop; k++) {
            Side *me = &s->side[k];
            const uint32_t id = f[k]->blocks.items[0]->params.items[p]->id;
            if (!x->is_addr) { me->value[id] = t; continue; }
            const uint32_t r = new_region(o, me, (Region){.kind = R_PARAM, .conv = slot->conv, .ty = x->ty});
            if (t) flatten(o, t, x->ty, me->regions[r].leaf);
            me->value[id] = address(o, r, 0, x->ty);
        }
    }
    if (o->stop) return false;
    later(o, s);
    return true;
}

static OwnAnswer prove(OneCx *cx, const IrFunc *const f[2], uint32_t sides) {
    Own o = {.cx = cx, .sides = sides, .generics = f[0]->generics};
    arena_init(&o.arena, 64u * 1024u);
    if (start(&o, f))
        while (o.work.count && !o.stop) follow(&o, o.work.items[--o.work.count]);
    for (uint32_t n = 0; n < o.seen_cap; n++) free(o.seen[n].bytes);
    free(o.seen);
    free(o.table);
    arena_free(&o.arena);
    return o.answer;
}

OwnAnswer own_check(OneCx *cx, const IrFunc *f) { return prove(cx, (const IrFunc *const[2]){f, NULL}, 1); }
OwnAnswer own_same(OneCx *cx, const IrFunc *before, const IrFunc *after) { return prove(cx, (const IrFunc *const[2]){before, after}, 2); }
