/*
 * main.c: ownership proof harness against two independent judges: the ordered IR interpreter
 * (`interp_ordered.c`), which runs single paths with counted objects, and the compiler's own IR verifier.
 *
 *   (no args)      default unit run: holes + one 500 1 + two 300 1
 *   holes          hand-written IR accepted by ir_verify_func that leaks, frees twice, or reads unset memory
 *   one <n> <s>    random programs after ir_init_pass, then mutated with 1-3 changes accepted by the verifier
 *   two <n> <s>    random programs compared side by side against mutated copies (including shared-object runs)
 */
#include "harness.h"
#include "own.h"

#include <sys/resource.h>

static const char *const says[] = {"proven", "wrong", "differs", "unknown"};

static void show(World *w, const IrFunc *f) {
    OneText t = {.arena = w->cx->arena};
    ir_print_func(&t, f);
    printf("%.*s\n", (int)t.count, t.items ? t.items : "");
}

/* ---- By hand ---- */

static IrFunc *fn(World *w, const char *name, SigText s) { s.rep = IR_REP_THIN; return declare(w, name, make_sig(w, &s), NULL); }
static IrValue *made(World *w, IrB *b) { return CALL0(b, fn(w, "make", (SigText){.results = {slot(w->Obj, IR_OUT_OWNED)}})); }
static IrValue *cond(World *w, IrB *b) { return CALL0(b, fn(w, "cond", (SigText){.results = {slot(w->Int1, IR_OUT_TRIVIAL)}})); }
static void use(World *w, IrB *b, IrValue *x) { CALL(b, fn(w, "use", (SigText){.params = {slot(w->Obj, IR_IN_GUARANTEED)}}), x); }

static void leak_in_stack(World *w, IrB *b) {
    IrValue *a = irb_alloc_stack(b, w->Obj, NULL);
    irb_store(b, made(w, b), a, IR_F_INIT);
    irb_dealloc_stack(b, a);
}
static void leak_by_init_twice(World *w, IrB *b) {
    IrValue *a = irb_alloc_stack(b, w->Obj, NULL);
    irb_store(b, made(w, b), a, IR_F_INIT);
    irb_store(b, made(w, b), a, IR_F_INIT);
    irb_destroy_addr(b, a);
    irb_dealloc_stack(b, a);
}
static void destroy_twice(World *w, IrB *b) {
    IrValue *a = irb_alloc_stack(b, w->Obj, NULL);
    irb_store(b, made(w, b), a, IR_F_INIT);
    irb_destroy_addr(b, a);
    irb_destroy_addr(b, a);
    irb_dealloc_stack(b, a);
}
static void take_twice(World *w, IrB *b) {
    IrValue *a = irb_alloc_stack(b, w->Obj, NULL);
    irb_store(b, made(w, b), a, IR_F_INIT);
    irb_destroy(b, irb_load(b, a, IR_F_TAKE));
    irb_destroy(b, irb_load(b, a, IR_F_TAKE));
    irb_dealloc_stack(b, a);
}
static void use_after_destroy(World *w, IrB *b) {
    IrValue *a = irb_alloc_stack(b, w->Obj, NULL);
    irb_store(b, made(w, b), a, IR_F_INIT);
    irb_destroy_addr(b, a);
    IrValue *x = irb_load_borrow(b, a);
    use(w, b, x);
    irb_end_borrow(b, x);
    irb_dealloc_stack(b, a);
}
static void read_unset(World *w, IrB *b) {
    IrValue *a = irb_alloc_stack(b, w->Obj, NULL);
    IrValue *x = irb_load(b, a, IR_F_COPY);
    use(w, b, x);
    irb_destroy(b, x);
    irb_dealloc_stack(b, a);
}
static void assign_unset(World *w, IrB *b) {
    IrValue *a = irb_alloc_stack(b, w->Obj, NULL);
    irb_store(b, made(w, b), a, IR_F_ASSIGN);
    irb_destroy_addr(b, a);
    irb_dealloc_stack(b, a);
}
static void set_on_one_way(World *w, IrB *b) {
    IrValue *a = irb_alloc_stack(b, w->Obj, NULL);
    IrBlock *yes = irb_block(b), *on = irb_block(b);
    irb_cond_br(b, cond(w, b), yes, on);
    irb_at(b, yes);
    irb_store(b, made(w, b), a, IR_F_INIT);
    irb_br(b, on, NULL, 0);
    irb_at(b, on);
    irb_destroy_addr(b, a);
    irb_dealloc_stack(b, a);
}
static void leak_in_loop(World *w, IrB *b) {
    IrValue *a = irb_alloc_stack(b, w->Obj, NULL);
    IrBlock *head = irb_block(b), *body = irb_block(b), *on = irb_block(b);
    irb_store(b, made(w, b), a, IR_F_INIT);
    irb_br(b, head, NULL, 0);
    irb_at(b, head);
    irb_cond_br(b, cond(w, b), body, on);
    irb_at(b, body);
    irb_store(b, made(w, b), a, IR_F_INIT);
    irb_br(b, head, NULL, 0);
    irb_at(b, on);
    irb_destroy_addr(b, a);
    irb_dealloc_stack(b, a);
}
static void half_of_a_pair(World *w, IrB *b) {
    IrValue *a = irb_alloc_stack(b, w->Pair, NULL);
    irb_store(b, made(w, b), irb_field(b, a, w->pair_x), IR_F_INIT);
    irb_store(b, made(w, b), irb_field(b, a, w->pair_y), IR_F_INIT);
    irb_destroy_addr(b, irb_field(b, a, w->pair_x));
    irb_dealloc_stack(b, a);
}
static void leak_in_box(World *w, IrB *b) {
    IrValue *box = irb_alloc_box(b, w->Obj, NULL);
    irb_store(b, made(w, b), irb_project_box(b, box, w->Obj), IR_F_INIT);
    OP(b, IR_DEALLOC_BOX_OP, AT(.ty = w->Obj), box);
}
static void copy_addr_from_nothing(World *w, IrB *b) {
    IrValue *a = irb_alloc_stack(b, w->Obj, NULL), *c = irb_alloc_stack(b, w->Obj, NULL);
    irb_copy_addr(b, a, c, IR_F_INIT);
    irb_destroy_addr(b, c);
    irb_dealloc_stack(b, c);
    irb_dealloc_stack(b, a);
}
static void right(World *w, IrB *b) {
    IrValue *a = irb_alloc_stack(b, w->Pair, NULL);
    irb_store(b, made(w, b), irb_field(b, a, w->pair_x), IR_F_INIT);
    irb_store(b, made(w, b), irb_field(b, a, w->pair_y), IR_F_INIT);
    use(w, b, irb_load_borrow(b, irb_field(b, a, w->pair_x)));
    irb_end_borrow(b, b->block->last->operands[1]);
    irb_destroy_addr(b, a);
    irb_dealloc_stack(b, a);
}

typedef struct Hand { const char *name; void (*make)(World *, IrB *); } Hand;
#define HAND(x) {#x, x}
static const Hand hands[] = {HAND(leak_in_stack), HAND(leak_by_init_twice), HAND(leak_in_loop), HAND(leak_in_box), HAND(half_of_a_pair), HAND(destroy_twice),
    HAND(take_twice), HAND(use_after_destroy), HAND(read_unset), HAND(assign_unset), HAND(set_on_one_way), HAND(copy_addr_from_nothing), HAND(right)};

static bool some_way_fails(World *w, const IrFunc *f, uint32_t ways, char *error) {
    for (uint32_t p = 0; p < ways; p++) {
        Run r = run_function(w, f, p);
        const bool bad = r.error[0] != 0;
        if (bad) snprintf(error, 160, "%s", r.error);
        run_free(&r);
        if (bad) return true;
    }
    return false;
}

static int test_holes(void) {
    int bad = 0;
    printf("%-24s %-9s %-52s %s\n", "function", "verifier", "a way that the interpreter ran", "own");
    for (uint32_t n = 0; n < sizeof hands / sizeof *hands; n++) {
        World *w = world_new();
        IrB b = begin(w, hands[n].name, make_sig(w, &(SigText){.rep = IR_REP_THIN}), NULL);
        hands[n].make(w, &b);
        irb_return(&b, NULL);
        b.f->stage = IR_CANONICAL;
        char error[160] = "right";
        const bool valid = ir_verify_func(w->m, b.f), fails = some_way_fails(w, b.f, 200, error);
        const OwnAnswer a = own_check(w->cx, b.f);
        printf("%-24s %-9s %-52s %s: %s\n", hands[n].name, valid ? "accepts" : "refuses", error, says[a.says], a.why);
        bad += !valid || (a.says == OWN_WRONG) != fails || a.says == OWN_UNKNOWN;
        world_free(w);
    }
    printf("holes: %d failures\n", bad);
    return bad;
}

/* ---- Changes ---- */

typedef struct Pick { uint64_t random; } Pick;
static uint32_t pick(Pick *p, uint32_t n) {
    p->random = p->random * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
    return (uint32_t)(p->random >> 33) % n;
}
static IrInst *some_inst(Pick *p, const IrFunc *f) {
    uint32_t count = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) count++;
    count = pick(p, count);
    for (uint32_t b = 0; b < f->blocks.count; b++) for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) if (!count--) return i;
    return NULL;
}
static bool touches_memory(const IrInst *i) {
    switch (i->op) {
    case IR_STORE_OP: case IR_LOAD_OP: case IR_COPY_ADDR_OP: case IR_DESTROY_ADDR_OP: case IR_DESTROY_VALUE_OP: case IR_APPLY_OP: case IR_COPY_VALUE_OP: return true;
    default: return false;
    }
}
static void change(Pick *p, IrFunc *f) {
    IrInst *i = some_inst(p, f), *other = some_inst(p, f);
    for (int n = 0; n < 12 && !touches_memory(i); n++) i = some_inst(p, f);
    if (!i->next || !other) return;
    switch (pick(p, 6)) {
    case 0: if (!i->result_count) edit_drop(i); return;
    case 1: edit_move(i, i->prev && pick(p, 2) ? i->prev : other); return;
    case 2: if (!i->result_count) edit_again(i, pick(p, 2) ? i : other); return;
    case 3:
        if (i->op == IR_COPY_ADDR_OP) i->at.flags ^= pick(p, 2) ? IR_F_TAKE : IR_F_INIT;
        else if (i->op == IR_LOAD_OP && !(i->at.flags & IR_F_TRIVIAL)) i->at.flags ^= IR_F_TAKE | IR_F_COPY;
        else if (i->op == IR_STORE_OP && !(i->at.flags & IR_F_TRIVIAL)) i->at.flags ^= IR_F_INIT | IR_F_ASSIGN;
        return;
    default:
        for (int n = 0; n < 30 && i->operand_count; n++) {
            const uint32_t k = pick(p, i->operand_count);
            const IrInst *d = some_inst(p, f);
            if (!d->result_count || d->results[0]->ty != i->operands[k]->ty || d->results[0]->is_addr != i->operands[k]->is_addr) continue;
            edit_operand(i, k, d->results[0]);
            return;
        }
    }
}

/* ---- One function ---- */

static int complain(World *w, const IrFunc *f, uint64_t seed, const char *what, const char *detail, const char *more) {
    printf("FAIL program %llu: %s: %s / %s\n", (unsigned long long)seed, what, detail, more);
    show(w, f);
    return 1;
}

/* A way of the interpreter picks each answer by chance, so that it misses rare ways. */
enum { WAYS = 400 };

/* The interpreter goes the very way that own.c names, and it must break there. */
static bool way_fails(World *w, const IrFunc *f, const OwnAnswer *a, char *error) {
    Run r = run_way(w, f, a->way, a->way_count);
    const bool fails = r.error[0] != 0;
    snprintf(error, 160, "%s", fails ? r.error : r.given_up ? "goes on" : "ends well");
    run_free(&r);
    return fails;
}

static int test_one(uint32_t programs, uint64_t seed) {
    uint32_t good[4] = {0}, all = 0, valid = 0, holes = 0, found = 0, missed = 0, judged[4] = {0}, rare = 0, states = 0;
    int bad = 0;
    for (uint32_t n = 0; n < programs && bad < 3; n++) {
        World *w = world_new();
        IrFunc *f = random_function(w, seed + n, 0);
        char error[160] = "";
        if (!ir_verify_func(w->m, f) || !ir_init_pass(w->m, f) || !ir_verify_func(w->m, f)) { world_free(w); continue; }
        all++;
        OwnAnswer a = own_check(w->cx, f);
        good[a.says]++;
        if (a.states > states) states = a.states;
        if (a.says == OWN_WRONG) bad += complain(w, f, seed + n, "right, but", a.why, "");
        for (uint32_t round = 0; round < 6 && a.says == OWN_PROVEN; round++) {
            IrFunc *g = random_function(w, seed + n, round + 1);
            if (!ir_verify_func(w->m, g) || !ir_init_pass(w->m, g)) break;
            Pick p = {(seed + n) * UINT64_C(0x9e3779b97f4a7c15) + round * 7919};
            for (int k = 0; k < 4; k++) pick(&p, 2);
            for (uint32_t k = 1 + pick(&p, 3); k; k--) change(&p, g);
            if (!ir_verify_func(w->m, g)) continue;
            valid++;
            const OwnAnswer b = own_check(w->cx, g);
            const bool fails = some_way_fails(w, g, WAYS, error);
            judged[b.says]++;
            holes += fails;
            found += fails && b.says == OWN_WRONG;
            missed += fails && b.says == OWN_UNKNOWN;
            if (b.says == OWN_PROVEN && fails) bad += complain(w, g, seed + n, "proven, but a way fails", error, "");
            rare += b.says == OWN_WRONG && !fails;
            if (b.says == OWN_WRONG && !way_fails(w, g, &b, error)) bad += complain(w, g, seed + n, "the way that is named does not fail, but", b.why, error);
        }
        world_free(w);
    }
    printf("one: %u right programs after the real pass: %u proven, %u wrong, %u unknown; most states %u\n", all, good[OWN_PROVEN], good[OWN_WRONG], good[OWN_UNKNOWN], states);
    printf("one: %u changed programs that ir_verify_func accepts: the interpreter breaks %u of them; own finds %u, does not know %u\n", valid, holes, found, missed);
    printf("one: own said of these: %u proven, %u wrong (%u only on a rare way), %u unknown; %d failures\n", judged[OWN_PROVEN], judged[OWN_WRONG], rare, judged[OWN_UNKNOWN], bad);
    return bad;
}

/* ---- Two functions ---- */

/* 0: the same on all ways, 1: another trace, 2: one goes wrong. */
static int traces_differ(World *w, const IrFunc *f, const IrFunc *g, uint32_t ways, char *text, size_t size) {
    int differs = 0;
    for (uint32_t p = 0; p < 2 * ways && !differs; p++) {
        const bool shared = p >= ways;
        Run a = shared ? run_shared(w, f, p - ways) : run_function(w, f, p), b = shared ? run_shared(w, g, p - ways) : run_function(w, g, p);
        if (a.error[0] || b.error[0]) differs = 2;
        else if (!a.given_up && !b.given_up && strcmp(a.trace, b.trace)) differs = 1;
        if (differs) snprintf(text, size, "\n  before %s %s\n  after  %s %s", a.trace, a.error, b.trace, b.error);
        run_free(&a);
        run_free(&b);
    }
    return differs;
}

static int test_two(uint32_t programs, uint64_t seed) {
    uint32_t self = 0, valid = 0, count[4] = {0}, other[3][4] = {{0}};
    int bad = 0;
    for (uint32_t n = 0; n < programs && bad < 3; n++) {
        World *w = world_new();
        IrFunc *f = random_function(w, seed + n, 0);
        char text[4000];
        if (!ir_verify_func(w->m, f) || !ir_init_pass(w->m, f) || own_check(w->cx, f).says != OWN_PROVEN) { world_free(w); continue; }
        for (uint32_t round = 0; round < 7; round++) {
            IrFunc *g = random_function(w, seed + n, round + 1);
            if (!ir_verify_func(w->m, g) || !ir_init_pass(w->m, g)) break;
            Pick p = {(seed + n) * UINT64_C(0x9e3779b97f4a7c15) + round * 104729};
            for (int k = 0; k < 4; k++) pick(&p, 2);
            for (uint32_t k = round ? 1 + pick(&p, 3) : 0; k; k--) change(&p, g);
            if (!ir_verify_func(w->m, g)) continue;
            const OwnAnswer a = own_same(w->cx, f, g);
            if (!round) {
                self++;
                if (a.says != OWN_PROVEN) bad += complain(w, f, seed + n, "a function is not like itself", a.why, "");
                continue;
            }
            valid++;
            count[a.says]++;
            const int differs = traces_differ(w, f, g, WAYS, text, sizeof text);
            other[differs][a.says]++;
            if (a.says == OWN_PROVEN && differs) { bad += complain(w, f, seed + n, "proven the same, but", text, ""); show(w, g); }
        }
        world_free(w);
    }
    printf("two: %u functions beside themselves: all proven; %u changed ones: %u proven the same, %u wrong, %u differ, %u unknown; %d failures\n", self, valid,
           count[OWN_PROVEN], count[OWN_WRONG], count[OWN_DIFFERS], count[OWN_UNKNOWN], bad);
    static const char *const kinds[] = {"behaves the same", "has another trace", "goes wrong"};
    for (int k = 0; k < 3; k++) printf("two: interpreter: %-18s own: %u proven, %u wrong, %u differ, %u unknown\n", kinds[k], other[k][0], other[k][1], other[k][2], other[k][3]);
    return bad;
}

/* Whatever goes wrong here must not take the machine with it. macOS does not keep the limit on memory, but it keeps the one on
 * time; the sanitizers need all addresses. */
static void limit(void) {
#if defined(__has_feature)
#if !__has_feature(address_sanitizer)
    setrlimit(RLIMIT_AS, &(struct rlimit){(rlim_t)2 << 30, (rlim_t)2 << 30});
#endif
#endif
    setrlimit(RLIMIT_CPU, &(struct rlimit){600, 600});
}

int main(int argc, char **argv) {
    limit();
    if (argc <= 1) {
        int bad = test_holes() + test_one(500, 1) + test_two(300, 1);
        printf("proof_ownership: %s\n", bad ? "FAILED" : "ok");
        return bad != 0;
    }
    const char *what = argv[1];
    const uint32_t count = argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 10) : 1000;
    const uint64_t seed = argc > 3 ? strtoull(argv[3], NULL, 10) : 1;
    if (!strcmp(what, "one")) return test_one(count, seed) != 0;
    if (!strcmp(what, "two")) return test_two(count, seed) != 0;
    if (!strcmp(what, "all")) return (test_holes() + test_one(count, seed) + test_two(count, seed)) != 0;
    return test_holes() != 0;
}
