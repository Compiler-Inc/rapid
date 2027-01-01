/*
 * test_flow.c: order, predecessors and dominance against the slow way on random graphs, and how time grows.
 */
#include "world.h"

#include <time.h>

typedef struct Graph { IrFunc *f; uint32_t count; bool *reached; } Graph;

static uint32_t below(uint64_t *state, uint32_t n) {
    *state = *state * 6364136223846793005u + 1442695040888963407u;
    return (uint32_t)((*state >> 33) % n);
}

static Graph random_graph(World *w, uint64_t *random, uint32_t serial) {
    SigText s = {.rep = IR_REP_THIN, .params = {slot(w->Int1, IR_IN_TRIVIAL)}};
    IrB b = begin(w, one_printf(w->cx->arena, "graph%u", serial), make_sig(w, &s), NULL);
    uint32_t count = 1 + below(random, 14);
    IrValue *test = param(&b, 0);
    for (uint32_t n = 1; n < count; n++) irb_block(&b);
    for (uint32_t n = 0; n < count; n++) {
        irb_at(&b, b.f->blocks.items[n]);
        IrBlock *x = count > 1 ? b.f->blocks.items[1 + below(random, count - 1)] : NULL, *y = x;
        if (x) y = b.f->blocks.items[1 + below(random, count - 1)];
        switch (x ? below(random, 5) : 0) {
        case 0: irb_return(&b, NULL); break;
        case 1: case 2: irb_br(&b, x, NULL, 0); break;
        default: irb_cond_br(&b, test, x, y); break;
        }
    }
    return (Graph){.f = b.f, .count = count};
}

/* Marks what can be reached without going through `without`. */
static void reach(const IrFunc *f, const IrBlock *at, const IrBlock *without, bool *seen) {
    if (at == without || seen[at->id]) return;
    seen[at->id] = true;
    for (uint32_t s = 0; s < at->last->at.succ_count; s++) reach(f, at->last->at.succs[s].block, without, seen);
}

static int check_preds(const Graph *g) {
    uint32_t edges = 0, known = 0;
    for (uint32_t n = 0; n < g->count; n++) {
        const IrBlock *b = g->f->blocks.items[n];
        known += b->preds.count;
        edges += b->last->at.succ_count;
        for (uint32_t p = 0; p < b->preds.count; p++) {
            bool found = false;
            for (uint32_t s = 0; s < b->preds.items[p]->last->at.succ_count; s++) found |= b->preds.items[p]->last->at.succs[s].block == b;
            if (!found) return printf("FAIL a predecessor that is none\n"), 1;
        }
    }
    return known == edges ? 0 : (printf("FAIL %u predecessors for %u edges\n", known, edges), 1);
}

static int check_graph(World *w, const Graph *g) {
    Arena *arena = w->cx->arena;
    IrBlock *entry = g->f->blocks.items[0];
    bool *all = ONE_NEW_N(arena, bool, g->count);
    uint32_t *place = ONE_NEW_N(arena, uint32_t, g->count), count, reachable = 0;
    reach(g->f, entry, NULL, all);
    ir_preds(g->f);
    IrBlock *const *order = ir_order(g->f, arena, &count);
    IrDom *dom = ir_dom(g->f, arena);
    for (uint32_t n = 0; n < g->count; n++) reachable += all[n];
    if (count != reachable) return printf("FAIL %u blocks in order, %u can be reached\n", count, reachable), 1;
    for (uint32_t n = 0; n < count; n++) {
        if (!all[order[n]->id] || place[order[n]->id]) return printf("FAIL a block is in the order that should not be\n"), 1;
        place[order[n]->id] = n + 1;
    }
    for (uint32_t a = 0; a < g->count; a++) {
        bool *rest = ONE_NEW_N(arena, bool, g->count);
        reach(g->f, entry, g->f->blocks.items[a], rest);
        for (uint32_t b = 0; b < g->count; b++) {
            if (!all[a] || !all[b]) continue;
            bool want = !rest[b];
            if (ir_dominates(dom, g->f->blocks.items[a], g->f->blocks.items[b]) != want)
                return printf("FAIL %s: bb%u %s bb%u\n", g->f->symbol, a, want ? "dominates" : "does not dominate", b), 1;
            if (want && place[a] > place[b]) return printf("FAIL %s: bb%u stands behind bb%u\n", g->f->symbol, a, b), 1;
        }
    }
    return check_preds(g);
}

/* ---- Time ---- */

static IrFunc *cond(World *w) { return declare(w, "cond", make_sig(w, &(SigText){.rep = IR_REP_THIN, .results = {slot(w->Int1, IR_OUT_TRIVIAL)}}), NULL); }
static IrFunc *make(World *w) { return declare(w, "make", make_sig(w, &(SigText){.rep = IR_REP_THIN, .results = {slot(w->Obj, IR_OUT_OWNED)}}), NULL); }

static IrB open(World *w) { return begin(w, "large", make_sig(w, &(SigText){.rep = IR_REP_THIN}), NULL); }

typedef struct Var { IrValue *home, *mark; } Var;
static Var add_var(World *w, IrB *b) {
    IrValue *home = irb_alloc_stack(b, w->Obj, NULL);
    return (Var){home, irb_mark_uninit(b, home, IR_UNINIT_VAR, w->a_var)};
}
static void drop_var(IrB *b, Var v) {
    irb_destroy_addr(b, v.mark);
    irb_dealloc_stack(b, v.home);
}

/* if c { v = make() } */
static void set_sometimes(World *w, IrB *b, Var v) {
    IrBlock *yes = irb_block(b), *next = irb_block(b);
    irb_cond_br(b, CALL0(b, cond(w)), yes, next);
    irb_at(b, yes);
    irb_assign(b, CALL0(b, make(w)), v.mark);
    irb_br(b, next, NULL, 0);
    irb_at(b, next);
}

/* One variable after the other. */
static IrFunc *in_a_row(World *w, uint32_t n) {
    IrB b = open(w);
    while (n--) {
        Var v = add_var(w, &b);
        set_sometimes(w, &b, v);
        drop_var(&b, v);
    }
    irb_return(&b, NULL);
    return b.f;
}

/* One variable that is set again and again. */
static IrFunc *one_often(World *w, uint32_t n) {
    IrB b = open(w);
    Var v = add_var(w, &b);
    while (n--) set_sometimes(w, &b, v);
    drop_var(&b, v);
    irb_return(&b, NULL);
    return b.f;
}

/* All variables live at the same time. */
static IrFunc *all_at_once(World *w, uint32_t n) {
    IrB b = open(w);
    Var *all = ONE_NEW_N(w->cx->arena, Var, n);
    for (uint32_t k = 0; k < n; k++) all[k] = add_var(w, &b);
    for (uint32_t k = 0; k < n; k++) set_sometimes(w, &b, all[k]);
    while (n--) drop_var(&b, all[n]);
    irb_return(&b, NULL);
    return b.f;
}

/* Many owned values live over many blocks. */
static IrFunc *many_owners(World *w, uint32_t n) {
    IrB b = open(w);
    IrValue **all = ONE_NEW_N(w->cx->arena, IrValue *, n);
    for (uint32_t k = 0; k < n; k++) all[k] = CALL0(&b, make(w));
    for (uint32_t k = 0; k < n; k++) {
        IrBlock *yes = irb_block(&b), *no = irb_block(&b), *next = irb_block(&b);
        irb_cond_br(&b, CALL0(&b, cond(w)), yes, no);
        irb_at(&b, yes);
        irb_br(&b, next, NULL, 0);
        irb_at(&b, no);
        irb_br(&b, next, NULL, 0);
        irb_at(&b, next);
    }
    while (n--) irb_destroy(&b, all[n]);
    irb_return(&b, NULL);
    return b.f;
}

typedef IrFunc *Large(World *w, uint32_t n);
typedef struct Times { double verify, pass; } Times;

static double now(void) { return (double)clock() / CLOCKS_PER_SEC; }

static bool measure(Large *make_it, uint32_t n, Times *best) {
    for (int round = 0; round < 3; round++) {
        World *w = world_new();
        IrFunc *f = make_it(w, n);
        double a = now();
        bool ok = ir_verify_func(w->m, f);
        double b = now();
        ok = ok && ir_init_pass(w->m, f);
        double c = now();
        ok = ok && ir_verify_func(w->m, f);
        world_free(w);
        if (!ok) return false;
        if (b - a < best->verify) best->verify = b - a;
        if (c - b < best->pass) best->pass = c - b;
    }
    return true;
}

/* Eight times the size may take 24 times as long: the larger one no longer fits the caches, which alone was measured to cost
 * up to 19 times. A square would take 64 times. */
static int check_growth(const char *name, Large *make_it) {
    enum { SMALL = 1000, FACTOR = 8 };
    Times small = {1e9, 1e9}, large = {1e9, 1e9};
    bool ok = false;
    /* Other jobs share the caches, so a miss is measured again. The best times count; the limit stays. */
    for (int again = 0; again < 6 && !ok; again++) {
        if (!measure(make_it, SMALL, &small) || !measure(make_it, SMALL * FACTOR, &large)) return printf("FAIL %s was refused\n", name), 1;
        ok = large.verify < small.verify * 3 * FACTOR + 0.002 && large.pass < small.pass * 3 * FACTOR + 0.002;
    }
    printf("%s%-12s %d and %d: verifier %.2f and %.2f ms, pass %.2f and %.2f ms\n", ok ? "" : "FAIL ", name, SMALL, SMALL * FACTOR,
           small.verify * 1e3, large.verify * 1e3, small.pass * 1e3, large.pass * 1e3);
    return !ok;
}

int test_flow(void) {
    uint64_t random = 7;
    int bad = 0;
    const uint32_t graphs = 5000;
    for (uint32_t n = 0; n < graphs && !bad;) {
        World *w = world_new();
        for (uint32_t k = 0; k < 100 && !bad; k++, n++) {
            Graph g = random_graph(w, &random, k);
            bad += check_graph(w, &g);
        }
        world_free(w);
    }
    printf("flow: %u graphs, %d failures\n", graphs, bad);
    bad += check_growth("in a row", in_a_row) + check_growth("one often", one_often) + check_growth("all at once", all_at_once) +
           check_growth("many owners", many_owners);
    return bad;
}
