/*
 * Tests of pattern.c and pattern_walk.c. An emitter records the calls of the walk as a small program. An
 * interpreter runs it and must do the same tests, binds and bodies as a direct walk over the decision tree.
 */
#include "pattern.h"

#include <stdio.h>
#include <stdlib.h>

static int failures, checks;

#define CHECK(cond)                                                      \
    do {                                                                 \
        checks++;                                                        \
        if (!(cond)) {                                                   \
            failures++;                                                  \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond);   \
        }                                                                \
    } while (0)

/* ---- Types for the tests ---- */

typedef struct TestType {
    const char *name;
    PmTypeInfo info;
} TestType;

static bool type_info(void *user, PmType type, PmTypeInfo *out) {
    (void)user;
    *out = ((const TestType *)type)->info;
    return true;
}

static bool type_same(void *user, PmType a, PmType b) {
    (void)user;
    return a == b;
}

static const char *type_name(void *user, PmType type) {
    (void)user;
    return ((const TestType *)type)->name;
}

static const TestType int_type = {.name = "Int"};
static const TestType bool_type = {.name = "Bool", .info = {.shape = PM_SHAPE_BOOL}};
static const TestType optional_type = {.name = "Int?", .info = {.shape = PM_SHAPE_OPTIONAL, .wrapped = &int_type}};
static const PmCase color_cases[] = {{.name = {"red", 3}}, {.name = {"green", 5}}, {.name = {"blue", 4}}};
static const TestType color_type = {
    .name = "Color", .info = {.shape = PM_SHAPE_ENUM, .cases = color_cases, .case_count = 3, .open = true}};
static const PmTypes test_types = {.info = type_info, .same = type_same, .name = type_name};

/* ---- Recording emitter ---- */

typedef enum Op { OP_LABEL, OP_JUMP, OP_SWITCH, OP_EXPR, OP_CAST, OP_BIND, OP_WHERE, OP_UNBIND, OP_BODY, OP_FAIL } Op;

typedef struct Instr {
    Op op;
    const void *what; /* place, pattern or clause */
    PmLabel *to;
    uint32_t to_count;
} Instr;

typedef struct Program {
    Arena *arena;
    PmJob *job;
    Instr *code;
    size_t count, cap;
    PmLabel labels;
    size_t calls, fail_at; /* the call with this number is refused; 0: none */
    bool bad_result_place;
} Program;

static bool record(Program *p, Op op, const void *what, const PmLabel *to, uint32_t to_count) {
    if (++p->calls == p->fail_at) return false;
    if (p->count == p->cap) {
        size_t cap = p->cap ? p->cap * 2 : 64;
        Instr *code = ARENA_ALLOC_N(p->arena, Instr, cap);
        if (p->count) memcpy(code, p->code, p->count * sizeof(Instr));
        p->code = code;
        p->cap = cap;
    }
    Instr *in = &p->code[p->count++];
    *in = (Instr){.op = op, .what = what, .to_count = to_count};
    in->to = ARENA_ALLOC_N(p->arena, PmLabel, to_count);
    if (to_count) memcpy(in->to, to, to_count * sizeof(PmLabel));
    return true;
}

static PmLabel on_new_label(void *user) {
    Program *p = (Program *)user;
    if (++p->calls == p->fail_at) return PM_NO_LABEL;
    return p->labels++;
}

static bool on_place_label(void *user, PmLabel label) {
    return record((Program *)user, OP_LABEL, NULL, &label, 1);
}

static bool on_jump(void *user, PmLabel to) {
    return record((Program *)user, OP_JUMP, NULL, &to, 1);
}

static bool on_switch(void *user, const PmPlace *place, const PmLabel *targets, uint32_t count) {
    return record((Program *)user, OP_SWITCH, place, targets, count);
}

static bool on_expr(void *user, const PmPat *test, PmLabel yes, PmLabel no) {
    return record((Program *)user, OP_EXPR, test, (PmLabel[]){yes, no}, 2);
}

static bool on_cast(void *user, const PmPat *test, const PmPlace *result, PmLabel yes, PmLabel no) {
    Program *p = (Program *)user;
    if (result != pm_place_cast(p->job, test->place, test->test_id, test->cast_type)) p->bad_result_place = true;
    return record(p, OP_CAST, test, (PmLabel[]){yes, no}, 2);
}

static bool on_bind(void *user, const PmClause *clause) {
    return record((Program *)user, OP_BIND, clause, NULL, 0);
}

static bool on_where(void *user, const PmClause *clause, PmLabel yes, PmLabel no) {
    return record((Program *)user, OP_WHERE, clause, (PmLabel[]){yes, no}, 2);
}

static bool on_unbind(void *user, const PmClause *clause) {
    return record((Program *)user, OP_UNBIND, clause, NULL, 0);
}

static bool on_body(void *user, const PmClause *clause) {
    return record((Program *)user, OP_BODY, clause, NULL, 0);
}

static bool on_fail(void *user) {
    return record((Program *)user, OP_FAIL, NULL, NULL, 0);
}

static PmEmitter recorder(Program *p) {
    return (PmEmitter){p,       on_new_label, on_place_label, on_jump,   on_switch, on_expr,
                       on_cast, on_bind,      on_where,       on_unbind, on_body,   on_fail};
}

/* ---- Both ways to run a match ---- */

typedef struct Event {
    Op op;
    const void *what;
} Event;

typedef struct Trace {
    Arena *arena;
    Event *events;
    size_t count, cap;
    uint64_t seed;
    size_t decisions;
} Trace;

static void add_event(Trace *t, Op op, const void *what) {
    if (t->count == t->cap) {
        size_t cap = t->cap ? t->cap * 2 : 64;
        Event *events = ARENA_ALLOC_N(t->arena, Event, cap);
        if (t->count) memcpy(events, t->events, t->count * sizeof(Event));
        t->events = events;
        t->cap = cap;
    }
    t->events[t->count++] = (Event){op, what};
}

static uint64_t mix(uint64_t x) {
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9u;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebu;
    return x ^ (x >> 31);
}

/* The outcome of the next test depends on its number only, so both runs see the same outcomes. */
static uint32_t decide(Trace *t, uint32_t count) {
    return (uint32_t)(mix(t->seed + 0x9e3779b97f4a7c15u * ++t->decisions) % count);
}

static void run_tree(Trace *t, const PmNode *node) {
    static const Op test_ops[] = {[PM_NODE_EXPR] = OP_EXPR, [PM_NODE_IS] = OP_CAST};
    for (;;) {
        const PmClause *clause = node->clause;
        if (node->kind == PM_NODE_FAIL) {
            add_event(t, OP_FAIL, NULL);
            return;
        }
        if (node->kind == PM_NODE_BODY) {
            if (!clause->where && clause->bind_count) add_event(t, OP_BIND, clause);
            add_event(t, OP_BODY, clause);
            return;
        }
        if (node->kind == PM_NODE_CASES) {
            add_event(t, OP_SWITCH, node->place);
            uint32_t i = decide(t, node->edge_count);
            while (!node->edges[i]) i = (i + 1) % node->edge_count;
            node = node->edges[i];
            continue;
        }
        bool is_where = node->kind == PM_NODE_WHERE;
        if (is_where && clause->bind_count) add_event(t, OP_BIND, clause);
        add_event(t, is_where ? OP_WHERE : test_ops[node->kind], is_where ? (const void *)clause : node->test);
        bool no = decide(t, 2) == 1;
        if (is_where && no && clause->bind_count) add_event(t, OP_UNBIND, clause);
        node = no ? node->no : node->yes;
    }
}

/* Position of each label; checks that each is placed once and that nothing else is used. */
static size_t *find_labels(const Program *p) {
    size_t *at = ARENA_ALLOC_N(p->arena, size_t, p->labels);
    bool placed_once = true, all_placed = true, known = true;
    for (size_t i = 0; i < p->count; i++) {
        if (p->code[i].op != OP_LABEL) continue;
        PmLabel label = p->code[i].to[0];
        if (label >= p->labels) {
            known = false;
            continue;
        }
        if (at[label]) placed_once = false;
        at[label] = i + 1;
    }
    for (PmLabel l = 0; l < p->labels; l++) all_placed = all_placed && at[l];
    CHECK(known);
    CHECK(placed_once);
    CHECK(all_placed);
    return known && placed_once && all_placed ? at : NULL;
}

static void run_program(Trace *t, const Program *p, const size_t *at) {
    size_t pc = 0;
    while (pc < p->count) {
        const Instr *in = &p->code[pc++];
        if (in->op == OP_LABEL) continue;
        if (in->op == OP_JUMP) {
            pc = at[in->to[0]];
            continue;
        }
        add_event(t, in->op, in->what);
        if (in->op == OP_BODY || in->op == OP_FAIL) return;
        if (!in->to_count) continue;
        uint32_t i = decide(t, in->to_count);
        while (in->to[i] == PM_NO_LABEL) i = (i + 1) % in->to_count;
        pc = at[in->to[i]];
    }
    add_event(t, OP_LABEL, NULL); /* ran off the end: never equal to the trace of the tree */
}

static bool same_trace(const Trace *a, const Trace *b) {
    if (a->count != b->count) return false;
    for (size_t i = 0; i < a->count; i++) {
        if (a->events[i].op != b->events[i].op || a->events[i].what != b->events[i].what) return false;
    }
    return true;
}

/* ---- Checks of a recorded program ---- */

static bool ends_block(Op op) {
    return op != OP_LABEL && op != OP_BIND && op != OP_UNBIND;
}

static void check_layout(const Program *p, const size_t *at) {
    bool forward = true, no_dead_code = true, no_idle_jump = true, body_order = true;
    const PmClause *last = NULL;
    for (size_t i = 0; i < p->count; i++) {
        const Instr *in = &p->code[i];
        for (uint32_t k = 0; in->op != OP_LABEL && k < in->to_count; k++) {
            if (in->to[k] != PM_NO_LABEL && at[in->to[k]] <= i + 1) forward = false;
        }
        if (i && ends_block(p->code[i - 1].op) && in->op != OP_LABEL) no_dead_code = false;
        if (in->op == OP_JUMP && at[in->to[0]] == i + 2) no_idle_jump = false;
        if (in->op != OP_BODY) continue;
        const PmClause *clause = (const PmClause *)in->what;
        if (last && (last->body > clause->body || (last->body == clause->body && last->pattern > clause->pattern))) {
            body_order = false;
        }
        last = clause;
    }
    CHECK(p->count && ends_block(p->code[p->count - 1].op));
    CHECK(forward);
    CHECK(no_dead_code);
    CHECK(no_idle_jump);
    CHECK(body_order);
}

/* Every reachable node gives exactly one of the instructions that do its work. */
static void check_each_node_once(const Program *p, const PmJob *job) {
    bool *seen = ARENA_ALLOC_N(p->arena, bool, job->node_count);
    const PmNode **stack = ARENA_ALLOC_N(p->arena, const PmNode *, job->node_count);
    size_t depth = 0, nodes = 0, emitted = 0;
    stack[depth++] = job->root;
    seen[job->root->id] = true;
    while (depth) {
        const PmNode *node = stack[--depth];
        const PmNode *next[2] = {node->yes, node->no};
        uint32_t count = node->kind == PM_NODE_CASES ? node->edge_count : 2;
        nodes++;
        for (uint32_t i = 0; i < count; i++) {
            const PmNode *to = node->kind == PM_NODE_CASES ? node->edges[i] : next[i];
            if (!to || seen[to->id]) continue;
            seen[to->id] = true;
            stack[depth++] = to;
        }
    }
    for (size_t i = 0; i < p->count; i++) {
        Op op = p->code[i].op;
        emitted += op != OP_LABEL && op != OP_JUMP && op != OP_BIND && op != OP_UNBIND;
    }
    CHECK(emitted == nodes);
}

static Program walk(PmJob *job) {
    Program p = {.arena = job->arena, .job = job};
    PmEmitter emitter = recorder(&p);
    bool ok = pm_walk(job, &emitter);
    if (!ok) fprintf(stderr, "refused: %s\n", job->error);
    CHECK(ok);
    CHECK(!p.bad_result_place);
    return p;
}

static void check_walk(PmJob *job, uint32_t runs, uint64_t seed) {
    Program p = walk(job);
    const size_t *at = find_labels(&p);
    if (!at || job->error) return;
    check_layout(&p, at);
    check_each_node_once(&p, job);
    bool same = true;
    for (uint32_t i = 0; i < runs && same; i++) {
        Trace want = {.arena = job->arena, .seed = seed + i}, got = want;
        run_tree(&want, job->root);
        run_program(&got, &p, at);
        same = same_trace(&want, &got);
    }
    CHECK(same);
}

/* ---- Hand-made trees ---- */

typedef struct Builder {
    Arena arena;
    PmJob job;
    AstExpr where;
} Builder;

static void start(Builder *b) {
    memset(b, 0, sizeof(*b));
    arena_init(&b->arena, 4096);
    pm_job_init(&b->job, &b->arena, &test_types, PM_FORM_SWITCH, &int_type);
    b->where = (AstExpr){.kind = EXPR_IDENT, .as.ident.name = sv_from_cstr("ok")};
}

static PmNode *new_node(Builder *b, PmNodeKind kind) {
    PmNode *node = ARENA_ALLOC(&b->arena, PmNode);
    node->kind = kind;
    node->id = (uint32_t)b->job.node_count++;
    return node;
}

static PmClause *new_clause(Builder *b, uint32_t body, uint32_t pattern, uint32_t binds, bool where) {
    PmClause *clause = ARENA_ALLOC(&b->arena, PmClause);
    clause->body = body;
    clause->pattern = pattern;
    clause->bind_count = binds;
    clause->binds = ARENA_ALLOC_N(&b->arena, PmBind, binds);
    for (uint32_t i = 0; i < binds; i++) {
        clause->binds[i] = (PmBind){.name.name = sv_from_cstr(i ? "y" : "x"), .place = b->job.subject};
    }
    clause->where = where ? &b->where : NULL;
    return clause;
}

static PmNode *new_body(Builder *b, const PmClause *clause) {
    PmNode *node = new_node(b, PM_NODE_BODY);
    node->clause = clause;
    return node;
}

static PmNode *new_where(Builder *b, PmNode *body, PmNode *no) {
    PmNode *node = new_node(b, PM_NODE_WHERE);
    node->clause = body->clause;
    node->yes = body;
    node->no = no;
    return node;
}

static PmNode *new_test(Builder *b, PmNodeKind kind, PmNode *yes, PmNode *no) {
    PmNode *node = new_node(b, kind);
    PmPat *test = ARENA_ALLOC(&b->arena, PmPat);
    test->kind = kind == PM_NODE_IS ? PM_PAT_IS : PM_PAT_EXPR;
    test->place = b->job.subject;
    test->cast_type = &int_type;
    test->test_id = b->job.next_test++;
    node->test = test;
    node->place = test->place;
    node->yes = yes;
    node->no = no;
    return node;
}

static PmNode *new_switch(Builder *b, uint32_t count) {
    PmNode *node = new_node(b, PM_NODE_CASES);
    node->place = pm_place_elem(&b->job, b->job.subject, node->id, &color_type);
    node->edges = ARENA_ALLOC_N(&b->arena, PmNode *, count);
    node->edge_count = count;
    return node;
}

static void expect_code(Builder *b, PmNode *root, const char *want) {
    static const char letters[] = {[OP_LABEL] = ':',  [OP_JUMP] = 'J',  [OP_SWITCH] = 'S', [OP_EXPR] = 'E',
                                   [OP_CAST] = 'C',   [OP_BIND] = 'b',  [OP_WHERE] = 'W',  [OP_UNBIND] = 'u',
                                   [OP_BODY] = 'B',   [OP_FAIL] = 'F'};
    b->job.root = root;
    check_walk(&b->job, 200, 1);
    Program p = walk(&b->job);
    char *got = ARENA_ALLOC_N(&b->arena, char, p.count + 1);
    for (size_t i = 0; i < p.count; i++) got[i] = letters[p.code[i].op];
    if (strcmp(got, want)) fprintf(stderr, "got %s, want %s\n", got, want);
    CHECK(!strcmp(got, want));
    arena_free(&b->arena);
}

static void test_hand_made(void) {
    Builder b;

    start(&b);
    expect_code(&b, new_body(&b, new_clause(&b, 0, 0, 0, false)), "B");
    start(&b);
    expect_code(&b, new_body(&b, new_clause(&b, 0, 0, 2, false)), "bB");
    start(&b);
    expect_code(&b, new_node(&b, PM_NODE_FAIL), "F");

    /* case 1: case 2: default: */
    start(&b);
    PmNode *last = new_body(&b, new_clause(&b, 2, 0, 0, false));
    PmNode *second = new_test(&b, PM_NODE_EXPR, new_body(&b, new_clause(&b, 1, 0, 0, false)), last);
    expect_code(&b, new_test(&b, PM_NODE_EXPR, new_body(&b, new_clause(&b, 0, 0, 1, false)), second), "E:bB:E:B:B");

    /* case let x where ok: default: the no side falls into the next step */
    start(&b);
    last = new_body(&b, new_clause(&b, 1, 0, 0, false));
    expect_code(&b, new_where(&b, new_body(&b, new_clause(&b, 0, 0, 1, true)), last), "bW:B:uB");
    start(&b);
    last = new_body(&b, new_clause(&b, 1, 0, 0, false));
    expect_code(&b, new_where(&b, new_body(&b, new_clause(&b, 0, 0, 0, true)), last), "W:B:B");

    /* Two where clauses that share the way out: one jumps, one falls through. */
    start(&b);
    last = new_body(&b, new_clause(&b, 2, 0, 0, false));
    PmNode *w1 = new_where(&b, new_body(&b, new_clause(&b, 0, 0, 1, true)), last);
    PmNode *w2 = new_where(&b, new_body(&b, new_clause(&b, 1, 0, 1, true)), last);
    expect_code(&b, new_test(&b, PM_NODE_IS, w1, w2), "C:bW:B:bW:B:uJ:u:B");

    /* Bodies in source order although the cases of the type have another order; one case cannot happen. */
    start(&b);
    PmNode *cases = new_switch(&b, 4);
    cases->edges[0] = new_body(&b, new_clause(&b, 2, 0, 0, false));
    cases->edges[1] = new_body(&b, new_clause(&b, 0, 0, 0, false));
    cases->edges[3] = new_body(&b, new_clause(&b, 0, 1, 0, false));
    expect_code(&b, cases, "S:B:B:B");
}

/* ---- Trees that must be refused ---- */

static void expect_refused(Builder *b, PmNode *root, const char *reason) {
    b->job.root = root;
    Program p = {.arena = &b->arena, .job = &b->job};
    PmEmitter emitter = recorder(&p);
    CHECK(!pm_walk(&b->job, &emitter));
    CHECK(b->job.error && strstr(b->job.error, reason));
    if (b->job.error && !strstr(b->job.error, reason)) fprintf(stderr, "got: %s\n", b->job.error);
    CHECK(!p.count);
    arena_free(&b->arena);
}

static void test_refused(void) {
    Builder b;
    start(&b);
    expect_refused(&b, NULL, "no decision tree");

    start(&b);
    PmNode *fail = new_node(&b, PM_NODE_FAIL);
    PmNode *a = new_test(&b, PM_NODE_EXPR, fail, fail), *c = new_test(&b, PM_NODE_EXPR, fail, a);
    a->no = c;
    expect_refused(&b, a, "cycle");

    start(&b);
    a = new_test(&b, PM_NODE_EXPR, NULL, NULL);
    a->yes = a->no = a;
    expect_refused(&b, a, "cycle");

    start(&b);
    a = new_test(&b, PM_NODE_EXPR, new_node(&b, PM_NODE_FAIL), NULL);
    expect_refused(&b, a, "without an outcome");

    start(&b);
    a = new_test(&b, PM_NODE_EXPR, new_node(&b, PM_NODE_FAIL), new_node(&b, PM_NODE_FAIL));
    a->yes->id = a->no->id;
    expect_refused(&b, a, "one id");

    start(&b);
    fail = new_node(&b, PM_NODE_FAIL);
    fail->id = 7;
    expect_refused(&b, fail, "out of range");

    start(&b);
    expect_refused(&b, new_body(&b, new_clause(&b, 0, 0, 0, true)), "skips its where");
    start(&b);
    fail = new_node(&b, PM_NODE_FAIL);
    expect_refused(&b, new_test(&b, PM_NODE_IS, new_body(&b, new_clause(&b, 0, 0, 1, true)), fail), "skips its where");

    start(&b);
    a = new_where(&b, new_body(&b, new_clause(&b, 0, 0, 0, true)), NULL);
    a->no = a->yes;
    expect_refused(&b, a, "skips its where");
    start(&b);
    a = new_where(&b, new_body(&b, new_clause(&b, 0, 0, 0, true)), new_node(&b, PM_NODE_FAIL));
    a->yes = a->no;
    expect_refused(&b, a, "does not lead to its body");

    start(&b);
    fail = new_node(&b, PM_NODE_FAIL);
    a = new_test(&b, PM_NODE_IS, fail, fail);
    a->kind = PM_NODE_EXPR;
    expect_refused(&b, a, "without its pattern");
    start(&b);
    fail = new_node(&b, PM_NODE_FAIL);
    a = new_test(&b, PM_NODE_IS, fail, fail);
    a->place = pm_place_elem(&b.job, b.job.subject, 0, &int_type);
    expect_refused(&b, a, "another value");
}

static PmNode *refusal_tree(Builder *b) {
    PmNode *fail = new_node(b, PM_NODE_FAIL);
    PmNode *where = new_where(b, new_body(b, new_clause(b, 0, 0, 1, true)), fail);
    PmNode *cast = new_test(b, PM_NODE_IS, new_body(b, new_clause(b, 1, 0, 1, false)), fail);
    PmNode *cases = new_switch(b, 3);
    cases->edges[0] = where;
    cases->edges[1] = cast;
    cases->edges[2] = new_test(b, PM_NODE_EXPR, where, cast);
    return cases;
}

/* Whichever call the emitter refuses, the walk stops there and the job has a reason. */
static void test_emitter_refuses(void) {
    size_t total = 1;
    for (size_t fail_at = 0; fail_at <= total; fail_at++) {
        Builder b;
        start(&b);
        b.job.root = refusal_tree(&b);
        Program p = {.arena = &b.arena, .job = &b.job, .fail_at = fail_at};
        PmEmitter emitter = recorder(&p);
        bool ok = pm_walk(&b.job, &emitter);
        if (!fail_at) total = p.calls;
        CHECK(ok == !fail_at);
        CHECK(!b.job.error == !fail_at);
        CHECK(!fail_at || p.calls == fail_at);
        arena_free(&b.arena);
    }
    CHECK(total > 20);
}

/* ---- Random trees ---- */

typedef struct Random {
    uint64_t state;
} Random;

static uint32_t below(Random *r, uint32_t n) {
    r->state += 0x9e3779b97f4a7c15u;
    return (uint32_t)(mix(r->state) % n);
}

/* Any node made so far, often a recent one so that the tree gets deep. */
static PmNode *pick(Random *r, PmNode **pool, uint32_t count) {
    uint32_t recent = count < 4 ? count : 4;
    return below(r, 3) ? pool[count - 1 - below(r, recent)] : pool[below(r, count)];
}

static PmNode *random_node(Builder *b, Random *r, PmNode **pool, uint32_t count) {
    if (below(r, 3)) {
        PmNode *yes = pick(r, pool, count), *no = pick(r, pool, count);
        return new_test(b, below(r, 2) ? PM_NODE_EXPR : PM_NODE_IS, yes, no);
    }
    PmNode *node = new_switch(b, 1 + below(r, 6));
    for (uint32_t i = 0; i < node->edge_count; i++) {
        if (i == 0 || below(r, 5)) node->edges[i] = pick(r, pool, count);
    }
    return node;
}

/* Ids in random order, so that nothing can depend on the order in which nodes were made. */
static void shuffle_ids(Random *r, PmNode **nodes, uint32_t count) {
    for (uint32_t i = count; i > 1; i--) {
        uint32_t other = below(r, i), id = nodes[i - 1]->id;
        nodes[i - 1]->id = nodes[other]->id;
        nodes[other]->id = id;
    }
}

static void random_tree(Builder *b, Random *r, uint32_t bodies, uint32_t tests) {
    uint32_t most = 1 + bodies * 3 + tests, all_count = 0, count = 0;
    PmNode **pool = ARENA_ALLOC_N(&b->arena, PmNode *, most);
    PmNode **all = ARENA_ALLOC_N(&b->arena, PmNode *, most);
    pool[count++] = all[all_count++] = new_node(b, PM_NODE_FAIL);
    for (uint32_t i = 0; i < bodies; i++) {
        bool where = below(r, 2);
        PmClause *clause = new_clause(b, (bodies - i) / 2, below(r, 3), below(r, 3), where);
        PmNode *node = all[all_count++] = new_body(b, clause);
        uint32_t copies = where ? 1 + below(r, 2) : 0;
        if (!where) pool[count++] = node;
        while (copies--) {
            pool[count] = all[all_count++] = new_where(b, node, pick(r, pool, count));
            count++;
        }
        for (uint32_t k = tests * i / bodies; k < tests * (i + 1) / bodies; k++) {
            pool[count] = all[all_count++] = random_node(b, r, pool, count);
            count++;
        }
    }
    b->job.root = pool[count - 1];
    shuffle_ids(r, all, all_count);
}

static void test_random(uint32_t rounds) {
    int before = failures;
    for (uint32_t i = 0; i < rounds; i++) {
        Random r = {.state = i};
        Builder b;
        start(&b);
        random_tree(&b, &r, 1 + below(&r, i % 50 ? 12 : 200), below(&r, i % 50 ? 25 : 600));
        check_walk(&b.job, 60, i);
        CHECK(!strncmp(pm_dump_tree(&b.arena, &b.job), "n0: ", 4));
        if (failures > before) {
            fprintf(stderr, "random tree %u\n%s", i, pm_dump_tree(&b.arena, &b.job));
            arena_free(&b.arena);
            return;
        }
        arena_free(&b.arena);
    }
}

/* ---- Size ---- */

static void test_long_chain(uint32_t clauses) {
    Builder b;
    start(&b);
    PmNode *next = new_node(&b, PM_NODE_FAIL);
    for (uint32_t i = clauses; i > 0; i--) {
        PmNode *body = new_body(&b, new_clause(&b, i - 1, 0, i % 2, i % 3 == 0));
        if (i % 3 == 0) body = new_where(&b, body, next);
        next = new_test(&b, i % 5 ? PM_NODE_EXPR : PM_NODE_IS, body, next);
    }
    b.job.root = next;
    check_walk(&b.job, 5, 3);
    CHECK(strlen(pm_dump_tree(&b.arena, &b.job)) > clauses);
    arena_free(&b.arena);
}

static void test_wide_switch(uint32_t count) {
    Builder b;
    start(&b);
    PmNode *cases = new_switch(&b, count);
    for (uint32_t i = 0; i < count; i++) cases->edges[i] = new_body(&b, new_clause(&b, count - i, 0, 1, false));
    b.job.root = cases;
    check_walk(&b.job, 5, 3);
    arena_free(&b.arena);
}

/* ---- pattern.c ---- */

static void test_places(void) {
    Builder b;
    start(&b);
    PmJob *job = &b.job;
    const PmPlace *subject = job->subject;
    CHECK(subject->kind == PM_PLACE_SUBJECT && !subject->base && subject->type == &int_type);
    const PmPlace *elem = pm_place_elem(job, subject, 1, NULL);
    CHECK(pm_place_elem(job, subject, 1, &int_type) == elem && elem->type == &int_type);
    CHECK(pm_place_elem(job, subject, 2, &int_type) != elem);
    CHECK(pm_place_payload(job, subject, 0, 1, &int_type) != elem);
    CHECK(pm_place_payload(job, elem, 1, 0, &int_type) != pm_place_payload(job, elem, 0, 1, &int_type));
    CHECK(pm_place_cast(job, elem, 1, &int_type) != pm_place_cast(job, elem, 2, &int_type));

    const uint32_t many = 50000;
    const PmPlace **made = ARENA_ALLOC_N(&b.arena, const PmPlace *, many);
    const PmPlace *base = elem;
    for (uint32_t i = 0; i < many; i++) {
        made[i] = pm_place_payload(job, base, i, i % 7, &int_type);
        if (i % 100 == 0) base = made[i];
    }
    bool same = true, ids = true;
    base = elem;
    for (uint32_t i = 0; i < many; i++) {
        same = same && pm_place_payload(job, base, i, i % 7, &int_type) == made[i];
        if (i % 100 == 0) base = made[i];
    }
    for (size_t i = 0; i < job->place_count; i++) ids = ids && job->places[i]->id == i;
    CHECK(same);
    CHECK(ids);
    CHECK(!job->error);
    CHECK(pm_place_elem(job, subject, 1, &bool_type) == elem);
    CHECK(job->error && strstr(job->error, "two types"));
    arena_free(&b.arena);
}

static void test_messages(void) {
    Builder b;
    start(&b);
    for (uint32_t i = 0; i < 100; i++) pm_diag(&b.job, (SrcLoc){.line = i}, i % 2, "message %u of '%s'", i, "x");
    CHECK(b.job.diag_count == 100 && !b.job.error);
    CHECK(!strcmp(b.job.diags[42].message, "message 42 of 'x'") && b.job.diags[42].loc.line == 42);
    CHECK(!b.job.diags[42].is_error && b.job.diags[43].is_error);
    CHECK(!pm_refuse(&b.job, "first %d", 1) && !pm_refuse(&b.job, "second"));
    CHECK(!strcmp(b.job.error, "first 1"));
    bool zeroed = true;
    for (uint32_t i = 0; i < 100; i++) {
        PmClause *clause = pm_add_clause(&b.job);
        zeroed = zeroed && !clause->pat && !clause->body;
        clause->body = i;
    }
    CHECK(zeroed && b.job.clause_count == 100 && b.job.clauses[0].body == 0 && b.job.clauses[99].body == 99);
    arena_free(&b.arena);
}

static void expect_text(const char *got, const char *want) {
    if (strcmp(got, want)) fprintf(stderr, "got:\n%s\nwant:\n%s\n", got, want);
    CHECK(!strcmp(got, want));
}

static void test_dumps(void) {
    Builder b;
    start(&b);
    AstExpr one = {.kind = EXPR_INT, .as.lit = sv_from_cstr("1")};
    PmPat any = {0}, equal = {.kind = PM_PAT_EXPR, .expr = &one}, yes = {.kind = PM_PAT_BOOL, .case_index = 1};
    PmPat *some_subs[] = {&equal};
    PmPat some = {.kind = PM_PAT_CASE, .type = &optional_type, .case_index = 1, .subs = some_subs, .sub_count = 1};
    PmPat blue = {.kind = PM_PAT_CASE, .type = &color_type, .case_index = 2};
    PmPat *cast_subs[] = {&some};
    PmPat cast = {.kind = PM_PAT_IS, .cast_type = &optional_type, .subs = cast_subs, .sub_count = 1};
    PmPat is = {.kind = PM_PAT_IS, .cast_type = &int_type};
    PmPat *subs[] = {&any, &yes, &blue, &cast, &is};
    PmPat tuple = {.kind = PM_PAT_TUPLE, .subs = subs, .sub_count = 5};
    expect_text(pm_dump_pattern(&b.arena, &test_types, &tuple),
                "(_, true, .blue, (.some(~= 1) as Int?), is Int)");

    const PmPlace *second = pm_place_elem(&b.job, b.job.subject, 7, &optional_type);
    PmNode *fail = new_node(&b, PM_NODE_FAIL);
    PmClause *clause = new_clause(&b, 0, 1, 2, true);
    clause->binds[1].place = pm_place_payload(&b.job, second, 1, 0, &int_type);
    clause->binds[0].place = pm_place_payload(&b.job, second, 1, PM_ALL_PAYLOAD, &int_type);
    PmNode *cases = new_switch(&b, 4);
    cases->edges[0] = new_where(&b, new_body(&b, clause), fail);
    cases->edges[3] = new_test(&b, PM_NODE_IS, fail, fail);
    b.job.root = cases;
    expect_text(pm_dump_tree(&b.arena, &b.job),
                "n0: switch $.1: red -> n1, green -> none, blue -> none, unknown -> n4\n"
                "n1: where 0.1 [x = $.7.some(all), y = $.7.some(0)] ok: yes -> n2, no -> n3\n"
                "n2: body 0.1 [x = $.7.some(all), y = $.7.some(0)]\n"
                "n3: fail\n"
                "n4: test $ is Int #0: yes -> n3, no -> n3\n");
    fail->id = 99;
    expect_text(pm_dump_tree(&b.arena, &b.job), "bad node ids\n");
    arena_free(&b.arena);
}

static void test_deep_dump(void) {
    Builder b;
    start(&b);
    PmPat *pat = ARENA_ALLOC(&b.arena, PmPat);
    const PmPlace *place = b.job.subject;
    for (uint32_t i = 0; i < 100000; i++) {
        PmPat *outer = ARENA_ALLOC(&b.arena, PmPat);
        outer->kind = PM_PAT_TUPLE;
        outer->subs = ARENA_ALLOC(&b.arena, PmPat *);
        outer->subs[0] = pat;
        outer->sub_count = 1;
        pat = outer;
        place = pm_place_elem(&b.job, place, 0, NULL);
    }
    CHECK(strstr(pm_dump_pattern(&b.arena, &test_types, pat), "...") != NULL);
    PmClause *clause = new_clause(&b, 0, 0, 1, false);
    clause->binds[0].place = place;
    b.job.root = new_body(&b, clause);
    CHECK(strstr(pm_dump_tree(&b.arena, &b.job), "...") != NULL);
    arena_free(&b.arena);
}

int main(int argc, char **argv) {
    uint32_t rounds = argc > 1 ? (uint32_t)strtoul(argv[1], NULL, 10) : 2000;
    test_places();
    test_messages();
    test_dumps();
    test_deep_dump();
    test_hand_made();
    test_refused();
    test_emitter_refuses();
    test_random(rounds);
    test_long_chain(100000);
    test_wide_switch(50000);
    printf("pattern_walk: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
