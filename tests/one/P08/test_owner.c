/*
 * test_owner.c: what the verifier says about owners, borrows and stack order, against a slow judge that walks single paths.
 *
 * Programs are made right: whatever is opened is closed, on every way. Most then get up to three changes. The verifier may
 * accept a program only if no path breaks a rule; it must accept each program without a change; and if it refuses one, some
 * path breaks a rule, except where it is known to ask for more than a path can show.
 */
#include "world.h"

/* ---- Making programs ---- */

typedef enum OpenKind { OPEN_OWNED = 0, OPEN_BORROW, OPEN_SLOT, OPEN_PART } OpenKind;
/* A part is never closed: it is there as long as what it belongs to. */
typedef struct Open { IrValue *value; OpenKind kind; uint32_t parent, children; } Open;
#define NO_PARENT UINT32_MAX

enum { MOST_OPEN = 64 };
typedef struct Scope { Open items[MOST_OPEN]; uint32_t count; } Scope;

typedef struct Gen { World *w; IrB b; uint64_t random; uint32_t left; } Gen;

static uint32_t pick(Gen *g, uint32_t n) {
    g->random = g->random * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
    return (uint32_t)(g->random >> 33) % n;
}

static IrFunc *fn(World *w, const char *name, SigText s) { s.rep = IR_REP_THIN; return declare(w, name, make_sig(w, &s), NULL); }
static IrFunc *fn_make(World *w) { return fn(w, "make", (SigText){.results = {slot(w->Obj, IR_OUT_OWNED)}}); }
static IrFunc *fn_use(World *w) { return fn(w, "use", (SigText){.params = {slot(w->Obj, IR_IN_GUARANTEED)}}); }
static IrFunc *fn_eat(World *w) { return fn(w, "eat", (SigText){.params = {slot(w->Obj, IR_IN_OWNED)}}); }
static IrFunc *fn_cond(World *w) { return fn(w, "cond", (SigText){.results = {slot(w->Int1, IR_OUT_TRIVIAL)}}); }

static void add_open(Scope *s, IrValue *v, OpenKind kind, uint32_t parent) {
    if (s->count == MOST_OPEN) abort();
    s->items[s->count++] = (Open){v, kind, parent, 0};
    if (parent != NO_PARENT && kind != OPEN_PART) s->items[parent].children++;
}

static bool is_object(const Open *o) { return o->kind != OPEN_SLOT; }

/* An object that is there, or UINT32_MAX. */
static uint32_t some_object(Gen *g, const Scope *s) {
    for (int tries = 0; s->count && tries < 8; tries++) {
        uint32_t n = pick(g, s->count);
        if (s->items[n].value && is_object(&s->items[n])) return n;
    }
    return UINT32_MAX;
}

static bool can_close(const Scope *s, uint32_t n) {
    const Open *o = &s->items[n];
    if (!o->value || o->children || o->kind == OPEN_PART) return false;
    for (uint32_t k = n + 1; o->kind == OPEN_SLOT && k < s->count; k++) if (s->items[k].value && s->items[k].kind == OPEN_SLOT) return false;
    return true;
}

static void forget(Scope *s, uint32_t n) {
    if (s->items[n].parent != NO_PARENT && s->items[n].kind != OPEN_PART) s->items[s->items[n].parent].children--;
    s->items[n].value = NULL;
    for (uint32_t k = 0; k < s->count; k++) if (s->items[k].kind == OPEN_PART && s->items[k].parent == n) s->items[k].value = NULL;
}

static void close_one(Gen *g, Scope *s, uint32_t n) {
    IrValue *v = s->items[n].value;
    switch (s->items[n].kind) {
    case OPEN_OWNED: if (pick(g, 2)) irb_destroy(&g->b, v); else CALL(&g->b, fn_eat(g->w), v); break;
    case OPEN_BORROW: irb_end_borrow(&g->b, v); break;
    case OPEN_SLOT: irb_dealloc_stack(&g->b, v); break;
    default: break;
    }
    forget(s, n);
}

/* Everything from `from` on, in some order that is right. */
static void close_all(Gen *g, Scope *s, uint32_t from) {
    for (bool any = true; any;) {
        any = false;
        for (uint32_t n = s->count; n-- > from;)
            if (can_close(s, n)) { any = true; if (pick(g, 4)) close_one(g, s, n); }
    }
    while (s->count > from) s->count--;
}

static void statements(Gen *g, Scope *s, uint32_t count);

static void one_statement(Gen *g, Scope *s) {
    uint32_t n = some_object(g, s);
    switch (s->count < 12 ? pick(g, 7) : 6) {
    case 0: add_open(s, CALL0(&g->b, fn_make(g->w)), OPEN_OWNED, NO_PARENT); return;
    case 1: if (n != UINT32_MAX) add_open(s, irb_copy(&g->b, s->items[n].value), OPEN_OWNED, NO_PARENT); return;
    case 2: case 3:
        if (n == UINT32_MAX) return;
        while (s->items[n].kind == OPEN_PART && s->items[n].parent != NO_PARENT) n = s->items[n].parent;
        if (s->items[n].kind != OPEN_PART) add_open(s, irb_borrow(&g->b, s->items[n].value), OPEN_BORROW, n);
        return;
    case 4: add_open(s, irb_alloc_stack(&g->b, g->w->Int64, NULL), OPEN_SLOT, NO_PARENT); return;
    case 5: if (n != UINT32_MAX) CALL(&g->b, fn_use(g->w), s->items[n].value); return;
    default:
        n = s->count ? pick(g, s->count) : 0;
        if (s->count && can_close(s, n)) close_one(g, s, n);
        return;
    }
}

/* Two ways that meet again. Each closes the same outer things, and may hand something over. */
static void branch(Gen *g, Scope *s) {
    IrBlock *way[2] = {irb_block(&g->b), irb_block(&g->b)}, *on = irb_block(&g->b);
    uint32_t doomed = pick(g, 4), hands = pick(g, 3), lent = some_object(g, s), gone[3], gone_count = pick(g, 3);
    IrValue *test = CALL0(&g->b, fn_cond(g->w)), *got = NULL;
    Scope after = *s;
    for (uint32_t k = 0; k < gone_count; k++) {
        gone[k] = s->count ? pick(g, s->count) : 0;
        if (s->count && can_close(&after, gone[k])) forget(&after, gone[k]); else gone_count = k;
    }
    while (lent != UINT32_MAX && s->items[lent].kind == OPEN_PART && s->items[lent].parent != NO_PARENT) lent = s->items[lent].parent;
    if (hands == 1) got = irb_param(&g->b, on, g->w->Obj, false, IR_OWNED);
    if (hands == 2 && lent != UINT32_MAX && after.items[lent].value && s->items[lent].kind != OPEN_OWNED) got = irb_param(&g->b, on, g->w->Obj, false, IR_GUARANTEED);
    irb_cond_br(&g->b, test, way[0], way[1]);
    for (uint32_t w = 0; w < 2; w++) {
        Scope mine = *s;
        irb_at(&g->b, way[w]);
        uint32_t base = mine.count;
        if (pick(g, 2)) {                                      /* only what this way opens itself */
            Scope inner = {.count = 0};
            statements(g, &inner, 1 + pick(g, 3));
            close_all(g, &inner, 0);
        }
        if (doomed == w) {
            if (pick(g, 2)) statements(g, &mine, 1 + pick(g, 3));
            irb_unreachable(&g->b);
            continue;
        }
        for (uint32_t k = 0; k < gone_count; k++) close_one(g, &mine, gone[k]);
        mine.count = base;
        IrValue *give = !got ? NULL : hands == 1 ? CALL0(&g->b, fn_make(g->w)) : s->items[lent].value;
        irb_br(&g->b, on, &give, got != NULL);
    }
    irb_at(&g->b, on);
    *s = after;
    if (got) add_open(s, got, hands == 1 ? OPEN_OWNED : OPEN_PART, hands == 1 ? NO_PARENT : lent);
}

static void loop(Gen *g, Scope *s) {
    IrBlock *head = irb_block(&g->b), *body = irb_block(&g->b), *on = irb_block(&g->b);
    IrValue *turn = pick(g, 2) ? irb_param(&g->b, head, g->w->Obj, false, IR_OWNED) : NULL, *first = NULL;
    if (turn) first = CALL0(&g->b, fn_make(g->w));
    irb_br(&g->b, head, &first, turn != NULL);
    irb_at(&g->b, head);
    irb_cond_br(&g->b, CALL0(&g->b, fn_cond(g->w)), body, on);
    irb_at(&g->b, body);
    Scope inner = {.count = 0};
    uint32_t outer = some_object(g, s);
    if (outer != UINT32_MAX) CALL(&g->b, fn_use(g->w), s->items[outer].value);
    statements(g, &inner, 1 + pick(g, 4));
    IrValue *next = turn;
    if (turn && pick(g, 2)) { irb_destroy(&g->b, turn); next = CALL0(&g->b, fn_make(g->w)); }
    close_all(g, &inner, 0);
    irb_br(&g->b, head, &next, turn != NULL);
    irb_at(&g->b, on);
    if (turn) add_open(s, turn, OPEN_OWNED, NO_PARENT);
}

static void statements(Gen *g, Scope *s, uint32_t count) {
    for (; count && g->left; count--, g->left--) {
        uint32_t which = pick(g, 9);
        if (which == 0) branch(g, s);
        else if (which == 1) loop(g, s);
        else one_statement(g, s);
    }
}

static IrFunc *generate(World *w, uint64_t seed, uint32_t number, Gen *g) {
    *g = (Gen){.w = w, .random = seed * UINT64_C(0x9e3779b97f4a7c15), .left = 40};
    for (int n = 0; n < 4; n++) pick(g, 2);
    g->b = begin(w, one_printf(w->cx->arena, "owner%u", number),
                 make_sig(w, &(SigText){.rep = IR_REP_THIN, .params = {slot(w->Obj, IR_IN_OWNED), slot(w->Obj, IR_IN_GUARANTEED)}}), NULL);
    Scope s = {.count = 0};
    add_open(&s, param(&g->b, 0), OPEN_OWNED, NO_PARENT);
    add_open(&s, param(&g->b, 1), OPEN_PART, NO_PARENT);
    statements(g, &s, 4 + pick(g, 14));
    close_all(g, &s, 0);
    irb_return(&g->b, NULL);
    g->b.f->stage = IR_CANONICAL;
    return g->b.f;
}

/* ---- Changes ---- */

static IrInst *some_inst(Gen *g, const IrFunc *f) {
    uint32_t count = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) count++;
    count = pick(g, count);
    for (uint32_t b = 0; b < f->blocks.count; b++) for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) if (!count--) return i;
    return NULL;
}

static IrValue *like(Gen *g, const IrFunc *f, const IrValue *x) {
    for (int tries = 0; tries < 30; tries++) {
        const IrInst *i = some_inst(g, f);
        const IrBlock *b = f->blocks.items[pick(g, f->blocks.count)];
        IrValue *y = b->params.count && !pick(g, 3) ? b->params.items[pick(g, b->params.count)] : i->result_count ? i->results[0] : NULL;
        if (y && y->ty == x->ty && y->is_addr == x->is_addr) return y;
    }
    return NULL;
}

static bool matters(const IrInst *i) { return i->op != IR_FUNCTION_REF_OP && !(ir_op_info[i->op].flags & IR_OPF_TERM); }

static void change(Gen *g, const IrFunc *f) {
    IrInst *i = some_inst(g, f), *other = some_inst(g, f);
    switch (pick(g, 6)) {
    case 0: if (matters(i) && !i->result_count) edit_drop(i); return;
    case 1: if (matters(i) && !i->result_count) edit_again(i, other); return;
    case 2: case 3: if (matters(i)) edit_move(i, other); return;
    default:
        if (!i->operand_count) return;
        uint32_t n = pick(g, i->operand_count);
        IrValue *y = like(g, f, i->operands[n]);
        if (y) edit_operand(i, n, y);
        return;
    }
}

/* ---- The slow judge ---- */

typedef struct Thing { bool alive; uint32_t borrows, source; bool is_slot; } Thing;      /* one object, borrow or slot of a path */
typedef struct Judge {
    const IrFunc *f;
    Thing *things;
    uint32_t count, *of;         /* by value id: the thing it stands for; 0: not made yet */
    uint32_t stack[256], depth;
    uint64_t random;
    const char *error;
    bool cut;                    /* the path was too long to follow to its end */
} Judge;

enum { STEPS = 1500 };

static bool wrong(Judge *j, const char *what) { if (!j->error) j->error = what; return false; }

static uint32_t born(Judge *j, const IrValue *v, bool is_slot, uint32_t source) {
    if (j->of[v->id] && v->own != IR_GUARANTEED && j->things[j->of[v->id]].alive && (v->own == IR_OWNED || is_slot)) wrong(j, "made again while it is there");
    j->things[++j->count] = (Thing){.alive = true, .source = source, .is_slot = is_slot};
    return j->of[v->id] = j->count;
}

static bool there(Judge *j, const IrValue *v) {
    if (!j->of[v->id]) return wrong(j, "used before it is made");
    return j->things[j->of[v->id]].alive || wrong(j, "used after its end");
}

static bool gone(Judge *j, const IrValue *v) {
    if (!there(j, v)) return false;
    Thing *t = &j->things[j->of[v->id]];
    if (t->borrows) return wrong(j, "ended while it is borrowed");
    t->alive = false;
    if (t->source) j->things[t->source].borrows--;
    return true;
}

static bool eaten(Judge *j, const IrValue *v) { return v->own == IR_OWNED ? gone(j, v) : wrong(j, "not ours to give away"); }

static bool judge_call(Judge *j, const IrInst *i) {
    const IrFunc *f = i->operands[0]->def->at.func;
    for (uint32_t n = 1; n < i->operand_count; n++) if (!there(j, i->operands[n])) return false;
    for (uint32_t n = 1; n < i->operand_count; n++) if (f->sig->params[n - 1].conv == IR_IN_OWNED && !eaten(j, i->operands[n])) return false;
    if (i->result_count) born(j, i->results[0], false, 0);
    return !j->error;
}

static bool judge_step(Judge *j, const IrInst *i) {
    const IrValue *x = i->operand_count ? i->operands[0] : NULL;
    switch (i->op) {
    case IR_FUNCTION_REF_OP: born(j, i->results[0], false, 0); return true;
    case IR_APPLY_OP: return there(j, x) && judge_call(j, i);
    case IR_COPY_VALUE_OP: return there(j, x) && (born(j, i->results[0], false, 0), !j->error);
    case IR_DESTROY_VALUE_OP: return eaten(j, x);
    case IR_BEGIN_BORROW_OP:
        if (!there(j, x)) return false;
        if (j->of[i->results[0]->id] && j->things[j->of[i->results[0]->id]].alive) return wrong(j, "borrowed again");
        j->things[j->of[x->id]].borrows++;
        born(j, i->results[0], false, j->of[x->id]);
        return true;
    case IR_END_BORROW_OP:
        if (!x->def || x->def->op != IR_BEGIN_BORROW_OP) return wrong(j, "no borrow");
        return gone(j, x);
    case IR_ALLOC_STACK_OP:
        born(j, i->results[0], true, 0);
        if (j->depth == 256) return wrong(j, "the stack is too deep");
        j->stack[j->depth++] = j->of[i->results[0]->id];
        return !j->error;
    case IR_DEALLOC_STACK_OP:
        if (!there(j, x)) return false;
        if (j->stack[j->depth - 1] != j->of[x->id]) return wrong(j, "not the last on the stack");
        j->depth--;
        return gone(j, x);
    default: return wrong(j, "the judge does not know it");
    }
}

/* Owned arguments become a new thing, others stay what they were. */
static const IrBlock *judge_edge(Judge *j, const IrInst *t, uint32_t s) {
    const IrSucc *e = &t->at.succs[s];
    for (uint32_t n = 0; n < e->count; n++) {
        const IrValue *x = t->operands[e->first + n], *p = e->block->params.items[n];
        if (!there(j, x)) return NULL;
        if (p->own == IR_OWNED ? !eaten(j, x) : x->own == IR_OWNED) { wrong(j, "an argument of another kind"); return NULL; }
        uint32_t same = j->of[x->id];
        if (p->own == IR_OWNED) born(j, p, false, 0); else j->of[p->id] = same;
        if (j->error) return NULL;
    }
    return e->block;
}

static const IrBlock *judge_end(Judge *j, const IrInst *t) {
    j->random = j->random * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
    if (t->op == IR_UNREACHABLE_OP) return NULL;
    if (t->op == IR_BR_OP) return judge_edge(j, t, 0);
    if (t->op == IR_COND_BR_OP) return there(j, t->operands[0]) ? judge_edge(j, t, (uint32_t)(j->random >> 40) & 1) : NULL;
    for (uint32_t n = 1; n <= j->count; n++) {
        const Thing *g = &j->things[n];
        if (g->alive && (g->is_slot || g->source || g->borrows)) wrong(j, "still open at the return");
    }
    return NULL;
}

/* The owned things that are never given away: found by value, since only these have to be. */
static void judge_leaks(Judge *j) {
    for (uint32_t b = 0; b < j->f->blocks.count; b++) {
        const IrBlock *k = j->f->blocks.items[b];
        for (uint32_t p = 0; p < k->params.count; p++)
            if (k->params.items[p]->own == IR_OWNED && j->of[k->params.items[p]->id] && j->things[j->of[k->params.items[p]->id]].alive) wrong(j, "leaked");
        for (const IrInst *i = k->first; i; i = i->next)
            if (i->result_count && i->results[0]->own == IR_OWNED && j->of[i->results[0]->id] && j->things[j->of[i->results[0]->id]].alive) wrong(j, "leaked");
    }
}

/* NULL: nothing wrong on this path. */
static const char *judge(const IrFunc *f, uint64_t path, Arena *arena, bool *cut) {
    Judge j = {.f = f, .random = path * UINT64_C(0x9e3779b97f4a7c15) + 99};
    j.of = ONE_NEW_N(arena, uint32_t, f->value_count + 1);
    j.things = ONE_NEW_N(arena, Thing, STEPS * 4 + 64);
    const IrBlock *b = f->blocks.items[0];
    for (uint32_t p = 0; p < b->params.count; p++) born(&j, b->params.items[p], false, 0);
    uint32_t steps = 0;
    for (; b && !j.error && steps < STEPS;) {
        const IrInst *i = b->first;
        for (; i->next && judge_step(&j, i); i = i->next) steps++;
        if (j.error) break;
        steps++;
        b = judge_end(&j, i);
        if (!b && i->op == IR_RETURN_OP) judge_leaks(&j);
    }
    *cut |= b && !j.error;
    return j.error;
}

/* ---- Verifier against judge ---- */

static bool some_path_fails(const IrFunc *f, uint32_t paths, bool *cut) {
    bool bad = false;
    for (uint32_t p = 0; p < paths && !bad;) {
        Arena arena;
        arena_init(&arena, 256u * 1024u);
        for (uint32_t k = 0; k < 16 && p < paths && !bad; k++, p++) bad = judge(f, p, &arena, cut) != NULL;
        arena_free(&arena);
    }
    return bad;
}

static int complain(const World *w, const IrFunc *f, uint64_t seed, const char *what, uint32_t from) {
    OneText t = {.arena = w->cx->arena};
    printf("FAIL owners %llu: %s\n", (unsigned long long)seed, what);
    print_refusals(w, from);
    ir_print_func(&t, f);
    printf("%s\n", t.items ? t.items : "");
    return 1;
}

typedef struct Tally { uint32_t accepted, refused, open; } Tally;

/* Rules that hold for the text of a function and not for a path. */
static bool more_than_paths(const char *text) {
    return strstr(text, "on this way") || strstr(text, "another owner") || strstr(text, "another order") || strstr(text, "not made on every path") ||
           strstr(text, "must be") || strstr(text, "ownership");
}

static int check_program(World *w, uint64_t seed, uint32_t number, Tally *tally) {
    Gen g;
    uint32_t from = one_mark(w->cx);
    IrFunc *f = generate(w, seed, number, &g);
    uint32_t changes = pick(&g, 4);
    for (uint32_t n = 0; n < changes; n++) change(&g, f);
    if (!one_clean_since(w->cx, from)) return complain(w, f, seed, "cannot be built", from);
    bool cut = false;
    if (ir_verify_func(w->m, f)) {
        tally->accepted++;
        return some_path_fails(f, 64, &cut) ? complain(w, f, seed, "is accepted, but a path is wrong", from) : 0;
    }
    if (!changes) return complain(w, f, seed, "is right, but refused", from);
    tally->refused++;
    if (some_path_fails(f, 4000, &cut)) return 0;
    tally->open++;
    const char *text = w->cx->refusals.items[from].text;
    return more_than_paths(text) || cut ? 0 : complain(w, f, seed, "is refused, but no path is wrong", from);
}

int test_owner(uint32_t programs, uint64_t seed) {
    static const uint32_t in_world = 50;
    Tally t = {0};
    int bad = 0;
    for (uint32_t n = 0; n < programs && bad < 3;) {
        World *w = world_new();
        for (uint32_t k = 0; k < in_world && n < programs && bad < 3; k++, n++) bad += check_program(w, seed + n, k, &t);
        world_free(w);
    }
    printf("owner: %u accepted, %u refused, %u of them for more than a path shows, %d failures\n", t.accepted, t.refused, t.open, bad);
    return bad;
}
