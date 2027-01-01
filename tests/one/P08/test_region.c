/*
 * test_region.c: ir_region.c against a second answer. Functions are made at random from calls that tie values together,
 * send them away or make new ones, from variables, branches and loops. The second answer knows nothing of the pass: it
 * keeps for every pair of values whether they are together, in a table, and goes round until no table changes. Both have
 * to blame the same calls.
 */
#include "world.h"

#include "ir_region.h"
#include "tt.h"

enum { MAX = 160, MAX_SITES = 64 };

typedef enum What { W_MAKE = 0, W_USE, W_LINK, W_GET, W_CROSS, W_CROSS2, W_SEND, W_COUNT } What;
static const char *const names[W_COUNT] = {"make", "use", "link", "get", "cross", "cross2", "send"};

typedef struct Gen {
    World *w;
    IrB b;
    uint64_t random;
    IrFunc *funcs[W_COUNT], *cond;
    IrValue *seen[MAX];                /* values that dominate this point */
    uint32_t seen_count;
    IrValue *vars[3];
    uint32_t left;
} Gen;

static uint32_t pick(Gen *g, uint32_t n) {
    g->random = g->random * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
    return (uint32_t)(g->random >> 33) % n;
}

/* ---- Making a function ---- */

static IrValue *any(Gen *g) { return g->seen[pick(g, g->seen_count)]; }
static void remember(Gen *g, IrValue *v) { if (g->seen_count < MAX) g->seen[g->seen_count++] = v; }

static IrValue *apply(Gen *g, What what, uint32_t count) {
    IrValue *all[3] = {irb_func_ref(&g->b, g->funcs[what])};
    for (uint32_t n = 0; n < count; n++) all[n + 1] = any(g);
    g->b.loc.line++;
    if (what == W_CROSS || what == W_CROSS2) ir_race_call(g->b.f, (IrRaceCall){.callee = all[0], .to = {.kind = DCL_ISO_SELF}, .leaves = true});
    return op(&g->b, IR_APPLY_OP, (IrAttrs){0}, count + 1, all);
}

static void statements(Gen *g, uint32_t count);

/* What is made inside is not seen behind it. */
static void inside(Gen *g, IrBlock *block, IrBlock *on, IrValue *given) {
    const uint32_t seen = g->seen_count;
    irb_at(&g->b, block);
    statements(g, 1 + pick(g, 3));
    IrValue *arg = given ? any(g) : NULL;
    irb_br(&g->b, on, &arg, given ? 1 : 0);
    g->seen_count = seen;
}

static IrValue *condition(Gen *g) { return CALL0(&g->b, g->cond); }

static void statement(Gen *g) {
    IrValue *var = g->vars[pick(g, 3)];
    switch (pick(g, 16)) {
    case 0: case 1: remember(g, apply(g, W_MAKE, 0)); return;
    case 2: case 3: (void)apply(g, W_USE, 1); return;
    case 4: case 5: case 6: (void)apply(g, W_LINK, 2); return;
    case 7: remember(g, apply(g, W_GET, 1)); return;
    case 8: (void)apply(g, W_CROSS, 1); return;
    case 9: (void)apply(g, pick(g, 2) ? W_CROSS2 : W_SEND, pick(g, 2) ? 1 : 1); return;
    case 10: case 11: irb_store(&g->b, any(g), var, IR_F_ASSIGN); return;
    case 12: remember(g, irb_load(&g->b, var, IR_F_COPY)); return;
    case 13: case 14: {
        IrBlock *yes = irb_block(&g->b), *no = irb_block(&g->b), *on = irb_block(&g->b);
        IrValue *phi = pick(g, 2) ? irb_param(&g->b, on, g->w->Obj, false, IR_OWNED) : NULL;
        irb_cond_br(&g->b, condition(g), yes, no);
        inside(g, yes, on, phi);
        inside(g, no, on, phi);
        irb_at(&g->b, on);
        if (phi) remember(g, phi);
        return;
    }
    default: {
        IrBlock *head = irb_block(&g->b), *body = irb_block(&g->b), *on = irb_block(&g->b);
        irb_br(&g->b, head, NULL, 0);
        irb_at(&g->b, head);
        irb_cond_br(&g->b, condition(g), body, on);
        inside(g, body, head, NULL);
        irb_at(&g->b, on);
    }
    }
}

static void statements(Gen *g, uint32_t count) {
    for (; count && g->left; count--) {
        g->left--;
        statement(g);
    }
}

static IrFunc *region_function(World *w, uint64_t seed, uint32_t number) {
    Gen g = {.w = w, .random = seed * UINT64_C(0x9e3779b97f4a7c15) + 1};
    const IrSlotTy in = slot(w->Obj, IR_IN_GUARANTEED), out = slot(w->Obj, IR_OUT_OWNED);
    IrSlotTy sent = in;
    sent.sending = true;
    const SigText sigs[W_COUNT] = {
        [W_MAKE] = {.results = {out}}, [W_USE] = {.params = {in}}, [W_LINK] = {.params = {in, in}},
        [W_GET] = {.params = {in}, .results = {out}}, [W_CROSS] = {.params = {in}}, [W_CROSS2] = {.params = {in}},
        [W_SEND] = {.params = {sent}},
    };
    for (uint32_t k = 0; k < W_COUNT; k++) {
        SigText s = sigs[k];
        s.rep = IR_REP_THIN;
        g.funcs[k] = declare(w, names[k], make_sig(w, &s), NULL);
    }
    g.cond = declare(w, "cond", make_sig(w, &(SigText){.rep = IR_REP_THIN, .results = {slot(w->Int1, IR_OUT_TRIVIAL)}}), NULL);
    g.b = begin(w, one_printf(w->cx->arena, "region%u", number), make_sig(w, &(SigText){.rep = IR_REP_THIN, .params = {in, sent, in}}), NULL);
    static const TtBody body = {.iso = {.kind = DCL_ISO_NONE}};
    ir_race_body(g.b.f, &body);
    for (uint32_t k = 0; k < 3; k++) remember(&g, param(&g.b, k));
    for (uint32_t k = 0; k < 3; k++) {
        g.vars[k] = irb_alloc_stack(&g.b, w->Obj, NULL);
        irb_store(&g.b, apply(&g, W_MAKE, 0), g.vars[k], IR_F_INIT);
    }
    g.left = 4 + pick(&g, 24);
    statements(&g, g.left);
    irb_return(&g.b, NULL);
    return g.b.f;
}

/* ---- The second answer ---- */

typedef struct Table {
    bool known, there[MAX], task[MAX], with[MAX][MAX];
    uint64_t sent[MAX];
} Table;

typedef struct Oracle {
    const World *w;
    IrValue *values[MAX];
    uint32_t count;
    uint32_t sites[MAX_SITES], site_count;       /* lines */
    uint64_t blamed;
    bool full;
} Oracle;

static uint32_t number_of(Oracle *o, IrValue *v) {
    for (uint32_t k = 0; k < o->count; k++) if (o->values[k] == v) return k;
    if (o->count == MAX) { o->full = true; return 0; }
    o->values[o->count] = v;
    return o->count++;
}

static uint32_t site_of(Oracle *o, uint32_t line) {
    for (uint32_t k = 0; k < o->site_count; k++) if (o->sites[k] == line) return k;
    if (o->site_count == MAX_SITES) { o->full = true; return 0; }
    o->sites[o->site_count] = line;
    return o->site_count++;
}

/* Everything together with a or b is together, and shares what is known. */
static void tie(Table *t, uint32_t a, uint32_t b) {
    bool all[MAX];
    uint64_t sent = 0;
    bool task = false;
    for (uint32_t k = 0; k < MAX; k++) {
        all[k] = k == a || k == b || t->with[a][k] || t->with[b][k];
        if (all[k]) { sent |= t->sent[k]; task |= t->task[k]; }
    }
    for (uint32_t k = 0; k < MAX; k++) {
        if (!all[k]) continue;
        t->sent[k] = sent;
        t->task[k] = task;
        for (uint32_t n = 0; n < MAX; n++) t->with[k][n] |= all[n];
    }
}

static void forget(Table *t, uint32_t a) {
    for (uint32_t k = 0; k < MAX; k++) t->with[a][k] = t->with[k][a] = false;
    t->there[a] = t->task[a] = false;
    t->sent[a] = 0;
}

static void start_anew(Table *t, uint32_t a) {
    forget(t, a);
    t->there[a] = t->with[a][a] = true;
}

static void touch(Oracle *o, const Table *t, uint32_t a) { o->blamed |= t->sent[a]; }

static void go_away(Oracle *o, Table *t, uint32_t a, uint32_t line) {
    const uint64_t site = UINT64_C(1) << site_of(o, line);
    if (t->task[a]) { o->blamed |= site; return; }
    for (uint32_t k = 0; k < MAX; k++) if (t->with[a][k]) t->sent[k] |= site;
}

static void one_step(Oracle *o, Table *t, const IrInst *i) {
    const Ty *obj = o->w->Obj;
    if (i->op == IR_ALLOC_STACK_OP) start_anew(t, number_of(o, i->results[0]));
    if (i->op == IR_STORE_OP) {
        const uint32_t from = number_of(o, i->operands[0]), to = number_of(o, i->operands[1]);
        touch(o, t, from);
        start_anew(t, to);
        tie(t, to, from);
    }
    if (i->op == IR_LOAD_OP) {
        const uint32_t from = number_of(o, i->operands[0]), to = number_of(o, i->results[0]);
        touch(o, t, from);
        start_anew(t, to);
        tie(t, to, from);
    }
    if (i->op != IR_APPLY_OP) return;
    const char *name = i->operands[0]->def->at.func->symbol;
    if (!strcmp(name, "cond")) return;
    for (uint32_t k = 1; k < i->operand_count; k++) touch(o, t, number_of(o, i->operands[k]));
    if (!strcmp(name, "link")) tie(t, number_of(o, i->operands[1]), number_of(o, i->operands[2]));
    if (!strncmp(name, "cross", 5) || !strcmp(name, "send")) go_away(o, t, number_of(o, i->operands[1]), i->loc.line);
    if (i->result_count && i->results[0]->ty == obj) {
        const uint32_t made = number_of(o, i->results[0]);
        start_anew(t, made);
        if (!strcmp(name, "get")) tie(t, made, number_of(o, i->operands[1]));
    }
}

static bool add_table(Table *into, const Table *from) {
    const Table before = *into;
    into->known = true;
    for (uint32_t a = 0; a < MAX; a++) {
        if (!from->there[a]) continue;
        into->there[a] = into->with[a][a] = true;
        into->task[a] |= from->task[a];
        into->sent[a] |= from->sent[a];
    }
    for (uint32_t a = 0; a < MAX; a++)
        for (uint32_t b = 0; b < MAX; b++) if (from->with[a][b]) tie(into, a, b);
    return memcmp(&before, into, sizeof before) != 0;
}

/* Can the end be reached from the entry without going through `without`? By trying, not by a tree. */
static bool reaches(const IrBlock *from, const IrBlock *to, const IrBlock *without, bool *seen) {
    if (from == without || seen[from->id]) return false;
    if (from == to) return true;
    seen[from->id] = true;
    for (uint32_t k = 0; k < from->last->at.succ_count; k++)
        if (reaches(from->last->at.succs[k].block, to, without, seen)) return true;
    return false;
}

static void second_answer(Oracle *o, const IrFunc *f) {
    const uint32_t blocks = f->block_count;
    Table *in = calloc(blocks, sizeof *in), *t = malloc(sizeof *t);
    bool *seen = malloc(blocks), *dominates = calloc(blocks, blocks);
    if (!in || !t || !seen || !dominates) abort();
    const IrBlock *entry = f->blocks.items[0];
    for (uint32_t a = 0; a < f->blocks.count; a++) for (uint32_t b = 0; b < f->blocks.count; b++) {
        const IrBlock *x = f->blocks.items[a], *y = f->blocks.items[b];
        memset(seen, 0, blocks);
        dominates[x->id * blocks + y->id] = x == y || !reaches(entry, y, x, seen);
    }
    in[entry->id].known = true;
    for (uint32_t k = 0; k < entry->params.count; k++) {
        const uint32_t a = number_of(o, entry->params.items[k]);
        start_anew(&in[entry->id], a);
        in[entry->id].task[a] = k != 1;
        if (k > 1) tie(&in[entry->id], number_of(o, entry->params.items[0]), a);      /* the caller may have tied them */
    }
    for (bool changed = true; changed && !o->full;) {
        changed = false;
        o->blamed = 0;
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            const IrBlock *block = f->blocks.items[b];
            if (!in[block->id].known) continue;
            *t = in[block->id];
            for (const IrInst *i = block->first; i; i = i->next) one_step(o, t, i);
            for (uint32_t s = 0; s < block->last->at.succ_count; s++) {
                const IrSucc *to = &block->last->at.succs[s];
                Table *edge = malloc(sizeof *edge);
                if (!edge) abort();
                *edge = *t;
                for (uint32_t k = 0; k < to->count; k++) {
                    const uint32_t from = number_of(o, block->last->operands[to->first + k]), into = number_of(o, to->block->params.items[k]);
                    touch(o, edge, from);
                    start_anew(edge, into);
                    tie(edge, into, from);
                }
                for (uint32_t k = 0; k < o->count; k++)      /* out of sight */
                    if (!dominates[o->values[k]->block->id * blocks + to->block->id]) forget(edge, k);
                changed |= add_table(&in[to->block->id], edge);
                free(edge);
            }
        }
    }
    free(in); free(t); free(seen); free(dominates);
}

/* ---- Comparing ---- */

typedef struct Count { uint32_t accepted, refused, skipped, blamed; } Count;

static int by_number(const void *a, const void *b) { return *(const uint32_t *)a < *(const uint32_t *)b ? -1 : *(const uint32_t *)a > *(const uint32_t *)b; }

static int compare(World *w, uint64_t seed, uint32_t number, Count *count) {
    IrFunc *f = region_function(w, seed, number);
    Oracle *o = calloc(1, sizeof *o);
    if (!o) abort();
    o->w = w;
    second_answer(o, f);
    if (o->full) { count->skipped++; free(o); return 0; }
    const uint32_t from = one_mark(w->cx);
    const bool accepted = ir_region_pass(w->m, f);
    uint32_t want[MAX_SITES], got[MAX_SITES * 2], want_count = 0, got_count = 0;
    for (uint32_t k = 0; k < o->site_count; k++) if (o->blamed >> k & 1) want[want_count++] = o->sites[k];
    for (uint32_t k = from; k < w->cx->refusals.count && got_count < MAX_SITES * 2; k++) got[got_count++] = w->cx->refusals.items[k].loc.line;
    qsort(want, want_count, sizeof *want, by_number);
    qsort(got, got_count, sizeof *got, by_number);
    free(o);
    count->accepted += accepted;
    count->refused += !accepted;
    count->blamed += want_count;
    if (accepted == !want_count && want_count == got_count && !memcmp(want, got, want_count * sizeof *want)) return 0;
    printf("region: seed %llu: the pass blames", (unsigned long long)seed);
    for (uint32_t k = 0; k < got_count; k++) printf(" %u", got[k]);
    printf("; the table blames");
    for (uint32_t k = 0; k < want_count; k++) printf(" %u", want[k]);
    printf("\n");
    OneText t = {.arena = w->cx->arena};
    ir_print_func(&t, f);
    printf("%s\n", t.items ? t.items : "");
    return 1;
}

int test_region(uint32_t programs, uint64_t seed) {
    static const uint32_t in_world = 50;
    Count c = {0};
    int bad = 0;
    for (uint32_t n = 0; n < programs && bad < 3;) {
        World *w = world_new();
        for (uint32_t k = 0; k < in_world && n < programs && bad < 3; k++, n++) bad += compare(w, seed + n, k, &c);
        world_free(w);
    }
    printf("region: %u accepted, %u refused with %u calls to blame, %u too large for the table, %d differences\n", c.accepted, c.refused,
           c.blamed, c.skipped, bad);
    return bad;
}
