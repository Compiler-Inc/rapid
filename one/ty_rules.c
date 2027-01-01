/*
 * ty_rules.c: the reasoning about type parameters: which of them are the same type, what they conform to, and what
 * their concrete type or superclass is. See ty_table.h for the idea.
 *
 * Two kinds of facts. Rules rewrite strings of symbols. Props say that the type behind a string is a certain concrete
 * type, or has a certain superclass. Rules are completed by their overlaps; where a prop overlaps a rule or another
 * prop, the two ways to look at the same type give an equation, and that gives new rules and props. The work ends
 * when nothing new follows. It may never end for strange protocols, so it is counted, and then the answer is "not
 * known", as it is in the stock compiler.
 */
#include "ty_table.h"

/* When to give up, see goes_on_for_ever. The stock compiler stops at 4000 rules, 12 steps and 30 levels. */
enum { TY_EFFORT = 4000, TY_EFFORT_EACH = 200, TY_LONGER = 12, TY_DEEPEST = 200 };

typedef enum SymKind { SYM_PROTO = 0, SYM_ASSOC, SYM_PARAM, SYM_NAME, SYM_CLASS } SymKind;

typedef struct SymInfo {
    SymKind kind;
    TyProto *proto;                 /* PROTO, ASSOC */
    StrView name;                   /* ASSOC, NAME */
    uint32_t depth, index;          /* PARAM */
    bool pack;
    ONE_VEC(uint32_t) starts;       /* shared rules whose left side starts with this symbol */
    ONE_VEC(uint32_t) special;      /* those of them that are no `shape` */
    ONE_VEC(uint32_t) inner;        /* ... has it further back */
    ONE_VEC(uint32_t) props;        /* shared props whose key starts with it */
    ONE_VEC(TyProto *) roots;       /* NAME: protocols that declare it without overriding */
} SymInfo;

/* How much there was: protocols, shared rules and props, and which of the older ones died since. */
typedef ONE_VEC(TySym) SymVec;
typedef struct Mark { uint32_t protos, rules, props, dead_rules, dead_props, longest; } Mark;

struct TyRules {
    Arena *arena;
    ONE_VEC(SymInfo) syms;
    TyMap sym_index;                /* number + 1 */
    TySym class_sym;
    ONE_VEC(TyProto *) protos;      /* in the order they were opened */
    TyMap proto_index;
    TyMachine shared;
    uint32_t longest;               /* left side among the shared rules */
    SymVec todo, done;              /* of ty_term_reduced */
    uint32_t batch;                 /* number of the first protocol that is being opened now */
    bool busy;
    uint32_t nesting;               /* questions that came up while protocols were being opened */
    ONE_VEC(uint32_t) dead_rules, dead_props;   /* died while protocols were being opened */
    Mark before_trial;
};

static struct TyRules *rules_of(OneCx *cx) { return ty_table(cx)->rules; }
static SymInfo *sym_info(OneCx *cx, TySym s) { return &rules_of(cx)->syms.items[s]; }

/* ---- Order ---- */

static int sv_order(StrView a, StrView b) {
    uint32_t n = a.len < b.len ? a.len : b.len;
    int c = n ? memcmp(a.ptr, b.ptr, n) : 0;
    return c ? c : (a.len > b.len) - (a.len < b.len);
}

static const Dcl *decl_outside(OneCx *cx, const Dcl *d) {
    const Dcl *p = d->parent;
    return p && p->kind == DCL_EXTENSION ? dcl_nominal(cx, p) : p;
}

static uint32_t decl_depth(OneCx *cx, const Dcl *d) {
    uint32_t n = 0;
    while ((d = decl_outside(cx, d)) && d->kind != DCL_MODULE) n++;
    return n;
}

int ty_decl_compare(OneCx *cx, const Dcl *a, const Dcl *b) {
    if (a == b) return 0;
    uint32_t da = decl_depth(cx, a), db = decl_depth(cx, b);
    if (da != db) return da < db ? -1 : 1;
    const Dcl *pa = decl_outside(cx, a), *pb = decl_outside(cx, b);
    if (pa && pb && pa != pb) {
        int c = da ? ty_decl_compare(cx, pa, pb) : sv_order(pa->name, pb->name);
        if (c) return c;
    }
    return sv_order(a->name, b->name);
}

static uint32_t dependent_length(const Ty *t) {
    uint32_t n = 0;
    for (; t->kind == TY_ASSOC; t = t->as.assoc.base) n++;
    return n;
}

static int compare_heads(const Ty *a, const Ty *b) {
    if (a->kind != b->kind) return (int)a->kind - (int)b->kind;
    if (a->kind != TY_PARAM) return 0;
    if (a->as.param.depth != b->as.param.depth) return a->as.param.depth < b->as.param.depth ? -1 : 1;
    return (a->as.param.index > b->as.param.index) - (a->as.param.index < b->as.param.index);
}

int ty_dependent_compare(OneCx *cx, const Ty *a, const Ty *b) {
    if (a == b) return 0;
    uint32_t na = dependent_length(a), nb = dependent_length(b);
    if (na != nb) return na < nb ? -1 : 1;
    if (!na) return compare_heads(a, b);
    int c = ty_dependent_compare(cx, a->as.assoc.base, b->as.assoc.base);
    if (!c) c = sv_order(a->as.assoc.assoc->name, b->as.assoc.assoc->name);
    return c ? c : ty_decl_compare(cx, a->as.assoc.assoc->parent, b->as.assoc.assoc->parent);
}

/* ---- Symbols ---- */

static bool same_sym(const SymInfo *a, const SymInfo *b) {
    return a->kind == b->kind && a->proto == b->proto && a->depth == b->depth && a->index == b->index && a->pack == b->pack &&
           sv_eq(a->name, b->name);
}

static TySym sym(OneCx *cx, SymInfo want) {
    struct TyRules *r = rules_of(cx);
    uint64_t h = ty_mix_sv(ty_mix(ty_mix(ty_mix_ptr(want.kind + 1u, want.proto), want.depth), want.index * 2u + want.pack), want.name);
    uint32_t at = 0;
    for (const void *v; (v = ty_map_next(&r->sym_index, h, &at)); )
        if (same_sym(&r->syms.items[(uintptr_t)v - 1], &want)) return (TySym)((uintptr_t)v - 1);
    want.name = arena_copy_sv(r->arena, want.name);
    *ONE_PUSH(r->arena, &r->syms) = want;
    ty_map_add(r->arena, &r->sym_index, h, (const void *)(uintptr_t)r->syms.count);
    return r->syms.count - 1;
}

static TySym sym_param(OneCx *cx, uint32_t depth, uint32_t index, bool pack) {
    return sym(cx, (SymInfo){.kind = SYM_PARAM, .depth = depth, .index = index, .pack = pack});
}
static TySym sym_assoc(OneCx *cx, TyProto *p, StrView name) {
    return sym(cx, (SymInfo){.kind = SYM_ASSOC, .proto = p, .name = name});
}
static TySym sym_name(OneCx *cx, StrView name) { return sym(cx, (SymInfo){.kind = SYM_NAME, .name = name}); }

/* Protocols that inherit more come first, so that the string kept for a type knows most about it. */
static int compare_protos(OneCx *cx, const TyProto *a, const TyProto *b) {
    if (a == b) return 0;
    if (a->is_bare != b->is_bare) return a->is_bare ? -1 : 1;
    if (a->bases.count != b->bases.count) return a->bases.count > b->bases.count ? -1 : 1;
    int c = ty_decl_compare(cx, a->decl, b->decl);
    return c ? c : (int)a->is_trial - (int)b->is_trial;
}

static int compare_syms(OneCx *cx, TySym a, TySym b) {
    if (a == b) return 0;
    const SymInfo *x = sym_info(cx, a), *y = sym_info(cx, b);
    if (x->kind != y->kind) return (int)x->kind - (int)y->kind;
    int c = 0;
    if (x->kind == SYM_ASSOC || x->kind == SYM_NAME) c = sv_order(x->name, y->name);
    if (!c && (x->kind == SYM_ASSOC || x->kind == SYM_PROTO)) c = compare_protos(cx, x->proto, y->proto);
    if (x->kind != SYM_PARAM) return c;
    if (x->depth != y->depth) return x->depth < y->depth ? -1 : 1;
    return x->index < y->index ? -1 : 1;
}

/* ---- Strings ---- */

static uint64_t hash_start(void) { return 0x51ab; }
static uint64_t hash_syms(const TySym *s, uint32_t n) {
    uint64_t h = hash_start();
    while (n) h = ty_mix(h, s[--n] + 1u);           /* from the end, see match_end */
    return h;
}

static bool same_syms(const TySym *a, const TySym *b, uint32_t n) { return !n || !memcmp(a, b, n * sizeof *a); }
static bool same_term(TyTerm a, TyTerm b) { return a.n == b.n && same_syms(a.s, b.s, a.n); }
static TyTerm part(TyTerm t, uint32_t from, uint32_t to) { return (TyTerm){t.s + from, to - from}; }

static TyTerm join(Arena *arena, TyTerm a, TyTerm b) {
    TySym *s = ONE_NEW_N(arena, TySym, a.n + b.n + 1);
    if (a.n) memcpy(s, a.s, a.n * sizeof *s);
    if (b.n) memcpy(s + a.n, b.s, b.n * sizeof *s);
    return (TyTerm){s, a.n + b.n};
}
static TyTerm join_sym(OneCx *cx, TyTerm a, TySym b) { return join(cx->scratch, a, (TyTerm){&b, 1}); }
static TyTerm keep(Arena *arena, TyTerm t) { return join(arena, t, (TyTerm){NULL, 0}); }

static int compare_terms(OneCx *cx, TyTerm a, TyTerm b) {
    if (a.n != b.n) return a.n < b.n ? -1 : 1;
    for (uint32_t i = 0; i < a.n; i++) {
        int c = compare_syms(cx, a.s[i], b.s[i]);
        if (c) return c;
    }
    return 0;
}

static const TyRule *find_rule(const TyMachine *m, uint64_t hash, const TySym *s, uint32_t n) {
    for (uint32_t i = m->chain_count ? m->chains[hash & (m->chain_count - 1)] : 0; i; i = m->rules.items[i - 1].next) {
        const TyRule *r = &m->rules.items[i - 1];
        if (!r->dead && r->hash == hash && r->l.n == n && same_syms(r->l.s, s, n)) return r;
    }
    return NULL;
}

static void chain_rule(TyMachine *m, uint32_t number) {
    uint32_t *chain = &m->chains[m->rules.items[number].hash & (m->chain_count - 1)];
    m->rules.items[number].next = *chain;
    *chain = number + 1;
}

static void add_rule(TyMachine *m, TyRule rule) {
    *ONE_PUSH(m->arena, &m->rules) = rule;
    if (m->rules.count <= m->chain_count) {
        chain_rule(m, m->rules.count - 1);
        return;
    }
    m->chain_count = m->chain_count ? m->chain_count * 2 : 16;
    m->chains = ONE_NEW_N(m->arena, uint32_t, m->chain_count);
    for (uint32_t i = 0; i < m->rules.count; i++) chain_rule(m, i);
}

/* The newest rule stands first in its chain. */
static void forget_rules(TyMachine *m, uint32_t count) {
    while (m->rules.count > count) {
        const TyRule *r = &m->rules.items[--m->rules.count];
        m->chains[r->hash & (m->chain_count - 1)] = r->next;
    }
}

/* A rule whose left side is the end of `s`. Own rules start with a parameter, so they are the whole of it. */
static const TyRule *match_end(OneCx *cx, const TyMachine *m, const SymVec *s) {
    const struct TyRules *r = rules_of(cx);
    if (!m->global) {
        const TyRule *own = find_rule(m, hash_syms(s->items, s->count), s->items, s->count);
        if (own) return own;
    }
    uint64_t h = hash_start();
    for (uint32_t n = 1; n <= r->longest && n <= s->count; n++) {
        const TySym *from = s->items + s->count - n;
        h = ty_mix(h, *from + 1u);
        const TyRule *g = find_rule(&r->shared, h, from, n);
        if (g) return g;
    }
    return NULL;
}

static void push_back(Arena *arena, SymVec *todo, TyTerm t) {
    for (uint32_t i = t.n; i--; ) *ONE_PUSH(arena, todo) = t.s[i];
}

/* `t` itself if no rule applies. Nothing here asks anybody else, so one pair of lists is enough for all. */
TyTerm ty_term_reduced(OneCx *cx, TyMachine *m, TyTerm t) {
    struct TyRules *rules = rules_of(cx);
    SymVec *todo = &rules->todo, *done = &rules->done;
    bool changed = false;
    todo->count = done->count = 0;
    push_back(rules->arena, todo, t);
    while (todo->count) {
        *ONE_PUSH(rules->arena, done) = todo->items[--todo->count];
        const TyRule *r = match_end(cx, m, done);
        if (!r) continue;
        changed = true;
        done->count -= r->l.n;
        push_back(rules->arena, todo, r->r);
    }
    return changed ? keep(cx->scratch, (TyTerm){done->items, done->count}) : t;
}

/* ---- Completion of the rules ---- */

static bool contains(TyTerm t, TyTerm what) {
    for (uint32_t i = 0; i + what.n <= t.n; i++)
        if (same_syms(t.s + i, what.s, what.n)) return true;
    return false;
}

static void note_shared_rule(OneCx *cx, uint32_t number, TyTerm l) {
    struct TyRules *r = rules_of(cx);
    if (l.n > r->longest) r->longest = l.n;
    *ONE_PUSH(r->arena, &sym_info(cx, l.s[0])->starts) = number;
    *ONE_PUSH(r->arena, &sym_info(cx, l.s[0])->special) = number;
    for (uint32_t i = 1; i < l.n; i++) *ONE_PUSH(r->arena, &sym_info(cx, l.s[i])->inner) = number;
}

static void equate_terms(OneCx *cx, TyMachine *m, TyTerm a, TyTerm b);

/* Rules that the new one makes reducible are replaced by what is left of them. */
static void replace_rule(OneCx *cx, TyMachine *m, uint32_t number, TyTerm by, uint32_t newest) {
    TyRule *r = &m->rules.items[number];
    if (number == newest || r->dead || !contains(r->l, by)) return;
    r->dead = true;
    if (m->global) *ONE_PUSH(rules_of(cx)->arena, &rules_of(cx)->dead_rules) = number;
    TyTerm left = r->l, right = r->r;
    equate_terms(cx, m, left, right);
}

static uint32_t rules_with(OneCx *cx, TySym s) { return sym_info(cx, s)->starts.count + sym_info(cx, s)->inner.count; }

static void replace_rules(OneCx *cx, TyMachine *m, TyTerm l, uint32_t newest) {
    if (!m->global) {
        /* Strings here start with a parameter, which stands nowhere else, so only longer ones can have `l` in them. */
        for (uint32_t i = 0; l.n < m->longest && i < newest; i++) replace_rule(cx, m, i, l, newest);
        if (l.n > m->longest) m->longest = l.n;
        return;
    }
    TySym rarest = l.s[0];              /* all of them stand in such a rule */
    for (uint32_t i = 1; i < l.n; i++)
        if (rules_with(cx, l.s[i]) < rules_with(cx, rarest)) rarest = l.s[i];
    for (uint32_t i = 0; i < sym_info(cx, rarest)->starts.count; i++)
        replace_rule(cx, m, sym_info(cx, rarest)->starts.items[i], l, newest);
    for (uint32_t i = 0; i < sym_info(cx, rarest)->inner.count; i++)
        replace_rule(cx, m, sym_info(cx, rarest)->inner.items[i], l, newest);
}

/* Not every set of requirements leads to a finite set of rules. One that does not makes ever longer ones, as there are
 * only so many symbols. */
static bool goes_on_for_ever(TyMachine *m, uint32_t length) {
    m->gave_up |= ++m->effort > TY_EFFORT + TY_EFFORT_EACH * m->given || length > m->given_length + TY_LONGER;
    return m->gave_up;
}

static void note_given(TyMachine *m, uint32_t length) {
    m->given++;
    if (length > m->given_length) m->given_length = length;
}

static void equate_terms(OneCx *cx, TyMachine *m, TyTerm a, TyTerm b) {
    if (m->failed) return;
    a = ty_term_reduced(cx, m, a);
    b = ty_term_reduced(cx, m, b);
    int c = compare_terms(cx, a, b);
    if (!c) return;
    if (goes_on_for_ever(m, c > 0 ? a.n : b.n)) {
        m->failed = true;
        return;
    }
    TyRule r = {.l = keep(m->arena, c > 0 ? a : b), .r = keep(m->arena, c > 0 ? b : a)};
    r.hash = hash_syms(r.l.s, r.l.n);
    uint32_t number = m->rules.count;
    add_rule(m, r);
    *ONE_PUSH(m->arena, &m->queue) = number;
    if (m->global) note_shared_rule(cx, number, r.l);
    m->changed = true;
    replace_rules(cx, m, r.l, number);
}

/* `base` with `rest` behind it, or what a rule makes of exactly that. */
static TyTerm joined_step(OneCx *cx, const TyMachine *m, SymVec *room, TyTerm base, TyTerm rest) {
    Arena *arena = rules_of(cx)->arena;
    room->count = 0;
    for (uint32_t i = 0; i < base.n; i++) *ONE_PUSH(arena, room) = base.s[i];
    for (uint32_t i = 0; i < rest.n; i++) *ONE_PUSH(arena, room) = rest.s[i];
    const TyRule *r = find_rule(m, hash_syms(room->items, room->count), room->items, room->count);
    return r ? r->r : (TyTerm){room->items, room->count};
}

/* `x.[P] => x` */
static bool says_conforms(OneCx *cx, const TyRule *r) {
    return r->l.n == r->r.n + 1 && sym_info(cx, r->l.s[r->r.n])->kind == SYM_PROTO && same_syms(r->l.s, r->r.s, r->r.n);
}

/* The end of a's left side is the start of b's: both ways to rewrite the overlap mean the same. */
static void overlap(OneCx *cx, TyMachine *m, TyRule a, uint32_t from, TyRule b) {
    uint32_t common = a.l.n - from;
    if (b.dead || b.l.n <= common || !same_syms(a.l.s + from, b.l.s, common)) return;
    TyTerm start = part(a.l, 0, from), rest = part(b.l, common, b.l.n);
    /* Protocols that inherit many overlap very often, and nearly always one step shows that there is nothing new. */
    if (same_term(joined_step(cx, m, &rules_of(cx)->todo, a.r, rest), joined_step(cx, m, &rules_of(cx)->done, start, b.r)))
        return;
    uint32_t next = m->rules.count;
    equate_terms(cx, m, join(cx->scratch, a.r, rest), join(cx->scratch, start, b.r));
    if (m->rules.count == next || !b.shape || !says_conforms(cx, &a) || !says_conforms(cx, &b)) return;
    TyRule *made = &m->rules.items[next];
    made->covered = says_conforms(cx, made) && same_term(made->r, a.r) && made->l.s[made->l.n - 1] == b.l.s[1];
}

/* Two shared rules meet when the newer one gets its turn. A rule that also met those which it leads to itself could go on
 * with them for ever, before one gets its turn that ends it. */
static void complete_rule(OneCx *cx, TyMachine *m, uint32_t number) {
    const TyMachine *shared = &rules_of(cx)->shared;
    TyRule r = m->rules.items[number];
    for (uint32_t i = 1; i < r.l.n; i++)
        for (uint32_t k = 0; !m->rules.items[number].dead; k++) {
            const SymInfo *s = sym_info(cx, r.l.s[i]);
            bool all = !r.covered || i + 1 < r.l.n;
            if (k >= (all ? s->starts.count : s->special.count)) break;
            uint32_t other = all ? s->starts.items[k] : s->special.items[k];
            if (m->global && other > number) break;
            overlap(cx, m, r, i, shared->rules.items[other]);
        }
    if (!m->global) return;
    TySym first = r.l.s[0];
    for (uint32_t k = 0; k < sym_info(cx, first)->inner.count && !m->rules.items[number].dead; k++) {
        if (sym_info(cx, first)->inner.items[k] > number) break;
        TyRule other = m->rules.items[sym_info(cx, first)->inner.items[k]];
        for (uint32_t i = 1; i < other.l.n && !other.dead; i++)
            if (other.l.s[i] == first && !(r.shape && other.covered && i + 1 == other.l.n)) overlap(cx, m, other, i, r);
    }
}

static void complete(OneCx *cx, TyMachine *m) {
    for (uint32_t i = 0; i < m->queue.count && !m->failed; i++)
        if (!m->rules.items[m->queue.items[i]].dead) complete_rule(cx, m, m->queue.items[i]);
    m->queue.count = 0;
}

/* ---- Strings and types ---- */

const Ty *ty_exist_self(OneCx *cx) { return ty_param(cx, UINT32_MAX, 0, false); }

uint32_t ty_param_index(const GenSig *sig, uint32_t depth, uint32_t index) {
    if (!sig || depth >= sig->depth_count || index >= sig->depth_counts[depth]) return UINT32_MAX;
    for (uint32_t i = 0; i < depth; i++) index += sig->depth_counts[i];
    return index;
}

static uint32_t machine_param(const TyMachine *m, uint32_t depth, uint32_t index) {
    GenSig s = {.depth_counts = m->depth_counts, .depth_count = m->depth_count};
    return ty_param_index(&s, depth, index);
}

static bool owns(const TyMachine *m, const Ty *t) {
    if (!ty_is_param_like(t)) return false;
    const Ty *h = ty_head(t);
    if (h->kind != TY_PARAM) return false;
    if (m->exist) return h->as.param.depth == UINT32_MAX;
    if (m->global) return !h->as.param.depth && !h->as.param.index;
    return machine_param(m, h->as.param.depth, h->as.param.index) != UINT32_MAX;
}

static bool is_on_trial(const TyProto *p) { return p->trial && p->trial->state != TY_PROTO_NEW; }

/* The record that `m` has for a protocol. */
static TyProto *proto_in(OneCx *cx, const TyMachine *m, const Dcl *d) {
    TyProto *p = ty_proto_now(cx, d);
    bool trial = m->trial || (m->global && m->self && m->self->is_trial);
    return trial && p && is_on_trial(p) ? p->trial : p;
}

static bool add_syms(OneCx *cx, const TyMachine *m, const Ty *t, SymVec *out) {
    if (t->kind == TY_PARAM) {
        *ONE_PUSH(cx->scratch, out) = m->global ? m->self->sym
                                                : sym_param(cx, t->as.param.depth, t->as.param.index, t->as.param.is_pack);
        return true;
    }
    if (!add_syms(cx, m, t->as.assoc.base, out)) return false;
    TyProto *p = proto_in(cx, m, t->as.assoc.assoc->parent);
    if (!p) return false;
    if (m->bare && m->bare->decl == p->decl && t->as.assoc.base->kind == TY_PARAM) p = m->bare;
    TySym s = sym_assoc(cx, p, t->as.assoc.assoc->name);
    *ONE_PUSH(cx->scratch, out) = s;
    return true;
}

/* The string of an own parameter or associated type, not reduced. n 0: something in it is not known. */
static TyTerm term_of(OneCx *cx, const TyMachine *m, const Ty *t) {
    SymVec v = {0};
    if (!add_syms(cx, m, t, &v)) return (TyTerm){NULL, 0};
    return (TyTerm){v.items, v.count};
}

bool ty_term_is_type(OneCx *cx, TyTerm t) {
    for (uint32_t i = 0; i < t.n; i++) {
        SymKind k = sym_info(cx, t.s[i])->kind;
        if (k != SYM_ASSOC && (i || (k != SYM_PARAM && k != SYM_PROTO))) return false;
    }
    return t.n != 0;
}

static bool term_conforms(OneCx *cx, TyMachine *m, TyTerm reduced, const TyProto *p) {
    return same_term(ty_term_reduced(cx, m, join_sym(cx, reduced, p->sym)), reduced);
}

/* Several protocols may declare an associated type of that name; types mention the first of those that `base` has. */
static const Ty *prop_at(OneCx *cx, TyMachine *m, TyTerm t, TyPropKind kind);

/* Protocols that the superclass brings do not count if there are others: signatures do not mention them. */
static const Dcl *best_root(OneCx *cx, TyMachine *m, TyTerm base, TySym step) {
    const SymInfo *s = sym_info(cx, step);
    const TyProto *from = s->proto;
    TySym name = sym_name(cx, s->name);
    const Ty *super = prop_at(cx, m, base, TY_PROP_SUPER);
    const Dcl *best = NULL;
    bool best_from_super = false;
    for (uint32_t i = 0; i < sym_info(cx, name)->roots.count; i++) {
        const TyProto *p = sym_info(cx, name)->roots.items[i];
        if (!ty_proto_inherits(from, p) && !term_conforms(cx, m, base, p)) continue;
        const Conf *conf;
        bool from_super = super && ty_conforms_in(cx, super, p->decl, m, &conf) == TY_YES;
        if (best && (from_super != best_from_super ? from_super : ty_decl_compare(cx, p->decl, best->parent) > 0)) continue;
        best = ty_proto_assoc(p, sym_info(cx, name)->name)->root;
        best_from_super = from_super;
    }
    return best;
}

const Ty *ty_term_type(OneCx *cx, TyMachine *m, TyTerm t) {
    const SymInfo *first = sym_info(cx, t.s[0]);
    const Ty *ty;
    TyTerm start = {t.s, 1};
    uint32_t i = 1;
    if (first->kind == SYM_PARAM) {
        ty = ty_param(cx, first->depth, first->index, first->pack);
    } else {
        ty = ty_param(cx, 0, 0, false);         /* the Self of a protocol */
        if (first->kind == SYM_ASSOC) {
            start.s = &first->proto->sym;
            i = 0;
        }
    }
    for (; i < t.n; i++) {
        const Dcl *assoc = best_root(cx, m, i ? part(t, 0, i) : start, t.s[i]);
        if (!assoc) return ty_unknown(cx);
        ty = ty_assoc_raw(cx, ty, assoc);
    }
    return ty;
}

bool ty_rule_conforms(OneCx *cx, TyMachine *m, uint32_t number, TyTerm *key, TyProto **proto) {
    const TyRule r = m->rules.items[number];
    const SymInfo *last = sym_info(cx, r.l.s[r.l.n - 1]);
    if (r.dead || r.l.n < 2 || last->kind != SYM_PROTO || last->proto->is_bare) return false;
    *key = ty_term_reduced(cx, m, r.r);
    if (!ty_term_is_type(cx, *key) || !same_term(*key, ty_term_reduced(cx, m, part(r.l, 0, r.l.n - 1)))) return false;
    *proto = last->proto;
    return true;
}

const Dcl *ty_step_owner(OneCx *cx, TyMachine *m, const Ty *t) {
    TyTerm term = t->kind == TY_ASSOC && owns(m, t) ? term_of(cx, m, t) : (TyTerm){NULL, 0};
    if (!term.n) return NULL;
    TyTerm base = ty_term_reduced(cx, m, part(term, 0, term.n - 1)), r = ty_term_reduced(cx, m, term);
    const SymInfo *last = sym_info(cx, r.s[r.n - 1]);
    return r.n == base.n + 1 && same_syms(r.s, base.s, base.n) && last->kind == SYM_ASSOC ? last->proto->decl : NULL;
}

/* The same without looking for the best declaration: good enough for what is reduced afterwards. */
static const Ty *raw_type(OneCx *cx, TyTerm t) {
    const SymInfo *first = sym_info(cx, t.s[0]);
    const Ty *ty = first->kind == SYM_PARAM ? ty_param(cx, first->depth, first->index, first->pack)
                                            : ty_param(cx, 0, 0, false);
    for (uint32_t i = first->kind == SYM_ASSOC ? 0 : 1; i < t.n; i++) {
        const SymInfo *s = sym_info(cx, t.s[i]);
        if (s->kind != SYM_ASSOC) return NULL;
        const TyProtoAssoc *a = ty_proto_assoc(s->proto, s->name);
        ty = ty_assoc_raw(cx, ty, a->root);
    }
    return ty;
}

/* ---- Props ---- */

typedef struct SelfMapper { TyMapper map; const Ty *self; } SelfMapper;

static const Ty *replace_self(OneCx *cx, TyMapper *m, const Ty *t) {
    if (t->kind == TY_ASSOC) return ty_assoc_raw(cx, replace_self(cx, m, t->as.assoc.base), t->as.assoc.assoc);
    if (t->kind != TY_PARAM) return NULL;
    return t->as.param.depth || t->as.param.index ? t : ((const SelfMapper *)(const void *)m)->self;
}

/* The type a prop gives when `before` stands in front of its key. */
static const Ty *prop_type(OneCx *cx, const TyProp *p, TyTerm before) {
    if (!before.n) return p->type;
    SelfMapper m = {.map = {.leaf = replace_self, .mask = TY_HAS_PARAM | TY_HAS_ASSOC}, .self = raw_type(cx, before)};
    return m.self ? ty_map(cx, &m.map, p->type) : ty_unknown(cx);
}

typedef struct PropWalk { const TyMachine *in; const uint32_t *list; uint32_t count; } PropWalk;

/* The props whose key starts with that symbol. Own keys start with a parameter. */
static PropWalk props_from(OneCx *cx, const TyMachine *m, TySym first) {
    const SymInfo *s = sym_info(cx, first);
    if (s->kind == SYM_PARAM) return (PropWalk){m, NULL, m->props.count};
    return (PropWalk){&rules_of(cx)->shared, s->props.items, s->props.count};
}
static const TyProp *walk_prop(const PropWalk *w, uint32_t i) {
    return &w->in->props.items[w->list ? w->list[i] : i];
}

static bool extends_superclass(OneCx *cx, TyMachine *m, const Ty *cls, const Dcl *base) {
    for (const Ty *t = cls; t && ty_known(t); t = ty_superclass_in(cx, t, m))
        if (ty_decl(t) == base) return true;
    return false;
}

/* What is known about the type behind a reduced string itself, not about a part of it. */
static const Ty *prop_at(OneCx *cx, TyMachine *m, TyTerm t, TyPropKind kind) {
    const Ty *best = NULL;
    for (uint32_t i = 0; i < t.n; i++) {
        PropWalk w = props_from(cx, m, t.s[i]);
        for (uint32_t k = 0; k < w.count; k++) {
            const TyProp *p = walk_prop(&w, k);
            if (p->dead || p->kind != kind || !same_term(p->key, part(t, i, t.n))) continue;
            const Ty *found = prop_type(cx, p, part(t, 0, i));
            if (kind == TY_PROP_CONCRETE) return found;
            if (!best || extends_superclass(cx, m, found, ty_decl(best))) best = found;
        }
    }
    return best;
}

/* ---- Reducing types ---- */

static const Ty *follow(OneCx *cx, TyMachine *m, const Ty *t, TyTerm rest) {
    for (uint32_t i = 0; i < rest.n && ty_known(t); i++) {
        const SymInfo *s = sym_info(cx, rest.s[i]);
        t = ty_assoc_in(cx, t, ty_proto_assoc(s->proto, s->name)->root, m);
    }
    return t;
}

/* If a part of the string is concrete, or takes an associated type from a superclass, the type of the whole. */
static const Ty *through_concrete(OneCx *cx, TyMachine *m, TyTerm done, TyTerm rest) {
    for (uint32_t i = 1; i <= done.n; i++) {
        const Ty *t = prop_at(cx, m, part(done, 0, i), TY_PROP_CONCRETE);
        if (t) return follow(cx, m, ty_reduce_in(cx, t, m), join(cx->scratch, part(done, i, done.n), rest));
    }
    return NULL;
}

/* The associated type `step` of what `key` stands for, as its superclass `super` has it. Those of one name in several
 * protocols are the same type, so the superclass may have it for another protocol that `key` conforms to. */
static const Ty *superclass_assoc(OneCx *cx, TyMachine *m, TyTerm key, const Ty *super, TySym step) {
    const SymInfo *s = sym_info(cx, step);
    const Conf *conf;
    if (ty_conforms_in(cx, super, s->proto->decl, m, &conf) == TY_YES)
        return ty_assoc_in(cx, super, ty_proto_assoc(s->proto, s->name)->root, m);
    StrView name = s->name;
    TySym all = sym_name(cx, name);
    for (uint32_t i = 0; i < sym_info(cx, all)->roots.count; i++) {
        const TyProto *p = sym_info(cx, all)->roots.items[i];
        if (!p->is_bare && term_conforms(cx, m, key, p) && ty_conforms_in(cx, super, p->decl, m, &conf) == TY_YES)
            return ty_assoc_in(cx, super, ty_proto_assoc(p, name)->root, m);
    }
    return ty_unknown(cx);
}

static const Ty *through_superclass(OneCx *cx, TyMachine *m, TyTerm done, TyTerm rest) {
    const Ty *super = prop_at(cx, m, done, TY_PROP_SUPER);
    if (!super) return ty_unknown(cx);
    const Ty *t = superclass_assoc(cx, m, done, ty_reduce_in(cx, super, m), rest.s[0]);
    return ty_known(t) ? follow(cx, m, t, part(rest, 1, rest.n)) : t;
}

static const Ty *resolve(OneCx *cx, TyMachine *m, TyTerm t) {
    TyTerm done = ty_term_reduced(cx, m, part(t, 0, 1));
    for (uint32_t i = 1; ; i++) {
        const Ty *concrete = through_concrete(cx, m, done, part(t, i, t.n));
        if (concrete) return concrete;
        if (i == t.n) return ty_term_type(cx, m, done);
        const SymInfo *s = sym_info(cx, t.s[i]);
        if (!term_conforms(cx, m, done, s->proto) || prop_at(cx, m, done, TY_PROP_SUPER)) {
            const Ty *super = through_superclass(cx, m, done, part(t, i, t.n));
            if (ty_known(super) || !term_conforms(cx, m, done, s->proto)) return super;
        }
        done = ty_term_reduced(cx, m, join_sym(cx, done, t.s[i]));
    }
}

typedef struct ReduceMapper { TyMapper map; TyMachine *m; } ReduceMapper;

static const Ty *reduce_foreign(OneCx *cx, TyMachine *m, const Ty *t) {
    TyMachine *home;
    const Ty *own;
    if (t->kind != TY_ASSOC) return NULL;
    if (!ty_home(cx, t, m, &home, &own)) return m && !m->exist ? ty_unknown(cx) : t;
    const Ty *r = ty_reduce_in(cx, own, home);
    return r == own ? t : ty_from_home(cx, t, r, m);
}

static const Ty *reduce_leaf(OneCx *cx, TyMapper *map, const Ty *t);

/* What stands in it means its own parameters, not those around it. */
static const Ty *reduce_lfunc(OneCx *cx, const Ty *t) {
    TyMachine *own = ty_machine(t->as.lfunc->generics);
    ReduceMapper r = {.map = {.leaf = reduce_leaf, .mask = TY_HAS_ASSOC | TY_HAS_PARAM, .env = own, .inside_lfunc = true},
                      .m = own};
    return ty_map_parts(cx, &r.map, t);
}

static const Ty *reduce_leaf(OneCx *cx, TyMapper *map, const Ty *t) {
    TyMachine *m = ((ReduceMapper *)(void *)map)->m;
    if (t->kind == TY_LFUNC && t->as.lfunc->generics) return reduce_lfunc(cx, t);
    if (!ty_is_param_like(t)) return NULL;
    if (!m || !owns(m, t)) return ty_head(t)->kind == TY_PARAM ? t : reduce_foreign(cx, m, t);
    TyTerm term = term_of(cx, m, t);
    return term.n ? resolve(cx, m, term) : ty_unknown(cx);
}

const Ty *ty_reduce_in(OneCx *cx, const Ty *t, TyMachine *m) {
    if (!(t->flags & (TY_HAS_ASSOC | TY_HAS_PARAM))) return t;
    if (m && m->depth > TY_DEEPEST) m->failed = true;
    if (m && m->depth && m->failed) return ty_unknown(cx);  /* at once: a type can have itself in it more than once */
    if (m) m->depth++;
    ReduceMapper r = {.map = {.leaf = reduce_leaf, .mask = TY_HAS_ASSOC | TY_HAS_PARAM, .env = m}, .m = m};
    t = ty_map(cx, &r.map, t);
    if (m) m->depth--;
    return t;
}

static const Ty *name_leaf(OneCx *cx, TyMapper *map, const Ty *t) {
    TyMachine *m = ((ReduceMapper *)(void *)map)->m;
    if (!ty_is_param_like(t)) return NULL;
    if (t->kind != TY_ASSOC) return t;
    const Ty *base = name_leaf(cx, map, t->as.assoc.base);
    const Dcl *assoc = t->as.assoc.assoc;
    const Ty *whole = ty_assoc_raw(cx, base, assoc);
    if (!ty_known(whole) || ty_known(ty_reduce_in(cx, whole, m))) return whole;
    TySym name = sym_name(cx, assoc->name);
    for (uint32_t i = 0; i < sym_info(cx, name)->roots.count; i++) {
        const TyProto *p = sym_info(cx, name)->roots.items[i];
        const Ty *other = p->is_bare ? NULL : ty_assoc_raw(cx, base, ty_proto_assoc(p, assoc->name)->root);
        if (other && ty_known(ty_reduce_in(cx, other, m))) return other;
    }
    return whole;
}

const Ty *ty_by_name(OneCx *cx, const Ty *t, TyMachine *m) {
    ReduceMapper r = {.map = {.leaf = name_leaf, .mask = TY_HAS_ASSOC, .env = m}, .m = m};
    return ty_map(cx, &r.map, t);
}

/* ---- Equations between types ---- */

static void equate(OneCx *cx, TyMachine *m, const Ty *a, const Ty *b);
static void demand(OneCx *cx, TyMachine *m, const GenReq *req);

typedef struct FindMapper { TyMapper map; TyMachine *m; TyTerm key; bool found; } FindMapper;

static const Ty *find_leaf(OneCx *cx, TyMapper *map, const Ty *t) {
    FindMapper *f = (FindMapper *)(void *)map;
    if (!owns(f->m, t)) return NULL;
    TyTerm term = ty_term_reduced(cx, f->m, term_of(cx, f->m, t));
    f->found |= term.n >= f->key.n && same_syms(term.s, f->key.s, f->key.n);
    return t;
}

static bool mentions(OneCx *cx, TyMachine *m, const Ty *t, TyTerm key) {
    FindMapper f = {.map = {.leaf = find_leaf, .mask = TY_HAS_ASSOC | TY_HAS_PARAM, .env = m}, .m = m, .key = key};
    ty_map(cx, &f.map, t);
    return f.found;
}

static void kill_prop(OneCx *cx, TyMachine *m, uint32_t number) {
    if (m->props.items[number].dead) return;
    m->props.items[number].dead = true;
    if (m->global) *ONE_PUSH(rules_of(cx)->arena, &rules_of(cx)->dead_props) = number;
}

static void add_prop(OneCx *cx, TyMachine *m, TyTerm key, TyPropKind kind, const Ty *type) {
    /* `T == Box<T>` has no end; `T: Base<T>` is a superclass like any other. */
    if ((kind == TY_PROP_CONCRETE && mentions(cx, m, type, key)) || goes_on_for_ever(m, key.n)) {
        m->failed = true;
        return;
    }
    TyProp p = {.key = keep(m->arena, key), .kind = kind, .type = type};
    *ONE_PUSH(m->arena, &m->props) = p;
    if (m->global) *ONE_PUSH(rules_of(cx)->arena, &sym_info(cx, key.s[0])->props) = m->props.count - 1;
    m->changed = true;
}

static void equate_lists(OneCx *cx, TyMachine *m, const Ty *const *a, const Ty *const *b, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) equate(cx, m, a[i], b[i]);
}

static bool equate_funcs(OneCx *cx, TyMachine *m, const TyFunc *a, const TyFunc *b) {
    TyFunc like = *b;
    TyParam *params = ONE_NEW_N(cx->scratch, TyParam, b->param_count + 1);
    if (a->param_count != b->param_count || !a->thrown != !b->thrown || !a->global_actor != !b->global_actor)
        return false;
    for (uint32_t i = 0; i < b->param_count; i++) {
        params[i] = b->params[i];
        params[i].type = a->params[i].type;
    }
    like.params = params;
    like.result = a->result;
    like.thrown = a->thrown;
    like.global_actor = a->global_actor;
    if (ty_func(cx, &like) != ty_func(cx, a)) return false;     /* differs in more than types */
    for (uint32_t i = 0; i < b->param_count; i++) equate(cx, m, a->params[i].type, b->params[i].type);
    equate(cx, m, a->result, b->result);
    if (a->thrown) equate(cx, m, a->thrown, b->thrown);
    if (a->global_actor) equate(cx, m, a->global_actor, b->global_actor);
    return true;
}

static bool equate_tuples(OneCx *cx, TyMachine *m, const Ty *a, const Ty *b) {
    if (a->as.tuple.count != b->as.tuple.count) return false;
    for (uint32_t i = 0; i < a->as.tuple.count; i++)
        if (!sv_eq(a->as.tuple.elems[i].label, b->as.tuple.elems[i].label)) return false;
    for (uint32_t i = 0; i < a->as.tuple.count; i++)
        equate(cx, m, a->as.tuple.elems[i].type, b->as.tuple.elems[i].type);
    return true;
}

static bool equate_exists(OneCx *cx, TyMachine *m, const Ty *a, const Ty *b) {
    if (a->as.exist.proto_count != b->as.exist.proto_count || a->as.exist.req_count != b->as.exist.req_count ||
        !a->as.exist.superclass != !b->as.exist.superclass || a->as.exist.any_object != b->as.exist.any_object ||
        a->as.exist.inverses != b->as.exist.inverses)
        return false;
    for (uint32_t i = 0; i < a->as.exist.proto_count; i++)
        if (a->as.exist.protos[i] != b->as.exist.protos[i]) return false;
    for (uint32_t i = 0; i < a->as.exist.req_count; i++) {
        if (a->as.exist.reqs[i].subject != b->as.exist.reqs[i].subject) return false;
        equate(cx, m, a->as.exist.reqs[i].type, b->as.exist.reqs[i].type);
    }
    if (a->as.exist.superclass) equate(cx, m, a->as.exist.superclass, b->as.exist.superclass);
    return true;
}

/* Two different concrete types that have to be one. False: they never are. */
static bool equate_parts(OneCx *cx, TyMachine *m, const Ty *a, const Ty *b) {
    if (a->kind != b->kind || a->meta != b->meta) return false;
    switch (a->kind) {
    case TY_NOMINAL:
        if (a->as.nominal.decl != b->as.nominal.decl || a->as.nominal.arg_count != b->as.nominal.arg_count) return false;
        equate_lists(cx, m, a->as.nominal.args, b->as.nominal.args, a->as.nominal.arg_count);
        return true;
    case TY_TUPLE: return equate_tuples(cx, m, a, b);
    case TY_FUNC: return equate_funcs(cx, m, &a->as.func, &b->as.func);
    case TY_EXIST: return equate_exists(cx, m, a, b);
    case TY_METATYPE: case TY_EXIST_META: case TY_PACK_EXPANSION:
        equate(cx, m, a->as.inner, b->as.inner);
        return true;
    case TY_PACK:
        if (a->as.pack.count != b->as.pack.count) return false;
        equate_lists(cx, m, a->as.pack.elems, b->as.pack.elems, a->as.pack.count);
        return true;
    default: return false;
    }
}

static bool is_pack(const Ty *t) { return ty_head(t)->kind == TY_PARAM && ty_head(t)->as.param.is_pack; }

static uint32_t shape_root(TyMachine *m, uint32_t p) {
    while (m->shapes[p] != p) p = m->shapes[p] = m->shapes[m->shapes[p]];
    return p;
}

bool ty_same_shape(TyMachine *m, uint32_t a, uint32_t b) { return shape_root(m, a) == shape_root(m, b); }

uint32_t ty_machine_param(const TyMachine *m, const Ty *t) {
    const Ty *h = ty_head(t);
    return machine_param(m, h->as.param.depth, h->as.param.index);
}

static void join_shapes(TyMachine *m, const Ty *a, const Ty *b) {
    if (m->global || m->exist || !is_pack(a) || !is_pack(b)) return;
    uint32_t x = shape_root(m, ty_machine_param(m, a)), y = shape_root(m, ty_machine_param(m, b));
    if (x == y) return;
    m->shapes[x < y ? y : x] = x < y ? x : y;
    m->changed = true;
}

static void equate(OneCx *cx, TyMachine *m, const Ty *a, const Ty *b) {
    if (m->failed) return;
    a = ty_reduce_in(cx, a, m);
    b = ty_reduce_in(cx, b, m);
    if (!ty_known(a) || !ty_known(b)) {
        m->unresolved = true;
        return;
    }
    if (a == b) return;
    bool own_a = owns(m, a), own_b = owns(m, b);
    if (own_a && own_b) {
        if (is_pack(a) != is_pack(b)) m->failed = true;
        equate_terms(cx, m, term_of(cx, m, a), term_of(cx, m, b));
    } else if (own_a || own_b) {
        const Ty *param = own_a ? a : b;
        add_prop(cx, m, ty_term_reduced(cx, m, term_of(cx, m, param)), TY_PROP_CONCRETE, own_a ? b : a);
    } else if (!equate_parts(cx, m, a, b) && !m->exist) {
        m->failed = true;
    }
}

/* `t` is `cls` or a subclass of it. */
static bool equate_superclass(OneCx *cx, TyMachine *m, const Ty *t, const Ty *cls) {
    for (; t && ty_known(t); t = ty_superclass_in(cx, t, m))
        if (ty_decl(t) == ty_decl(cls)) {
            equate(cx, m, t, cls);
            return true;
        }
    if (t) m->unresolved = true;
    return false;
}

static void demand_class(OneCx *cx, TyMachine *m, const Ty *t);

static void demand_superclass(OneCx *cx, TyMachine *m, const Ty *t, const Ty *cls) {
    t = ty_reduce_in(cx, t, m);
    cls = ty_reduce_in(cx, cls, m);
    if (!ty_known(t) || !ty_known(cls) || !ty_decl(cls)) {
        m->unresolved = true;
        return;
    }
    if (!owns(m, t)) {
        if (!equate_superclass(cx, m, t, cls)) m->failed |= !m->unresolved && !m->exist;
        return;
    }
    TyTerm key = ty_term_reduced(cx, m, term_of(cx, m, t));
    const Ty *old = prop_at(cx, m, key, TY_PROP_SUPER);
    if (old) {
        old = ty_reduce_in(cx, old, m);
        if (equate_superclass(cx, m, old, cls)) return;
        if (!equate_superclass(cx, m, cls, old)) {
            m->failed |= !m->unresolved;
            return;
        }
        for (uint32_t i = 0; i < m->props.count; i++)
            if (m->props.items[i].kind == TY_PROP_SUPER && same_term(m->props.items[i].key, key))
                kill_prop(cx, m, i);
    }
    add_prop(cx, m, key, TY_PROP_SUPER, cls);
    equate_terms(cx, m, join_sym(cx, key, rules_of(cx)->class_sym), key);
}

static void note_conformance(OneCx *cx, TyMachine *m, TyTerm key, TyProto *p) {
    if (m->global) return;
    for (uint32_t i = 0; i < m->confs.count; i++)
        if (m->confs.items[i].proto == p && same_term(m->confs.items[i].key, key)) return;
    TyRawConf c = {keep(m->arena, key), p};
    *ONE_PUSH(m->arena, &m->confs) = c;
    (void)cx;
}

static void demand_class(OneCx *cx, TyMachine *m, const Ty *t) {
    t = ty_reduce_in(cx, t, m);
    if (!ty_known(t)) {
        m->unresolved = true;
    } else if (owns(m, t)) {
        TyTerm key = ty_term_reduced(cx, m, term_of(cx, m, t));
        note_conformance(cx, m, key, NULL);
        equate_terms(cx, m, join_sym(cx, key, rules_of(cx)->class_sym), key);
    } else if (!m->exist && !ty_is_class_in(cx, t, m)) {
        m->failed = true;
    }
}

static bool is_implicit_protocol(OneCx *cx, const Dcl *p) {
    return dcl_is_known(cx, p, DCL_K_COPYABLE) || dcl_is_known(cx, p, DCL_K_ESCAPABLE);
}

/* The conditions of a conditional conformance become demands of their own. */
static void demand_conditions(OneCx *cx, TyMachine *m, const DclConf *conf, const Ty *cls) {
    const GenSig *sig = conf->sig;
    if (!conf->conditional || !sig || m->stated_only) return;
    if (sig->param_count != cls->as.nominal.arg_count) {
        m->failed = true;
        return;
    }
    for (uint32_t i = 0; i < sig->req_count && !m->failed; i++) {
        GenReq r = sig->reqs[i];
        r.subject = ty_subst_types_in(cx, r.subject, sig, cls->as.nominal.args, m);
        if (r.type) r.type = ty_subst_types_in(cx, r.type, sig, cls->as.nominal.args, m);
        demand(cx, m, &r);
    }
}

static bool has_term(const TyTerm *terms, uint32_t count, TyTerm t) {
    for (uint32_t i = 0; i < count; i++)
        if (same_term(terms[i], t)) return true;
    return false;
}

/* Everything is copyable by itself but the associated types that a protocol says may be not. */
static void demand_copyable(OneCx *cx, TyMachine *m, const Ty *t, bool escapable) {
    t = ty_reduce_in(cx, t, m);
    if (m->global || !ty_known(t) || !owns(m, t)) return;
    TyTerm key = ty_term_reduced(cx, m, term_of(cx, m, t));
    if (escapable && !has_term(m->escapable.items, m->escapable.count, key))
        *ONE_PUSH(m->arena, &m->escapable) = keep(m->arena, key);
    if (!escapable && !has_term(m->copyable.items, m->copyable.count, key))
        *ONE_PUSH(m->arena, &m->copyable) = keep(m->arena, key);
}

static void demand_conformance(OneCx *cx, TyMachine *m, const Ty *t, const Dcl *proto) {
    if (is_implicit_protocol(cx, proto)) {
        demand_copyable(cx, m, t, dcl_is_known(cx, proto, DCL_K_ESCAPABLE));
        return;
    }
    t = ty_reduce_in(cx, t, m);
    if (!ty_known(t)) {
        m->unresolved = true;
        return;
    }
    if (owns(m, t)) {
        TyProto *p = proto_in(cx, m, proto);
        if (!p) {
            m->failed = true;
            return;
        }
        TyTerm key = ty_term_reduced(cx, m, term_of(cx, m, t));
        note_conformance(cx, m, key, p);
        equate_terms(cx, m, join_sym(cx, key, p->sym), key);
        return;
    }
    if (m->exist) return;
    const DclConf *stated;
    const Ty *cls;
    if (proto->flags & DCL_F_MARKER) {
        /* An equality can turn a Sendable subject into a tuple or a
         * conditional conformer. Its components still have requirements. */
        if (!m->stated_only && ty_is_dependent(t) && dcl_is_known(cx, proto, DCL_K_SENDABLE)) {
            if (ty_is(t, TY_TUPLE)) {
                for (uint32_t i = 0; i < t->as.tuple.count && !m->failed; ++i)
                    demand_conformance(cx, m, t->as.tuple.elems[i].type, proto);
            } else if (ty_is(t, TY_NOMINAL) && ty_stated(cx, t, proto, &stated, &cls, m) == TY_YES) {
                demand_conditions(cx, m, stated, cls);
            }
        }
        return;
    }
    if (ty_is(t, TY_NOMINAL)) {
        if (ty_stated(cx, t, proto, &stated, &cls, m) != TY_YES) m->failed = true;
        else demand_conditions(cx, m, stated, cls);
        return;
    }
    const Conf *conf;
    if (ty_conforms_in(cx, t, proto, m, &conf) != TY_YES) m->failed = true;
}

static void demand(OneCx *cx, TyMachine *m, const GenReq *r) {
    if (m->failed) return;
    if (!r->subject || !ty_known(r->subject) || (r->type && !ty_known(r->type))) {
        m->unresolved = true;
        return;
    }
    switch (r->kind) {
    case GEN_CONFORMS: demand_conformance(cx, m, r->subject, r->proto); break;
    case GEN_ANY_OBJECT: demand_class(cx, m, r->subject); break;
    case GEN_SUPERCLASS: demand_superclass(cx, m, r->subject, r->type); break;
    case GEN_SAME_TYPE: equate(cx, m, r->subject, r->type); break;
    case GEN_SAME_SHAPE:
        if (owns(m, r->subject) && owns(m, r->type)) join_shapes(m, r->subject, r->type);
        break;
    case GEN_INVERSE: break;
    }
}

/* ---- Where props meet rules and each other ---- */

/* What `rest` leads to from a concrete type or a superclass. NULL: nothing to compare. */
static const Ty *walk_from(OneCx *cx, TyMachine *m, const Ty *t, TyPropKind kind, TyTerm rest) {
    for (uint32_t i = 0; i < rest.n; i++) {
        const SymInfo *s = sym_info(cx, rest.s[i]);
        bool bound = kind == TY_PROP_SUPER && !i;
        const Conf *conf;
        if (s->kind == SYM_NAME) return NULL;
        if (s->kind == SYM_CLASS && !bound) demand_class(cx, m, t);
        if (s->kind == SYM_PROTO && !bound) demand_conformance(cx, m, t, s->proto->decl);
        if (s->kind != SYM_ASSOC) {
            if (bound) return NULL;
            continue;
        }
        t = ty_reduce_in(cx, t, m);
        if (bound && ty_conforms_in(cx, t, s->proto->decl, m, &conf) != TY_YES) return NULL;
        t = ty_assoc_in(cx, t, ty_proto_assoc(s->proto, s->name)->root, m);
        if (!ty_known(t)) return t;
    }
    return t;
}

static void apply_prop(OneCx *cx, TyMachine *m, const Ty *at, TyPropKind kind, const Ty *type) {
    if (!at) return;
    if (kind == TY_PROP_CONCRETE) equate(cx, m, at, type);
    else demand_superclass(cx, m, at, type);
}

/* A right side may still say that it conforms to something, until rules that came later are applied. */
static const Ty *reduced_type(OneCx *cx, TyMachine *m, TyTerm t) { return raw_type(cx, ty_term_reduced(cx, m, t)); }

static void rule_meets_prop(OneCx *cx, TyMachine *m, TyRule r, uint32_t from, TyProp p) {
    uint32_t n = r.l.n - from, common = n < p.key.n ? n : p.key.n;
    if (p.dead || !same_syms(r.l.s + from, p.key.s, common)) return;
    const Ty *type = prop_type(cx, &p, part(r.l, 0, from));
    if (p.key.n >= n) {
        apply_prop(cx, m, reduced_type(cx, m, join(cx->scratch, r.r, part(p.key, n, p.key.n))), p.kind, type);
        return;
    }
    const Ty *other = walk_from(cx, m, type, p.kind, part(r.l, from + p.key.n, r.l.n));
    const Ty *here = other ? reduced_type(cx, m, r.r) : NULL;
    if (here) equate(cx, m, here, other);
}

static void prop_meets_rule(OneCx *cx, TyMachine *m, TyProp p, uint32_t from, TyRule r) {
    uint32_t common = p.key.n - from;
    if (r.dead || r.l.n <= common || !same_syms(p.key.s + from, r.l.s, common)) return;
    const Ty *other = walk_from(cx, m, p.type, p.kind, part(r.l, common, r.l.n));
    const Ty *here = other ? reduced_type(cx, m, join(cx->scratch, part(p.key, 0, from), r.r)) : NULL;
    if (here) equate(cx, m, here, other);
}

static void prop_meets_prop(OneCx *cx, TyMachine *m, TyProp p, uint32_t from, TyProp q) {
    uint32_t n = p.key.n - from, common = n < q.key.n ? n : q.key.n;
    if (q.dead || !same_syms(p.key.s + from, q.key.s, common)) return;
    const Ty *type = prop_type(cx, &q, part(p.key, 0, from));
    if (n == q.key.n && p.kind == TY_PROP_SUPER) apply_prop(cx, m, raw_type(cx, p.key), q.kind, type);
    else if (n == q.key.n) apply_prop(cx, m, p.type, q.kind, type);
    else if (n < q.key.n) apply_prop(cx, m, walk_from(cx, m, p.type, p.kind, part(q.key, n, q.key.n)), q.kind, type);
    else apply_prop(cx, m, walk_from(cx, m, type, q.kind, part(p.key, from + q.key.n, p.key.n)), p.kind, p.type);
}

static void enter_context(OneCx *cx, TyMachine *m, TySym first) {
    if (m->global) m->self = sym_info(cx, first)->proto;
}

static void check_rule(OneCx *cx, TyMachine *m, uint32_t number) {
    TyRule r = m->rules.items[number];
    enter_context(cx, m, r.l.s[0]);
    for (uint32_t i = 0; i < r.l.n; i++)
        for (uint32_t k = 0; !m->failed; k++) {
            PropWalk w = props_from(cx, m, r.l.s[i]);
            if (k >= w.count || m->rules.items[number].dead) break;
            rule_meets_prop(cx, m, r, i, *walk_prop(&w, k));
        }
}

static void check_prop_with_rules(OneCx *cx, TyMachine *m, uint32_t number) {
    TyProp p = m->props.items[number];
    const TyMachine *shared = &rules_of(cx)->shared;
    for (uint32_t i = 1; i < p.key.n; i++)
        for (uint32_t k = 0; k < sym_info(cx, p.key.s[i])->starts.count && !m->failed; k++)
            prop_meets_rule(cx, m, p, i, shared->rules.items[sym_info(cx, p.key.s[i])->starts.items[k]]);
}

static void check_prop(OneCx *cx, TyMachine *m, uint32_t number) {
    TyProp p = m->props.items[number];
    enter_context(cx, m, p.key.s[0]);
    TyTerm key = ty_term_reduced(cx, m, p.key);
    const Ty *type = ty_reduce_in(cx, p.type, m);
    if (!same_term(key, p.key) || (type != p.type && ty_known(type))) {
        kill_prop(cx, m, number);
        apply_prop(cx, m, raw_type(cx, key), p.kind, type);
        return;
    }
    check_prop_with_rules(cx, m, number);
    for (uint32_t i = 0; i < p.key.n; i++)
        for (uint32_t k = 0; !m->failed; k++) {
            PropWalk w = props_from(cx, m, p.key.s[i]);
            if (k >= w.count || m->props.items[number].dead) break;
            const TyProp *q = walk_prop(&w, k);
            if (i || q != &m->props.items[number]) prop_meets_prop(cx, m, p, i, *q);
        }
}

/* Packs behind equal types have equal lengths. */
static void check_shapes(OneCx *cx, TyMachine *m) {
    for (uint32_t i = 0; i < m->rules.count; i++) {
        const TyRule r = m->rules.items[i];
        if (r.dead || !ty_term_is_type(cx, r.l)) continue;
        TyTerm right = ty_term_reduced(cx, m, r.r);
        if (ty_term_is_type(cx, right)) join_shapes(m, raw_type(cx, r.l), raw_type(cx, right));
    }
}

static void check_all(OneCx *cx, TyMachine *m, uint32_t first_rule, uint32_t first_prop) {
    for (uint32_t i = first_rule; i < m->rules.count && !m->failed; i++)
        if (!m->rules.items[i].dead) check_rule(cx, m, i);
    for (uint32_t i = first_prop; i < m->props.count && !m->failed; i++)
        if (!m->props.items[i].dead) check_prop(cx, m, i);
    if (!m->global && !m->exist) check_shapes(cx, m);
}

/* ---- Machines of signatures ---- */

TyMachine *ty_machine_new(Arena *arena, const uint32_t *depth_counts, uint32_t depth_count, const GenParam *params,
                          uint32_t param_count) {
    TyMachine *m = ONE_NEW(arena, TyMachine);
    m->arena = arena;
    m->depth_counts = depth_counts;
    m->depth_count = depth_count;
    m->params = params;
    m->param_count = param_count;
    m->shapes = ONE_NEW_N(arena, uint32_t, param_count + 1);
    for (uint32_t i = 0; i < param_count; i++) m->shapes[i] = i;
    return m;
}

/* Requirements between parameters alone, as strings: `U.B: P` may only make sense because of `T.A == U`, so nothing
 * can be looked up yet. */
static void add_plain(OneCx *cx, TyMachine *m, const GenReq *r) {
    note_given(m, r->subject ? ty_depth(r->subject) : 0);
    if (r->type && ty_depth(r->type) > m->given_length) m->given_length = ty_depth(r->type);
    if (!r->subject || !owns(m, r->subject)) return;
    if (r->kind != GEN_CONFORMS && r->kind != GEN_ANY_OBJECT && r->kind != GEN_SAME_TYPE) return;
    TyTerm key = term_of(cx, m, r->subject);
    if (r->kind == GEN_CONFORMS && is_implicit_protocol(cx, r->proto)) return;
    TyProto *p = r->kind == GEN_CONFORMS ? proto_in(cx, m, r->proto) : NULL;
    if (!key.n || (r->kind == GEN_CONFORMS && !p)) {
        m->failed = true;
    } else if (r->kind != GEN_SAME_TYPE) {
        equate_terms(cx, m, join_sym(cx, key, p ? p->sym : rules_of(cx)->class_sym), key);
    } else if (r->type && owns(m, r->type)) {
        TyTerm other = term_of(cx, m, r->type);
        if (other.n && is_pack(r->subject) == is_pack(r->type)) equate_terms(cx, m, key, other);
        else m->failed = true;
    }
}

/* Whether no parameter by itself has another type that stands for it. */
static bool params_stay(OneCx *cx, const TyMachine *m) {
    for (uint32_t i = 0; i < m->rules.count; i++)
        if (!m->rules.items[i].dead && m->rules.items[i].l.n == 1) return false;
    for (uint32_t i = 0; i < m->props.count; i++)
        if (!m->props.items[i].dead && m->props.items[i].kind == TY_PROP_CONCRETE && m->props.items[i].key.n == 1)
            return false;
    /* A protocol can say what its Self is. */
    for (uint32_t i = 0; i < m->confs.count; i++) {
        const TyRawConf *c = &m->confs.items[i];
        if (c->key.n == 1 && c->proto && prop_at(cx, (TyMachine *)(uintptr_t)m, c->key, TY_PROP_CONCRETE)) return false;
    }
    return true;
}

static const Ty *put_self(OneCx *cx, const Ty *t, const Ty *self) {
    SelfMapper m = {.map = {.leaf = replace_self, .mask = TY_HAS_PARAM | TY_HAS_ASSOC}, .self = self};
    return t ? ty_map(cx, &m.map, t) : NULL;
}

/* What a protocol demands of the associated types that `self` has from its superclass. */
static void demand_of_superclass(OneCx *cx, TyMachine *m, const Ty *self, const TyProto *p) {
    for (uint32_t i = 0; i < p->req_count && !m->failed; i++) {
        GenReq r = p->reqs[i];
        if (r.kind == GEN_INVERSE || !ty_is(r.subject, TY_ASSOC)) continue;
        r.subject = put_self(cx, r.subject, self);
        r.type = put_self(cx, r.type, self);
        const Ty *t = ty_reduce_in(cx, r.subject, m);
        if (!ty_known(t)) continue;
        TyTerm by_rules = ty_term_reduced(cx, m, term_of(cx, m, r.subject));
        if (!owns(m, t) || !same_term(by_rules, ty_term_reduced(cx, m, term_of(cx, m, t)))) demand(cx, m, &r);
    }
}

static void demand_with_bases(OneCx *cx, TyMachine *m, const Ty *self, const TyProto *p) {
    demand_of_superclass(cx, m, self, p);
    for (uint32_t i = 0; i < p->bases.count; i++) demand_of_superclass(cx, m, self, p->bases.items[i]);
}

/* The associated types that a superclass gives are not rules, so the rules of the protocols do not meet them. */
static void check_superclasses(OneCx *cx, TyMachine *m) {
    for (uint32_t i = 0; i < m->props.count && !m->failed; i++) {
        TyProp p = m->props.items[i];
        if (p.dead || p.kind != TY_PROP_SUPER) continue;
        const Ty *self = raw_type(cx, p.key);
        for (uint32_t k = 0; self && k < m->confs.count; k++) {
            TyRawConf c = m->confs.items[k];
            if (c.proto && same_term(ty_term_reduced(cx, m, c.key), p.key)) demand_with_bases(cx, m, self, c.proto);
        }
        const SymInfo *last = sym_info(cx, p.key.s[p.key.n - 1]);
        if (!self || last->kind != SYM_ASSOC) continue;
        const TyProto *home = last->proto;
        StrView name = last->name;
        for (uint32_t k = 0; k <= home->bases.count; k++) {
            const TyProto *from = k ? home->bases.items[k - 1] : home;
            for (uint32_t n = 0; n < from->req_count; n++) {
                const GenReq *r = &from->reqs[n];
                if (r->kind != GEN_CONFORMS || is_implicit_protocol(cx, r->proto) || !ty_is(r->subject, TY_ASSOC) ||
                    r->subject->as.assoc.base->kind != TY_PARAM || !sv_eq(r->subject->as.assoc.assoc->name, name))
                    continue;
                const TyProto *q = proto_in(cx, m, r->proto);
                if (q) demand_with_bases(cx, m, self, q);
            }
        }
    }
}

/* In `T: P, T == T.[Q]A` it may be that T conforms to Q only because its A in P does. Then `T == T.[P]A`, which can be told
 * already, starts it off. What was written has to make sense afterwards all the same. */
static void demand_by_name(OneCx *cx, TyMachine *m, const GenReq *reqs, uint32_t count) {
    for (uint32_t i = 0; i < count && !m->failed; i++) {
        GenReq r = reqs[i];
        if (!r.subject || !ty_known(r.subject) || (r.type && !ty_known(r.type))) continue;
        r.subject = ty_by_name(cx, r.subject, m);
        if (r.type) r.type = ty_by_name(cx, r.type, m);
        if (r.subject != reqs[i].subject || r.type != reqs[i].type) demand(cx, m, &r);
    }
}

static void add_bare(OneCx *cx, TyMachine *m);

bool ty_machine_solve(OneCx *cx, TyMachine *m, const GenReq *reqs, uint32_t count) {
    if (m->bare) add_bare(cx, m);
    for (uint32_t i = 0; i < count; i++) add_plain(cx, m, &reqs[i]);
    do {
        m->changed = m->unresolved = false;
        complete(cx, m);
        for (uint32_t i = 0; i < count; i++) demand(cx, m, &reqs[i]);
        complete(cx, m);
        check_all(cx, m, 0, 0);
        if (!m->exist) check_superclasses(cx, m);
        if (m->unresolved && !m->changed && !m->failed) demand_by_name(cx, m, reqs, count);
    } while (m->changed && !m->failed);
    m->failed |= m->unresolved;
    m->reduces_nothing = params_stay(cx, m);
    return !m->failed;
}

/* ---- Protocols ---- */

struct TyRules *ty_rules_new(Arena *arena) {
    struct TyRules *r = ONE_NEW(arena, struct TyRules);
    r->arena = arena;
    r->shared.arena = arena;
    r->shared.global = true;
    r->class_sym = 0;
    SymInfo s = {.kind = SYM_CLASS, .name = sv_empty()};
    *ONE_PUSH(arena, &r->syms) = s;
    return r;
}

bool ty_proto_inherits(const TyProto *p, const TyProto *base) {
    if (p == base) return true;
    for (uint32_t i = 0; i < p->bases.count; i++)
        if (p->bases.items[i] == base) return true;
    return false;
}

TyProtoAssoc *ty_proto_assoc(const TyProto *p, StrView name) {
    for (uint32_t i = 0; i < p->assocs.count; i++)
        if (sv_eq(p->assocs.items[i].name, name)) return &p->assocs.items[i];
    return NULL;
}

static TyProto *find_proto(OneCx *cx, const Dcl *d) {
    uint32_t at = 0;
    for (TyProto *p; (p = (TyProto *)(uintptr_t)ty_map_next(&rules_of(cx)->proto_index, ty_mix_ptr(3, d), &at)); )
        if (p->decl == d) return p;
    return NULL;
}

static TyProto *open_facts(OneCx *cx, const Dcl *d);

static bool add_bases(OneCx *cx, TyProto *p) {
    Arena *arena = rules_of(cx)->arena;
    /* Sendability is independent of copying and escaping. The library
     * interface can list just the metatype marker on this built-in
     * protocol, without spelling either suppression on Self. */
    if (dcl_is_known(cx, p->decl, DCL_K_SENDABLE)) p->noncopyable = p->nonescapable = true;
    p->class_bound |= (p->decl->flags & DCL_F_OBJC) != 0;          /* only objects have such a protocol; nothing says so */
    for (uint32_t i = 0; i < p->req_count; i++) {
        const GenReq *r = &p->reqs[i];
        if (!r->subject || !ty_is(r->subject, TY_PARAM)) continue;
        if (r->kind == GEN_ANY_OBJECT || r->kind == GEN_SUPERCLASS) p->class_bound = true;
        if (r->kind == GEN_INVERSE && dcl_is_known(cx, r->proto, DCL_K_COPYABLE)) p->noncopyable = true;
        if (r->kind == GEN_INVERSE && dcl_is_known(cx, r->proto, DCL_K_ESCAPABLE)) p->nonescapable = true;
        if (r->kind != GEN_CONFORMS || is_implicit_protocol(cx, r->proto)) continue;
        TyProto *base = open_facts(cx, r->proto);
        if (base && p->is_trial && is_on_trial(base)) base = base->trial;
        if (!base || base == p) return false;
        p->class_bound |= base->class_bound;
        for (uint32_t k = 0; k <= base->bases.count; k++) {
            TyProto *b = k ? base->bases.items[k - 1] : base;
            if (b == p) return false;
            if (!ty_proto_inherits(p, b)) *ONE_PUSH(arena, &p->bases) = b;
        }
    }
    return true;
}

static void add_assoc(OneCx *cx, TyProto *p, StrView name, const Dcl *root, bool here) {
    TyProtoAssoc *a = ty_proto_assoc(p, name);
    if (!a) {
        a = ONE_PUSH(rules_of(cx)->arena, &p->assocs);
        a->name = name;
        a->root = root;
    } else if (!here && ty_decl_compare(cx, root->parent, a->root->parent) < 0) {
        a->root = root;
    }
    a->here |= here;
}

static bool add_assocs(OneCx *cx, TyProto *p) {
    DclList own;
    if (!dcl_assocs(cx, p->decl, &own)) return false;
    for (uint32_t i = 0; i < p->bases.count; i++)
        for (uint32_t k = 0; k < p->bases.items[i]->assocs.count; k++)
            add_assoc(cx, p, p->bases.items[i]->assocs.items[k].name, p->bases.items[i]->assocs.items[k].root, false);
    for (uint32_t i = 0; i < own.count; i++) add_assoc(cx, p, own.items[i]->name, own.items[i], true);
    for (uint32_t i = 0; i < p->req_count; i++) {
        const GenReq *r = &p->reqs[i];
        if (r->kind != GEN_INVERSE || !ty_is(r->subject, TY_ASSOC)) continue;
        TyProtoAssoc *a = ty_proto_assoc(p, r->subject->as.assoc.assoc->name);
        if (!a) return false;
        a->noncopyable |= dcl_is_known(cx, r->proto, DCL_K_COPYABLE);
        a->nonescapable |= dcl_is_known(cx, r->proto, DCL_K_ESCAPABLE);
    }
    return true;
}

static void enter_proto(OneCx *cx, TyProto *p) {
    struct TyRules *r = rules_of(cx);
    p->sym = sym(cx, (SymInfo){.kind = SYM_PROTO, .proto = p, .name = sv_empty()});
    p->number = r->protos.count;
    *ONE_PUSH(r->arena, &r->protos) = p;
    for (uint32_t i = 0; i < p->assocs.count; i++) {
        const TyProtoAssoc *a = &p->assocs.items[i];
        if (a->root->parent == p->decl) *ONE_PUSH(r->arena, &sym_info(cx, sym_name(cx, a->name))->roots) = p;
    }
}

/* What a protocol says, without rules. NULL: not known, or it inherits itself, or it belongs to protocols that were
 * being opened when a question in between made this necessary. */
static TyProto *open_facts(OneCx *cx, const Dcl *d) {
    struct TyRules *r = rules_of(cx);
    TyProto *p = find_proto(cx, d);
    if (p && p->state == TY_PROTO_READY) return p;
    if (p && p->state != TY_PROTO_NEW)
        return p->state == TY_PROTO_BAD || !p->sym || p->number < r->batch ? NULL : p;
    if (d->kind != DCL_PROTOCOL) return NULL;
    if (!p) {
        p = ONE_NEW(r->arena, TyProto);
        p->decl = d;
        ty_map_add(r->arena, &r->proto_index, ty_mix_ptr(3, d), p);
    }
    *p = (TyProto){.decl = d, .state = TY_PROTO_OPEN};
    if (!dcl_proto_reqs(cx, d, &p->reqs, &p->req_count) || !add_bases(cx, p) || !add_assocs(cx, p)) {
        *p = (TyProto){.decl = d, .state = TY_PROTO_NEW};      /* it may be known later */
        return NULL;
    }
    enter_proto(cx, p);
    return p;
}

static void equate_syms(OneCx *cx, TyMachine *m, TySym a, TySym b, TySym by) {
    TySym both[2] = {a, b};
    uint32_t next = m->rules.count;
    note_given(m, 2);
    equate_terms(cx, m, (TyTerm){both, 2}, (TyTerm){&by, 1});
    if (m->rules.count != next + 1) return;
    TyRule *made = &m->rules.items[next];
    if (made->l.n != 2 || !same_syms(made->l.s, both, 2) || made->r.n != 1 || made->r.s[0] != by) return;
    made->shape = true;
    made->covered = says_conforms(cx, made);
    sym_info(cx, a)->special.count--;               /* note_shared_rule has just put it there */
}

/* The rules that every protocol has. What it inherits has the same ones for less: if `x.[P] => x` holds, then those of the
 * protocols that P inherits say nothing new about x. Such rules are `covered`, and only meet the `special` ones. */
static void add_shape_of_proto(OneCx *cx, TyMachine *m, const TyProto *p) {
    equate_syms(cx, m, p->sym, p->sym, p->sym);
    for (uint32_t i = 0; i < p->bases.count; i++) equate_syms(cx, m, p->sym, p->bases.items[i]->sym, p->sym);
    if (p->class_bound) equate_syms(cx, m, p->sym, rules_of(cx)->class_sym, p->sym);
    for (uint32_t i = 0; i < p->assocs.count; i++) {
        StrView name = p->assocs.items[i].name;
        TySym own = sym_assoc(cx, sym_info(cx, p->sym)->proto, name);
        equate_syms(cx, m, p->sym, sym_name(cx, name), own);
        equate_syms(cx, m, p->sym, own, own);
        for (uint32_t k = 0; k < p->bases.count; k++)
            if (ty_proto_assoc(p->bases.items[k], name))
                equate_syms(cx, m, p->sym, sym_assoc(cx, p->bases.items[k], name), own);
    }
}

/* The rules that a bare protocol has: the names of its associated types, and nothing about what they are. */
static void add_bare(OneCx *cx, TyMachine *m) {
    struct TyRules *r = rules_of(cx);
    TyProto *b = m->bare;
    if (b->is_bare) {
        /* made before */
    } else if (b->bare) {
        b = b->bare;
    } else if (r->busy) {
        m->failed = true;               /* what is added now may be taken back */
        return;
    } else {
        TyProto *full = b;
        b = ONE_NEW(r->arena, TyProto);
        b->decl = full->decl;
        b->state = TY_PROTO_READY;
        b->is_bare = true;
        for (uint32_t i = 0; i < full->assocs.count; i++)
            if (full->assocs.items[i].here)         /* also those that it declares again */
                *ONE_PUSH(r->arena, &b->assocs) = full->assocs.items[i];
        b->sym = sym(cx, (SymInfo){.kind = SYM_PROTO, .proto = b, .name = sv_empty()});
        add_shape_of_proto(cx, &r->shared, b);
        complete(cx, &r->shared);
        for (uint32_t i = 0; i < b->assocs.count; i++)
            if (b->assocs.items[i].root->parent == b->decl)
                *ONE_PUSH(r->arena, &sym_info(cx, sym_name(cx, b->assocs.items[i].name))->roots) = b;
        full->bare = b;
    }
    m->bare = b;
    TySym self = sym_param(cx, 0, 0, m->params[0].is_pack);
    TyTerm key = {&self, 1};
    equate_terms(cx, m, join_sym(cx, key, b->sym), key);
}

/* Opens what the requirements of the protocols from `first` on mention, and so on. */
static bool open_all_mentioned(OneCx *cx, uint32_t first) {
    struct TyRules *r = rules_of(cx);
    for (uint32_t i = first; i < r->protos.count; i++)
        for (uint32_t k = 0; k < r->protos.items[i]->req_count; k++) {
            const GenReq *q = &r->protos.items[i]->reqs[k];
            if (q->kind == GEN_CONFORMS && !is_implicit_protocol(cx, q->proto) && !open_facts(cx, q->proto)) return false;
            for (const Ty *t = q->subject; t && t->kind == TY_ASSOC; t = t->as.assoc.base)
                if (!open_facts(cx, t->as.assoc.assoc->parent)) return false;
        }
    return true;
}

static void drop_from(uint32_t *items, uint32_t *count, uint32_t limit) {
    while (*count && items[*count - 1] >= limit) --*count;
}

static Mark mark_now(const struct TyRules *r) {
    return (Mark){r->protos.count, r->shared.rules.count, r->shared.props.count, r->dead_rules.count,
                  r->dead_props.count, r->longest};
}

/* Forgets everything since `mark`. `bad` is a protocol that stays unusable, or NULL; the others may be tried again. */
static void take_back(OneCx *cx, Mark mark, TyProto *bad) {
    struct TyRules *r = rules_of(cx);
    for (uint32_t i = 0; i < r->syms.count; i++) {
        SymInfo *s = &r->syms.items[i];
        drop_from(s->starts.items, &s->starts.count, mark.rules);
        drop_from(s->special.items, &s->special.count, mark.rules);
        drop_from(s->inner.items, &s->inner.count, mark.rules);
        drop_from(s->props.items, &s->props.count, mark.props);
        for (uint32_t k = s->roots.count; k--; )
            for (uint32_t p = mark.protos; p < r->protos.count; p++)
                if (s->roots.items[k] == r->protos.items[p]) {
                    s->roots.items[k] = s->roots.items[--s->roots.count];
                    break;
                }
    }
    for (uint32_t i = mark.protos; i < r->protos.count; i++) r->protos.items[i]->state = TY_PROTO_NEW;
    r->protos.count = mark.protos;
    while (r->dead_rules.count > mark.dead_rules)
        r->shared.rules.items[r->dead_rules.items[--r->dead_rules.count]].dead = false;
    while (r->dead_props.count > mark.dead_props)
        r->shared.props.items[r->dead_props.items[--r->dead_props.count]].dead = false;
    forget_rules(&r->shared, mark.rules);
    r->shared.props.count = mark.props;
    r->longest = mark.longest;
    r->shared.queue.count = 0;
    r->shared.failed = r->shared.gave_up = false;
    if (bad) bad->state = TY_PROTO_BAD;
}

static void demand_requirements(OneCx *cx, uint32_t first) {
    struct TyRules *r = rules_of(cx);
    for (uint32_t i = first; i < r->protos.count; i++)
        for (uint32_t k = 0; k < r->protos.items[i]->req_count; k++) {
            r->shared.self = r->protos.items[i];
            demand(cx, &r->shared, &r->protos.items[i]->reqs[k]);
        }
}

static void add_plain_requirements(OneCx *cx, uint32_t *next) {
    struct TyRules *r = rules_of(cx);
    for (; *next < r->protos.count; ++*next) {
        TyProto *p = r->protos.items[*next];
        add_shape_of_proto(cx, &r->shared, p);
        r->shared.self = p;
        for (uint32_t k = 0; k < p->req_count; k++) add_plain(cx, &r->shared, &p->reqs[k]);
    }
}

static bool solve_protocols(OneCx *cx, Mark mark) {
    TyMachine *m = &rules_of(cx)->shared;
    uint32_t next = mark.protos;
    m->effort = m->given = m->given_length = 0;
    do {
        m->changed = m->unresolved = false;
        if (!open_all_mentioned(cx, mark.protos)) return false;
        add_plain_requirements(cx, &next);
        complete(cx, m);
        demand_requirements(cx, mark.protos);
        complete(cx, m);
        check_all(cx, m, mark.rules, mark.props);
    } while ((m->changed || next < rules_of(cx)->protos.count) && !m->failed);
    return !m->failed && !m->unresolved;
}

TyProto *ty_proto_now(OneCx *cx, const Dcl *d) {
    if (rules_of(cx)->busy) return open_facts(cx, d);
    return ty_proto(cx, d);
}

static TyProto *open_batch(OneCx *cx, const Dcl *d, bool nested) {
    struct TyRules *r = rules_of(cx);
    Mark mark = mark_now(r);
    r->batch = mark.protos;
    r->busy = true;
    TyProto *p = open_facts(cx, d);
    bool done = p && solve_protocols(cx, mark);
    /* While the module is opened more may become known, and after a question in between the outer work goes on. */
    if (!done) take_back(cx, mark, nested || cx->module->opening ? NULL : p);
    for (uint32_t i = mark.protos; i < r->protos.count; i++) r->protos.items[i]->state = TY_PROTO_READY;
    r->busy = false;
    return done ? p : NULL;
}

/* Those it inherits come first, as each takes over what these have. False: it inherits itself. */
static bool build_trial(OneCx *cx, TyProto *p) {
    if (p->sym) return true;
    if (p->number) return false;
    p->number = UINT32_MAX;             /* at it; enter_proto sets the real one */
    for (uint32_t i = 0; i < p->req_count; i++) {
        const GenReq *r = &p->reqs[i];
        const TyProto *base = r->kind == GEN_CONFORMS && ty_is(r->subject, TY_PARAM) ? find_proto(cx, r->proto) : NULL;
        if (base && is_on_trial(base) && !build_trial(cx, base->trial)) return false;
    }
    if (!add_bases(cx, p) || !add_assocs(cx, p)) return false;
    enter_proto(cx, p);
    return true;
}

bool ty_trial_begin(OneCx *cx, const TyTrial *trials, uint32_t count) {
    struct TyRules *r = rules_of(cx);
    if (r->busy) return false;
    Mark mark = r->before_trial = mark_now(r);
    r->batch = mark.protos;
    r->busy = r->shared.stated_only = true;
    bool done = true;
    for (uint32_t i = 0; i < count; i++) {
        TyProto *p = trials[i].proto;
        if (!p->trial) p->trial = ONE_NEW(r->arena, TyProto);
        *p->trial = (TyProto){.decl = p->decl, .state = TY_PROTO_OPEN, .is_trial = true, .reqs = trials[i].reqs,
                              .req_count = trials[i].count};
    }
    for (uint32_t i = 0; i < count; i++) done = done && build_trial(cx, trials[i].proto->trial);
    for (uint32_t i = 0; i < count; i++)
        if (!trials[i].proto->trial->sym) trials[i].proto->trial->state = TY_PROTO_NEW;
    done = done && solve_protocols(cx, mark);
    r->busy = r->shared.stated_only = false;
    return done;
}

void ty_trial_end(OneCx *cx) {
    struct TyRules *r = rules_of(cx);
    if (r->busy) return;
    take_back(cx, r->before_trial, NULL);
}

/* ---- The order of opening ---- */

/* Finds the circles of protocols that demand each other (Tarjan). Each circle is opened as one batch after everything
 * else that it mentions. */
typedef struct Visit { const Dcl *decl; uint32_t number, low; bool waiting; } Visit;
typedef struct Search {
    OneCx *cx;
    bool nested;
    TyMap visits;
    uint32_t count;
    ONE_VEC(Visit *) stack;
} Search;

static Visit *visit(Search *s, const Dcl *d);

static void visit_next(Search *s, Visit *v, const Dcl *d) {
    const TyProto *p = find_proto(s->cx, d);
    if (d->kind != DCL_PROTOCOL || is_implicit_protocol(s->cx, d) || (p && p->state != TY_PROTO_NEW)) return;
    uint32_t at = 0;
    const Visit *w = ty_map_next(&s->visits, ty_mix_ptr(5, d), &at);
    while (w && w->decl != d) w = ty_map_next(&s->visits, ty_mix_ptr(5, d), &at);
    if (!w) w = visit(s, d);
    if (w->waiting && w->low < v->low) v->low = w->low;
}

typedef struct VisitMapper { TyMapper map; Search *search; Visit *from; } VisitMapper;

static const Ty *visit_step(OneCx *cx, TyMapper *m, const Ty *t) {
    VisitMapper *v = (VisitMapper *)(void *)m;
    if (t->kind != TY_ASSOC) return NULL;
    visit_next(v->search, v->from, t->as.assoc.assoc->parent);
    visit_step(cx, m, t->as.assoc.base);
    return t;
}

static void open_group(Search *s, const Visit *last) {
    OneCx *cx = s->cx;
    uint32_t from = s->stack.count;
    while (s->stack.items[--from] != last) {}
    uint32_t count = s->stack.count - from;
    const Dcl **protos = ONE_NEW_N(rules_of(cx)->arena, const Dcl *, count);
    for (uint32_t i = 0; i < count; i++) {
        Visit *v = s->stack.items[from + i];
        uint32_t at = i;
        for (; at && ty_decl_compare(cx, v->decl, protos[at - 1]) < 0; at--) protos[at] = protos[at - 1];
        protos[at] = v->decl;
        v->waiting = false;
    }
    s->stack.count = from;
    TyGroup *g = ONE_NEW(rules_of(cx)->arena, TyGroup);
    *g = (TyGroup){protos, count};
    for (uint32_t i = 0; i < count; i++) {
        TyProto *p = find_proto(cx, protos[i]);
        if (!p || p->state == TY_PROTO_NEW) p = open_batch(cx, protos[i], s->nested);
        if (p && p->state == TY_PROTO_READY) p->group = g;
    }
}

static Visit *visit(Search *s, const Dcl *d) {
    Arena *scratch = s->cx->scratch;
    Visit *v = ONE_NEW(scratch, Visit);
    *v = (Visit){.decl = d, .number = s->count, .low = s->count, .waiting = true};
    s->count++;
    ty_map_add(scratch, &s->visits, ty_mix_ptr(5, d), v);
    *ONE_PUSH(scratch, &s->stack) = v;
    const GenReq *reqs;
    uint32_t count;
    if (dcl_proto_reqs(s->cx, d, &reqs, &count)) {
        VisitMapper m = {.map = {.leaf = visit_step, .mask = TY_HAS_ASSOC}, .search = s, .from = v};
        for (uint32_t i = 0; i < count; i++) {
            if (reqs[i].kind == GEN_CONFORMS) visit_next(s, v, reqs[i].proto);
            if (reqs[i].subject) ty_map(s->cx, &m.map, reqs[i].subject);
            if (reqs[i].type) ty_map(s->cx, &m.map, reqs[i].type);
        }
    }
    if (v->low == v->number) open_group(s, v);
    return v;
}

static TyProto *open_in_order(OneCx *cx, const Dcl *d, bool nested) {
    Search s = {.cx = cx, .nested = nested};
    if (d->kind != DCL_PROTOCOL) return NULL;
    visit(&s, d);
    TyProto *p = find_proto(cx, d);
    return p && p->state == TY_PROTO_READY ? p : NULL;
}

/* Looking for the conformance of a concrete type can lead to a signature, and that to more protocols, while some are
 * being opened. These are opened first, as long as they have nothing to do with the others. */
TyProto *ty_proto(OneCx *cx, const Dcl *d) {
    struct TyRules *r = rules_of(cx);
    TyProto *p = find_proto(cx, d);
    if (p && p->state != TY_PROTO_NEW) return p->state == TY_PROTO_READY ? p : NULL;
    if (!r->busy) return open_in_order(cx, d, r->nesting > 0);
    TyMachine outer = r->shared;
    uint32_t batch = r->batch;
    memset(&r->shared.queue, 0, sizeof r->shared.queue);
    r->shared.depth = 0;
    r->busy = false;
    r->nesting++;
    p = open_in_order(cx, d, true);
    r->nesting--;
    r->busy = true;
    r->batch = batch;
    r->shared.queue = outer.queue;
    r->shared.self = outer.self;
    r->shared.changed = true;
    r->shared.unresolved = outer.unresolved;
    r->shared.effort = outer.effort;
    r->shared.given = outer.given;
    r->shared.given_length = outer.given_length;
    r->shared.depth = outer.depth;
    return p;
}

/* ---- Questions ---- */

/* `t` is reduced, so its string is found by reducing once more. */
static TyTerm reduced_term(OneCx *cx, TyMachine *m, const Ty *t) {
    return ty_term_reduced(cx, m, term_of(cx, m, t));
}

bool ty_machine_conforms(OneCx *cx, TyMachine *m, const Ty *t, TyProto *p) {
    if (m->trial && is_on_trial(p)) p = p->trial;
    return owns(m, t) && term_conforms(cx, m, reduced_term(cx, m, t), p);
}

bool ty_machine_is_class(OneCx *cx, TyMachine *m, const Ty *t) {
    if (!owns(m, t)) return false;
    TyTerm key = reduced_term(cx, m, t);
    return same_term(ty_term_reduced(cx, m, join_sym(cx, key, rules_of(cx)->class_sym)), key);
}

const Ty *ty_machine_superclass(OneCx *cx, TyMachine *m, const Ty *t) {
    if (!owns(m, t)) return NULL;
    const Ty *super = prop_at(cx, m, reduced_term(cx, m, t), TY_PROP_SUPER);
    return super ? ty_reduce_in(cx, super, m) : NULL;
}

/* An associated type is copyable unless every declaration of it that applies says `~Copyable`, and no protocol that it
 * conforms to demands it, and neither does the signature. */
bool ty_machine_copyable(OneCx *cx, TyMachine *m, const Ty *t, bool escapable) {
    if (!owns(m, t) || ty_machine_is_class(cx, m, t)) return true;
    if (m->exist && t->kind == TY_PARAM && !(m->inverses & (escapable ? TY_NOT_ESCAPABLE : TY_NOT_COPYABLE))) return true;
    if (t->kind == TY_PARAM && !m->exist) {
        const GenParam *p = &m->params[machine_param(m, t->as.param.depth, t->as.param.index)];
        if (!(escapable ? p->not_escapable : p->not_copyable)) return true;
    }
    if (t->kind == TY_ASSOC) {                          /* nearly always this decides */
        const TyProto *p = ty_proto_now(cx, t->as.assoc.assoc->parent);
        const TyProtoAssoc *a = p ? ty_proto_assoc(p, t->as.assoc.assoc->name) : NULL;
        if (a && !(escapable ? a->nonescapable : a->noncopyable)) return true;
    }
    if (t->kind == TY_ASSOC && (escapable ? has_term(m->escapable.items, m->escapable.count, reduced_term(cx, m, t))
                                          : has_term(m->copyable.items, m->copyable.count, reduced_term(cx, m, t))))
        return true;
    struct TyRules *r = rules_of(cx);
    for (uint32_t i = 0; i < r->protos.count; i++) {
        TyProto *p = r->protos.items[i];
        if (!(escapable ? p->nonescapable : p->noncopyable) && ty_machine_conforms(cx, m, t, p)) return true;
        if (t->kind != TY_ASSOC) continue;
        const TyProtoAssoc *a = ty_proto_assoc(p, t->as.assoc.assoc->name);
        if (a && a->here && !(escapable ? a->nonescapable : a->noncopyable) &&
            ty_machine_conforms(cx, m, t->as.assoc.base, p))
            return true;
    }
    return false;
}

/* ---- Existentials, and types whose requirements are not those of the signature around ---- */

typedef struct HeadMapper { TyMapper map; const Ty *from, *to; } HeadMapper;

static const Ty *replace_head(OneCx *cx, TyMapper *m, const Ty *t) {
    const HeadMapper *h = (const HeadMapper *)(const void *)m;
    if (t == h->from) return h->to;
    if (t->kind != TY_ASSOC || ty_head(t) != h->from) return NULL;
    return ty_assoc_raw(cx, replace_head(cx, m, t->as.assoc.base), t->as.assoc.assoc);
}

static const Ty *with_head(OneCx *cx, const Ty *t, const Ty *from, const Ty *to) {
    HeadMapper m = {.map = {.leaf = replace_head, .mask = from->flags}, .from = from, .to = to};
    return ty_map(cx, &m.map, t);
}

TyMachine *ty_exist_machine(OneCx *cx, const Ty *exist) {
    TyTable *table = ty_table(cx);
    uint32_t at = 0;
    TyMachine *m;
    while ((m = (TyMachine *)(uintptr_t)ty_map_next(&table->exist_machines, exist->id + 1u, &at)))
        if (!m->failed) return m;
    uint32_t n = 0, count = exist->as.exist.proto_count + exist->as.exist.req_count + 2;
    GenReq *reqs = ONE_NEW_N(cx->scratch, GenReq, count);
    const Ty *self = ty_exist_self(cx), *written = ty_param(cx, 0, 0, false);
    for (uint32_t i = 0; i < exist->as.exist.proto_count; i++)
        reqs[n++] = (GenReq){.kind = GEN_CONFORMS, .subject = self, .proto = exist->as.exist.protos[i]};
    if (exist->as.exist.superclass)
        reqs[n++] = (GenReq){.kind = GEN_SUPERCLASS, .subject = self, .type = exist->as.exist.superclass};
    if (exist->as.exist.any_object) reqs[n++] = (GenReq){.kind = GEN_ANY_OBJECT, .subject = self};
    for (uint32_t i = 0; i < exist->as.exist.req_count; i++) {
        reqs[n] = exist->as.exist.reqs[i];
        reqs[n].subject = with_head(cx, reqs[n].subject, written, self);
        n++;
    }
    m = ty_machine_new(table->arena, NULL, 0, NULL, 0);
    m->exist = true;
    m->inverses = exist->as.exist.inverses;
    if (!ty_machine_solve(cx, m, reqs, n)) return NULL;
    if (!rules_of(cx)->busy) ty_map_add(table->arena, &table->exist_machines, exist->id + 1u, m);
    return m;
}

bool ty_home(OneCx *cx, const Ty *t, TyMachine *env, TyMachine **m, const Ty **own) {
    if (!ty_is_param_like(t)) return false;
    const Ty *head = ty_head(t);
    switch (head->kind) {
    case TY_PARAM:
        *m = env;
        *own = t;
        return env && owns(env, t);
    case TY_PACK_ELEMENT:
        *m = env;
        *own = with_head(cx, t, head, head->as.pack_element.pack);
        return env && owns(env, *own);
    case TY_OPENED:
        *m = ty_exist_machine(cx, head->as.opened.exist);
        *own = with_head(cx, t, head, ty_exist_self(cx));
        return *m != NULL;
    default: {
        const GenSig *sig = dcl_opaque_sig(cx, head->as.opaque.owner);
        if (!sig || !sig->depth_count) return false;
        *m = ty_machine(sig);
        *own = with_head(cx, t, head, ty_param(cx, sig->depth_count - 1, head->as.opaque.index, false));
        return *m != NULL;
    }
    }
}

typedef struct HomeMapper { TyMapper map; const Ty *head; uint32_t depth; } HomeMapper;

static const Ty *leave_opaque(OneCx *cx, TyMapper *m, const Ty *t) {
    const HomeMapper *h = (const HomeMapper *)(const void *)m;
    if (!ty_is_param_like(t) || ty_head(t)->kind != TY_PARAM) return NULL;
    if (ty_head(t)->as.param.depth != h->depth) return ty_subst_in(cx, t, h->head->as.opaque.subs, m->env);
    if (t->kind == TY_PARAM) return ty_opaque(cx, h->head->as.opaque.owner, t->as.param.index, h->head->as.opaque.subs);
    return ty_assoc_raw(cx, leave_opaque(cx, m, t->as.assoc.base), t->as.assoc.assoc);
}

static const Ty *leave_pack_element(OneCx *cx, TyMapper *m, const Ty *t) {
    const HomeMapper *h = (const HomeMapper *)(const void *)m;
    if (t->kind == TY_PACK_EXPANSION) return t;
    if (!ty_is_param_like(t) || !is_pack(t)) return NULL;
    if (t->kind == TY_PARAM) return ty_pack_element(cx, h->head->as.pack_element.id, t);
    return ty_assoc_raw(cx, leave_pack_element(cx, m, t->as.assoc.base), t->as.assoc.assoc);
}

const Ty *ty_from_home(OneCx *cx, const Ty *t, const Ty *own, TyMachine *env) {
    const Ty *head = ty_head(t);
    HomeMapper m = {.map = {.mask = TY_HAS_PARAM, .env = env}, .head = head};
    switch (head->kind) {
    case TY_OPENED: return with_head(cx, own, ty_exist_self(cx), head);
    case TY_PACK_ELEMENT: m.map.leaf = leave_pack_element; return ty_map(cx, &m.map, own);
    case TY_OPAQUE:
        m.depth = dcl_opaque_sig(cx, head->as.opaque.owner)->depth_count - 1;
        m.map.leaf = leave_opaque;
        return ty_map(cx, &m.map, own);
    default: return own;
    }
}

/* ---- any P<A> ---- */

/* The protocol among `p` and those it inherits whose `associatedtype name` is meant by `p<..>`: the one that repeats it
 * last. Of several that do not know each other it is the first. NULL: some repeat each other in part, then the choice is
 * not known. */
static const Dcl *repeats_last(OneCx *cx, const TyProto *p, StrView name) {
    const TyProto *best = NULL;
    uint32_t last = 0, others = 0;
    for (uint32_t i = 0; i <= p->bases.count; i++) {
        const TyProto *q = i ? p->bases.items[i - 1] : p;
        const TyProtoAssoc *a = ty_proto_assoc(q, name);
        if (!a || !a->here || (i && q == p)) continue;
        bool repeated = false;
        for (uint32_t k = 0; k <= p->bases.count && !repeated; k++) {
            const TyProto *o = k ? p->bases.items[k - 1] : p;
            const TyProtoAssoc *b = o == q ? NULL : ty_proto_assoc(o, name);
            repeated = b && b->here && ty_proto_inherits(o, q);
        }
        if (repeated) {
            others++;
            continue;
        }
        last++;
        if (!best || ty_decl_compare(cx, q->decl, best->decl) < 0) best = q;
    }
    if (!best || !others) return best ? best->decl : NULL;
    /* one that repeats has to repeat them all, one after the other */
    for (uint32_t i = 0; i < p->bases.count; i++) {
        const TyProtoAssoc *a = ty_proto_assoc(p->bases.items[i], name);
        for (uint32_t k = 0; a && a->here && k < i; k++) {
            const TyProtoAssoc *b = ty_proto_assoc(p->bases.items[k], name);
            if (b && b->here && !ty_proto_inherits(p->bases.items[i], p->bases.items[k]) &&
                !ty_proto_inherits(p->bases.items[k], p->bases.items[i])) return NULL;
        }
    }
    return last == 1 ? best->decl : NULL;
}

const Ty *ty_exist_subject(OneCx *cx, const Ty *exist, const GenReq *req) {
    const Dcl *root = req->subject->as.assoc.assoc, *named = NULL;
    for (uint32_t i = 0; i < exist->as.exist.proto_count; i++) {
        const TyProto *p = ty_proto_now(cx, exist->as.exist.protos[i]);
        const TyProtoAssoc *a = p ? ty_proto_assoc(p, root->name) : NULL;
        if (!p) return NULL;
        if (!a || a->root != root) continue;
        const Dcl *here = repeats_last(cx, p, root->name);
        if (!here || (named && named != here)) return NULL;
        named = here;
    }
    if (!named) return NULL;
    if (named == root->parent) return req->subject;
    DclList members;
    if (!dcl_member_types(cx, named, &members)) return NULL;
    for (uint32_t i = 0; i < members.count; i++) {
        const Dcl *m = members.items[i];
        if (m->kind == DCL_ASSOC && sv_eq(m->name, root->name)) return ty_assoc_raw(cx, req->subject->as.assoc.base, m);
    }
    return NULL;
}
