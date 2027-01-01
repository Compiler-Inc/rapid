/*
 * test_pattern_tree.c: the decision tree against a plain matcher that tries clauses top to bottom.
 *
 * Both run on random problems and values. They must choose the same clause, bind the same values and run the
 * same casts, expressions and where clauses in the same order.
 * Usage: test_pattern_tree [problems] [seed]
 */
#include "../compiler/pattern.h"

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define NONE UINT32_MAX

/* Build both files with -DPM_TREE_MIN_NODES=0 -DPM_TREE_NODES_PER_STEP=0 to test trees over the size limit. */
#ifdef PM_TREE_MIN_NODES
#define LIMITED true
#else
#define LIMITED false
#endif

typedef struct Value Value;
struct Value {
    PmType type;
    uint32_t tag;  /* case; case_count for a case of an open enum that is not known */
    Value **parts; /* tuple elements or associated values */
};

typedef struct Rng {
    uint64_t state;
} Rng;

/* What the tests with effects answer during one attempt. */
typedef struct World {
    bool *yes;      /* by test id */
    Value **casts;  /* by test id */
    bool *where_ok; /* by clause */
} World;

typedef struct Run {
    const PmJob *job;
    const World *world;
    const Value *subject;
    uint32_t *log;
    size_t log_count, log_cap;
    const Value **seen; /* by place id: values met by the plain matcher */
    uint32_t *proven;   /* by place id: case + 1 that the tree has found */
    bool *cast_done;    /* by test id */
    const char *problem;
} Run;

typedef struct Shape { /* what random problems look like */
    uint32_t wildcard, effect; /* percent */
    uint32_t max_depth;
} Shape;

static unsigned g_failed;

static void check(bool ok, const char *what) {
    if (ok) return;
    g_failed++;
    printf("FAIL: %s\n", what);
}

static uint32_t pick(Rng *rng, uint32_t count) {
    rng->state ^= rng->state << 13;
    rng->state ^= rng->state >> 7;
    rng->state ^= rng->state << 17;
    return (uint32_t)((rng->state * 2685821657736338717u) >> 33) % count;
}

static bool chance(Rng *rng, uint32_t percent) {
    return pick(rng, 100) < percent;
}

/* ---- Types: a PmType is a PmTypeInfo ---- */

static bool type_info(void *user, PmType type, PmTypeInfo *out) {
    (void)user;
    *out = *(const PmTypeInfo *)type;
    return true;
}

static bool same_type(void *user, PmType a, PmType b) {
    (void)user;
    return a == b;
}

static const char *type_name(void *user, PmType type) {
    (void)user;
    (void)type;
    return "T";
}

static const PmTypes g_types = {.info = type_info, .same = same_type, .name = type_name};
static const PmTypeInfo g_other = {.shape = PM_SHAPE_OTHER};
static const PmTypeInfo g_bool = {.shape = PM_SHAPE_BOOL};

static const PmTypeInfo *optional_of(Arena *arena, PmType wrapped) {
    PmTypeInfo *type = ARENA_ALLOC(arena, PmTypeInfo);
    type->shape = PM_SHAPE_OPTIONAL;
    type->wrapped = wrapped;
    return type;
}

static const PmTypeInfo *tuple_of(Arena *arena, const PmTypeInfo *const *types, uint32_t count) {
    PmTypeInfo *type = ARENA_ALLOC(arena, PmTypeInfo);
    PmElem *elems = ARENA_ALLOC_N(arena, PmElem, count);
    for (uint32_t i = 0; i < count; i++) elems[i].type = types[i];
    type->shape = PM_SHAPE_TUPLE;
    type->elems = elems;
    type->elem_count = count;
    return type;
}

/* Case i has payload_count(i) values of type `payload`. */
static const PmTypeInfo *plain_enum(Arena *arena, uint32_t count, PmType payload) {
    PmTypeInfo *type = ARENA_ALLOC(arena, PmTypeInfo);
    PmCase *cases = ARENA_ALLOC_N(arena, PmCase, count);
    for (uint32_t i = 0; payload && i < count; i++) {
        PmElem *elem = ARENA_ALLOC(arena, PmElem);
        elem->type = payload;
        cases[i].payload = elem;
        cases[i].payload_count = 1;
    }
    type->shape = PM_SHAPE_ENUM;
    type->cases = cases;
    type->case_count = count;
    return type;
}

static const PmTypeInfo *repeated_tuple(Arena *arena, const PmTypeInfo *elem, uint32_t count) {
    const PmTypeInfo **types = ARENA_ALLOC_N(arena, const PmTypeInfo *, count);
    for (uint32_t i = 0; i < count; i++) types[i] = elem;
    return tuple_of(arena, types, count);
}

static const PmTypeInfo *random_type(Arena *arena, Rng *rng, uint32_t depth);

static const PmTypeInfo *random_enum(Arena *arena, Rng *rng, uint32_t depth) {
    PmTypeInfo *type = ARENA_ALLOC(arena, PmTypeInfo);
    uint32_t count = 1 + pick(rng, 4);
    PmCase *cases = ARENA_ALLOC_N(arena, PmCase, count);
    for (uint32_t i = 0; i < count; i++) {
        uint32_t payload_count = pick(rng, 3);
        PmElem *payload = ARENA_ALLOC_N(arena, PmElem, payload_count);
        for (uint32_t k = 0; k < payload_count; k++) payload[k].type = random_type(arena, rng, depth - 1);
        cases[i].payload = payload;
        cases[i].payload_count = payload_count;
    }
    type->shape = PM_SHAPE_ENUM;
    type->cases = cases;
    type->case_count = count;
    type->open = chance(rng, 25);
    return type;
}

static const PmTypeInfo *random_type(Arena *arena, Rng *rng, uint32_t depth) {
    if (depth == 0) return chance(rng, 60) ? &g_bool : &g_other;
    switch (pick(rng, 6)) {
        case 0: return &g_bool;
        case 1: return &g_other;
        case 2: return optional_of(arena, random_type(arena, rng, depth - 1));
        case 3: {
            const PmTypeInfo *types[4];
            uint32_t count = pick(rng, 5);
            for (uint32_t i = 0; i < count; i++) types[i] = random_type(arena, rng, depth - 1);
            return tuple_of(arena, types, count);
        }
        default: return random_enum(arena, rng, depth);
    }
}

/* ---- Patterns ---- */

static const AstExpr g_expr = {.kind = EXPR_ERROR};

static PmPat *new_pat(PmJob *job, PmPatKind kind, const PmPlace *place, uint32_t sub_count) {
    PmPat *pat = ARENA_ALLOC(job->arena, PmPat);
    pat->kind = kind;
    pat->place = place;
    pat->type = place->type;
    pat->sub_count = sub_count;
    pat->subs = sub_count ? ARENA_ALLOC_N(job->arena, PmPat *, sub_count) : NULL;
    return pat;
}

static PmPat *any(PmJob *job, const PmPlace *place) {
    return new_pat(job, PM_PAT_ANY, place, 0);
}

/* A case, Optional or Bool pattern whose parts match anything. */
static PmPat *case_pat(PmJob *job, const PmPlace *place, uint32_t index) {
    const PmTypeInfo *type = (const PmTypeInfo *)place->type;
    if (type->shape == PM_SHAPE_BOOL) {
        PmPat *pat = new_pat(job, PM_PAT_BOOL, place, 0);
        pat->case_index = index;
        return pat;
    }
    bool optional = type->shape == PM_SHAPE_OPTIONAL;
    uint32_t count = optional ? index : type->cases[index].payload_count;
    PmPat *pat = new_pat(job, PM_PAT_CASE, place, count);
    pat->case_index = index;
    for (uint32_t i = 0; i < count; i++) {
        PmType part = optional ? type->wrapped : type->cases[index].payload[i].type;
        pat->subs[i] = any(job, pm_place_payload(job, place, index, i, part));
    }
    return pat;
}

static PmPat *tuple_pat(PmJob *job, const PmPlace *place) {
    const PmTypeInfo *type = (const PmTypeInfo *)place->type;
    PmPat *pat = new_pat(job, PM_PAT_TUPLE, place, type->elem_count);
    for (uint32_t i = 0; i < type->elem_count; i++) {
        pat->subs[i] = any(job, pm_place_elem(job, place, i, type->elems[i].type));
    }
    return pat;
}

static PmPat *expr_pat(PmJob *job, const PmPlace *place) {
    PmPat *pat = new_pat(job, PM_PAT_EXPR, place, 0);
    pat->expr = &g_expr;
    pat->test_id = job->next_test++;
    return pat;
}

static PmPat *is_pat(PmJob *job, const PmPlace *place, PmType to) {
    PmPat *pat = new_pat(job, PM_PAT_IS, place, 1);
    pat->cast_type = to;
    pat->test_id = job->next_test++;
    pat->subs[0] = any(job, pm_place_cast(job, place, pat->test_id, to));
    return pat;
}

static PmPat *random_pat(PmJob *job, Rng *rng, const PmPlace *place, const Shape *shape, uint32_t depth) {
    const PmTypeInfo *type = (const PmTypeInfo *)place->type;
    if (chance(rng, shape->wildcard)) return any(job, place);
    PmPat *pat;
    if (chance(rng, shape->effect)) {
        bool is = depth && chance(rng, 50);
        pat = is ? is_pat(job, place, random_type(job->arena, rng, depth - 1)) : expr_pat(job, place);
    } else if (type->shape == PM_SHAPE_TUPLE) {
        pat = tuple_pat(job, place);
    } else if (type->shape == PM_SHAPE_ENUM) {
        pat = case_pat(job, place, pick(rng, type->case_count));
    } else if (type->shape == PM_SHAPE_OTHER) {
        return any(job, place);
    } else {
        pat = case_pat(job, place, pick(rng, 2));
    }
    for (uint32_t i = 0; i < pat->sub_count; i++) {
        pat->subs[i] = random_pat(job, rng, pat->subs[i]->place, shape, depth ? depth - 1 : 0);
    }
    return pat;
}

static size_t count_any(const PmPat *pat) {
    size_t count = pat->kind == PM_PAT_ANY;
    for (uint32_t i = 0; i < pat->sub_count; i++) count += count_any(pat->subs[i]);
    return count;
}

static void bind_some(const PmPat *pat, Rng *rng, PmClause *clause) {
    if (pat->kind == PM_PAT_ANY && chance(rng, 50)) {
        PmBind *bind = &clause->binds[clause->bind_count++];
        bind->place = pat->place;
        bind->type = pat->type;
    }
    for (uint32_t i = 0; i < pat->sub_count; i++) bind_some(pat->subs[i], rng, clause);
}

static PmClause *add_clause(PmJob *job, PmPat *pat, uint32_t body, uint32_t pattern) {
    PmClause *clause = pm_add_clause(job);
    clause->pat = pat;
    clause->body = body;
    clause->pattern = pattern;
    return clause;
}

static void add_random_clauses(PmJob *job, Rng *rng, uint32_t count, const Shape *shape) {
    uint32_t body = 0, pattern = 0;
    for (uint32_t i = 0; i < count; i++) {
        bool is_default = chance(rng, 4);
        PmPat *pat = is_default ? any(job, job->subject) : random_pat(job, rng, job->subject, shape, shape->max_depth);
        PmClause *clause = add_clause(job, pat, body, pattern);
        clause->is_default = is_default;
        clause->binds = ARENA_ALLOC_N(job->arena, PmBind, count_any(pat));
        if (!is_default) bind_some(pat, rng, clause);
        if (!is_default && chance(rng, shape->effect)) clause->where = &g_expr;
        bool same_body = chance(rng, 25);
        pattern = same_body ? pattern + 1 : 0;
        if (!same_body) body++;
    }
}

/* ---- Values ---- */

static Value *new_value(Arena *arena, PmType type, uint32_t tag, uint32_t part_count) {
    Value *value = ARENA_ALLOC(arena, Value);
    value->type = type;
    value->tag = tag;
    value->parts = ARENA_ALLOC_N(arena, Value *, part_count);
    return value;
}

/* A value that `pat` may match; anything where `pat` is NULL. */
static Value *random_value(Arena *arena, Rng *rng, PmType handle, const PmPat *pat, const World *world) {
    const PmTypeInfo *type = (const PmTypeInfo *)handle;
    if (pat && pat->kind == PM_PAT_IS) {
        world->casts[pat->test_id] = random_value(arena, rng, pat->cast_type, pat->subs[0], world);
    }
    if (pat && (pat->kind == PM_PAT_IS || pat->kind == PM_PAT_EXPR || pat->kind == PM_PAT_ANY)) pat = NULL;
    if (pat && chance(rng, 5)) pat = NULL;
    uint32_t tag = 0, count = 0;
    const PmElem *parts = NULL;
    PmElem wrapped = {.type = type->wrapped};
    if (type->shape == PM_SHAPE_TUPLE) {
        parts = type->elems;
        count = type->elem_count;
    } else if (type->shape == PM_SHAPE_OPTIONAL || type->shape == PM_SHAPE_BOOL) {
        tag = pat ? pat->case_index : pick(rng, 2);
        parts = &wrapped;
        count = type->shape == PM_SHAPE_OPTIONAL ? tag : 0;
    } else if (type->shape == PM_SHAPE_ENUM) {
        tag = pat ? pat->case_index : pick(rng, type->case_count + (type->open ? 1 : 0));
        if (tag < type->case_count) {
            parts = type->cases[tag].payload;
            count = type->cases[tag].payload_count;
        }
    }
    Value *value = new_value(arena, handle, tag, count);
    for (uint32_t i = 0; i < count; i++) {
        const PmPat *sub = pat && i < pat->sub_count ? pat->subs[i] : NULL;
        value->parts[i] = random_value(arena, rng, parts[i].type, sub, world);
    }
    return value;
}

static void fill_casts(Arena *arena, Rng *rng, const PmPat *pat, const World *world) {
    if (pat->kind == PM_PAT_IS && !world->casts[pat->test_id]) {
        world->casts[pat->test_id] = random_value(arena, rng, pat->cast_type, pat->subs[0], world);
    }
    for (uint32_t i = 0; i < pat->sub_count; i++) fill_casts(arena, rng, pat->subs[i], world);
}

static World random_world(const PmJob *job, Rng *rng, Value **subject) {
    World world = {.yes = ARENA_ALLOC_N(job->arena, bool, job->next_test),
                   .casts = ARENA_ALLOC_N(job->arena, Value *, job->next_test),
                   .where_ok = ARENA_ALLOC_N(job->arena, bool, job->clause_count)};
    uint32_t yes_percent = 30 + pick(rng, 60);
    for (uint32_t i = 0; i < job->next_test; i++) world.yes[i] = chance(rng, yes_percent);
    for (size_t i = 0; i < job->clause_count; i++) world.where_ok[i] = chance(rng, yes_percent);
    const PmPat *model = chance(rng, 75) && job->clause_count
                             ? job->clauses[pick(rng, (uint32_t)job->clause_count)].pat
                             : NULL;
    *subject = random_value(job->arena, rng, job->subject_type, model, &world);
    for (size_t i = 0; i < job->clause_count; i++) fill_casts(job->arena, rng, job->clauses[i].pat, &world);
    return world;
}

/* ---- The plain matcher ---- */

static Run new_run(const PmJob *job, const World *world, const Value *subject) {
    Run run = {.job = job, .world = world, .subject = subject};
    run.log_cap = job->next_test + job->clause_count;
    run.log = ARENA_ALLOC_N(job->arena, uint32_t, run.log_cap);
    run.seen = ARENA_ALLOC_N(job->arena, const Value *, job->next_place);
    run.proven = ARENA_ALLOC_N(job->arena, uint32_t, job->next_place);
    run.cast_done = ARENA_ALLOC_N(job->arena, bool, job->next_test);
    return run;
}

static void log_effect(Run *run, uint32_t effect) {
    if (run->log_count < run->log_cap) {
        run->log[run->log_count++] = effect;
    } else {
        run->problem = "a test with effects ran twice";
    }
}

static bool matches(Run *run, const PmPat *pat, const Value *value) {
    run->seen[pat->place->id] = value;
    switch (pat->kind) {
        case PM_PAT_ANY: return true;
        case PM_PAT_BOOL: return value->tag == pat->case_index;
        case PM_PAT_EXPR: log_effect(run, pat->test_id * 2); return run->world->yes[pat->test_id];
        case PM_PAT_IS:
            log_effect(run, pat->test_id * 2);
            return run->world->yes[pat->test_id] && matches(run, pat->subs[0], run->world->casts[pat->test_id]);
        case PM_PAT_CASE:
            if (value->tag != pat->case_index) return false;
            break;
        case PM_PAT_TUPLE: break;
    }
    for (uint32_t i = 0; i < pat->sub_count; i++) {
        if (!matches(run, pat->subs[i], value->parts[i])) return false;
    }
    return true;
}

static uint32_t run_plain(Run *run) {
    for (uint32_t i = 0; i < run->job->clause_count; i++) {
        const PmClause *clause = &run->job->clauses[i];
        if (!matches(run, clause->pat, run->subject)) continue;
        if (!clause->where) return i;
        log_effect(run, i * 2 + 1);
        if (run->world->where_ok[i]) return i;
    }
    return NONE;
}

/* ---- The tree ---- */

/* The value at `place`, if the tree has proved every case and cast above it. */
static const Value *load(Run *run, const PmPlace *place) {
    if (place->kind == PM_PLACE_SUBJECT) return run->subject;
    const Value *base = load(run, place->base);
    if (!base) return NULL;
    if (place->kind == PM_PLACE_ELEM) return base->parts[place->index];
    if (place->kind == PM_PLACE_CAST) {
        return run->cast_done[place->test_id] ? run->world->casts[place->test_id] : NULL;
    }
    bool proven = run->proven[place->base->id] == place->case_index + 1 && base->tag == place->case_index;
    return proven ? base->parts[place->index] : NULL;
}

static const Value *must_load(Run *run, const PmPlace *place, const Run *plain) {
    const Value *value = load(run, place);
    if (!value) run->problem = "a value was read before its case or cast was known";
    if (value && plain && plain->seen[place->id] != value) run->problem = "a wrong value was read";
    return value;
}

static void check_binds(Run *run, const PmClause *clause, const Run *plain) {
    for (uint32_t i = 0; i < clause->bind_count; i++) must_load(run, clause->binds[i].place, plain);
}

static const PmNode *step_cases(Run *run, const PmNode *node, bool once) {
    const Value *value = must_load(run, node->place, NULL);
    if (!value || value->tag >= node->edge_count) {
        run->problem = "a case has no edge";
        return NULL;
    }
    if (once && run->proven[node->place->id]) run->problem = "a case was tested twice";
    run->proven[node->place->id] = value->tag + 1;
    return node->edges[value->tag];
}

static const PmNode *step_test(Run *run, const PmNode *node, const Run *plain) {
    uint32_t id = node->test->test_id;
    if (node->place != node->test->place) run->problem = "a test looks at the wrong place";
    must_load(run, node->place, plain);
    log_effect(run, id * 2);
    if (run->world->yes[id] && node->kind == PM_NODE_IS) run->cast_done[id] = true;
    return run->world->yes[id] ? node->yes : node->no;
}

static uint32_t run_tree(Run *run, const Run *plain, bool once) {
    const PmNode *node = run->job->root;
    while (node && !run->problem) {
        uint32_t clause = node->clause ? (uint32_t)(node->clause - run->job->clauses) : NONE;
        switch (node->kind) {
            case PM_NODE_FAIL: return NONE;
            case PM_NODE_BODY: check_binds(run, node->clause, plain); return clause;
            case PM_NODE_CASES: node = step_cases(run, node, once); break;
            case PM_NODE_EXPR:
            case PM_NODE_IS: node = step_test(run, node, plain); break;
            case PM_NODE_WHERE:
                check_binds(run, node->clause, plain);
                log_effect(run, clause * 2 + 1);
                node = run->world->where_ok[clause] ? node->yes : node->no;
                break;
        }
    }
    if (!run->problem) run->problem = "an edge is missing";
    return NONE;
}

/* Runs both on one random value. Returns the chosen clause; *problem says what differs. */
static uint32_t compare(const PmJob *job, Rng *rng, bool once, const char **problem, size_t *effects) {
    Value *subject;
    World world = random_world(job, rng, &subject);
    Run plain = new_run(job, &world, subject), tree = new_run(job, &world, subject);
    uint32_t expected = run_plain(&plain);
    uint32_t chosen = run_tree(&tree, &plain, once);
    *problem = tree.problem;
    *effects += plain.log_count;
    if (*problem) return expected;
    if (chosen != expected) *problem = "another clause was chosen";
    if (tree.log_count != plain.log_count || memcmp(tree.log, plain.log, plain.log_count * sizeof(*plain.log)) != 0) {
        *problem = "other tests with effects ran";
    }
    return expected;
}

/* ---- Shape of the tree ---- */

typedef struct Graph {
    const PmNode **nodes; /* by id */
    uint32_t *uses;
    const PmNode **stack;
    size_t depth, count;
    bool bad;
} Graph;

static void visit(Graph *graph, const PmJob *job, const PmNode *node, bool is_edge) {
    if (!node || node->id >= job->node_count) {
        graph->bad = true;
        return;
    }
    if (is_edge) graph->uses[node->id]++;
    if (graph->nodes[node->id] == node) return;
    if (graph->nodes[node->id]) graph->bad = true;
    graph->nodes[node->id] = node;
    graph->count++;
    graph->stack[graph->depth++] = node;
}

/* Ids are unique, all nodes can be reached and the number of uses is right. */
static bool graph_is_sound(const PmJob *job) {
    Graph graph = {.nodes = ARENA_ALLOC_N(job->arena, const PmNode *, job->node_count),
                   .uses = ARENA_ALLOC_N(job->arena, uint32_t, job->node_count),
                   .stack = ARENA_ALLOC_N(job->arena, const PmNode *, job->node_count)};
    visit(&graph, job, job->root, false);
    while (graph.depth && !graph.bad) {
        const PmNode *node = graph.stack[--graph.depth];
        for (uint32_t i = 0; i < node->edge_count; i++) visit(&graph, job, node->edges[i], true);
        if (node->kind == PM_NODE_CASES || node->kind == PM_NODE_FAIL || node->kind == PM_NODE_BODY) continue;
        visit(&graph, job, node->yes, true);
        visit(&graph, job, node->no, true);
    }
    if (graph.bad || graph.count != job->node_count) return false;
    for (size_t i = 0; i < job->node_count; i++) {
        if (graph.uses[i] != graph.nodes[i]->uses) return false;
    }
    return true;
}

/* ---- Random problems ---- */

typedef struct Totals {
    size_t runs, matched, effects, max_nodes, branching;
} Totals;

static const char *one_problem(Arena *arena, Rng *rng, Totals *totals) {
    arena_reset(arena);
    PmJob job;
    uint32_t depth = chance(rng, 5) ? 0 : 1 + pick(rng, 4);
    const PmTypeInfo *elem = random_type(arena, rng, depth);
    pm_job_init(&job, arena, &g_types, PM_FORM_SWITCH, repeated_tuple(arena, elem, 1 + pick(rng, 2)));
    Shape shape = {.wildcard = 5 + pick(rng, 50), .effect = pick(rng, 3) * 15, .max_depth = 4};
    uint32_t count = chance(rng, 5) ? pick(rng, 40) : 1 + pick(rng, 8);
    add_random_clauses(&job, rng, count, &shape);
    if (job.error || !pm_build_tree(&job)) return job.error ? job.error : "not built";
    if (!graph_is_sound(&job)) return "the graph is wrong";
    if (job.node_count > totals->max_nodes) totals->max_nodes = job.node_count;
    totals->branching += job.node_count >= 4;
    bool once = job.node_count < 1000;
    if (LIMITED) once = false;
    for (int i = 0; i < 8; i++) {
        const char *problem;
        uint32_t clause = compare(&job, rng, once, &problem, &totals->effects);
        if (problem) return problem;
        totals->runs++;
        totals->matched += clause != NONE;
    }
    return NULL;
}

static void test_random(unsigned long problems, uint64_t seed) {
    Arena arena;
    arena_init(&arena, 1u << 20);
    Totals totals = {0};
    for (unsigned long i = 0; i < problems && g_failed < 5; i++) {
        Rng rng = {.state = (seed + i) * 0x9E3779B97F4A7C15u | 1};
        const char *problem = one_problem(&arena, &rng, &totals);
        if (!problem) continue;
        g_failed++;
        printf("FAIL: problem %llu: %s\n", (unsigned long long)(seed + i), problem);
    }
    printf("random: %lu problems (%zu with 4 nodes or more), %zu runs, %zu matched a clause, %zu effects, "
           "largest tree %zu nodes\n",
           problems, totals.branching, totals.runs, totals.matched, totals.effects, totals.max_nodes);
    arena_free(&arena);
}

/* ---- Large problems ---- */

/* Builds, compares on random values and prints the size. */
static size_t measure(PmJob *job, const char *name, int runs) {
    clock_t start = clock();
    bool built = pm_build_tree(job);
    double ms = (double)(clock() - start) * 1000.0 / CLOCKS_PER_SEC;
    check(built, name);
    if (!built) {
        printf("  %s\n", job->error ? job->error : "no reason");
        return SIZE_MAX;
    }
    check(graph_is_sound(job), name);
    Rng rng = {.state = 77};
    size_t effects = 0;
    for (int i = 0; i < runs; i++) {
        const char *problem;
        compare(job, &rng, false, &problem, &effects);
        if (!problem) continue;
        printf("FAIL: %s: %s\n", name, problem);
        g_failed++;
        break;
    }
    printf("%-58s %6zu clauses %8zu nodes %8.1f ms\n", name, job->clause_count, job->node_count, ms);
    return job->node_count;
}

static void random_matrix(const char *name, uint32_t columns, uint32_t cases, uint32_t clauses, uint32_t wildcard,
                          uint32_t effect, size_t limit) {
    Arena arena;
    arena_init(&arena, 1u << 20);
    PmJob job;
    pm_job_init(&job, &arena, &g_types, PM_FORM_SWITCH,
                repeated_tuple(&arena, plain_enum(&arena, cases, NULL), columns));
    Rng rng = {.state = 4711};
    const Shape shape = {.wildcard = wildcard, .effect = effect, .max_depth = 0};
    for (uint32_t i = 0; i < clauses; i++) {
        PmPat *pat = tuple_pat(&job, job.subject);
        for (uint32_t k = 0; k < columns; k++) pat->subs[k] = random_pat(&job, &rng, pat->subs[k]->place, &shape, 0);
        for (uint32_t k = 0; k < 2; k++) { /* no clause that ends the problem early */
            uint32_t column = pick(&rng, columns);
            pat->subs[column] = case_pat(&job, pat->subs[column]->place, pick(&rng, cases));
        }
        PmClause *clause = add_clause(&job, pat, i, 0);
        if (chance(&rng, effect)) clause->where = &g_expr;
    }
    check(measure(&job, name, 300) <= limit, "the tree is small");
    arena_free(&arena);
}

static void test_large_enum(uint32_t cases, uint32_t clauses, size_t limit) {
    Arena arena;
    arena_init(&arena, 1u << 20);
    PmJob job;
    pm_job_init(&job, &arena, &g_types, PM_FORM_SWITCH, plain_enum(&arena, cases, &g_bool));
    for (uint32_t i = 0; i < clauses; i++) {
        PmPat *pat = case_pat(&job, job.subject, i % cases);
        if (i / cases < 2) pat->subs[0] = case_pat(&job, pat->subs[0]->place, i / cases);
        add_clause(&job, pat, i, 0);
    }
    check(measure(&job, "one enum, every case with true and false", 300) <= limit, "the tree is small");
    arena_free(&arena);
}

static void test_literals(uint32_t count) {
    Arena arena;
    arena_init(&arena, 1u << 20);
    PmJob job;
    pm_job_init(&job, &arena, &g_types, PM_FORM_SWITCH, &g_other);
    for (uint32_t i = 0; i < count; i++) add_clause(&job, expr_pat(&job, job.subject), i, 0);
    add_clause(&job, any(&job, job.subject), count, 0)->is_default = true;
    check(measure(&job, "literals and default", 20) == 2 * (size_t)count + 1, "one test per literal");
    arena_free(&arena);
}

static void test_large(void) {
    test_large_enum(100, 200, 301);
    test_large_enum(5000, 10000, 15001);
    test_literals(20000);
    random_matrix("6 enums of 4 cases, 30% wildcards", 6, 4, 200, 30, 0, 20000);
    random_matrix("6 enums of 4 cases, 60% wildcards", 6, 4, 200, 60, 0, 20000);
    random_matrix("6 enums of 100 cases, 50% wildcards", 6, 100, 200, 50, 0, 40000);
    random_matrix("6 enums of 4 cases, 40% wildcards, effects", 6, 4, 200, 40, 20, 60000);
    random_matrix("12 enums of 4 cases, 70% wildcards", 12, 4, 200, 70, 0, 60000);
    random_matrix("40 enums of 3 cases, 90% wildcards", 40, 3, 200, 90, 0, 80000);
    random_matrix("40 enums of 3 cases, 90% wildcards", 40, 3, 2000, 90, 0, 800000);
    random_matrix("2000 enums of 3 cases, no wildcards", 2000, 3, 3, 0, 0, 40000);
}

/* ---- Small cases with a known answer ---- */

static void start(PmJob *job, Arena *arena, PmType type) {
    pm_job_init(job, arena, &g_types, PM_FORM_SWITCH, type);
}

static void test_double_optional(Arena *arena) {
    PmJob job;
    start(&job, arena, optional_of(arena, optional_of(arena, &g_other)));
    PmPat *outer = case_pat(&job, job.subject, 1);
    outer->subs[0] = case_pat(&job, outer->subs[0]->place, 1);
    add_clause(&job, outer, 0, 0);
    PmPat *middle = case_pat(&job, job.subject, 1);
    middle->subs[0] = case_pat(&job, middle->subs[0]->place, 0);
    add_clause(&job, middle, 1, 0);
    add_clause(&job, case_pat(&job, job.subject, 0), 2, 0);
    check(pm_build_tree(&job) && job.node_count == 5, "two switches and three bodies, no fail");
    const PmNode *root = job.root;
    check(root->kind == PM_NODE_CASES && root->edge_count == 2 && root->edges[0]->clause == &job.clauses[2],
          "nil is found first");
    check(root->edges[1]->kind == PM_NODE_CASES && root->edges[1]->edges[0]->clause == &job.clauses[1],
          "some(nil) is found second");
}

/* (~= e, .a) then (.b, _): e runs even if .a will fail, as it stands before .a in the source. */
static void test_effect_before_case(Arena *arena) {
    PmJob job;
    start(&job, arena, repeated_tuple(arena, &g_bool, 2));
    PmPat *first = tuple_pat(&job, job.subject);
    first->subs[0] = expr_pat(&job, first->subs[0]->place);
    first->subs[1] = case_pat(&job, first->subs[1]->place, 1);
    add_clause(&job, first, 0, 0);
    add_clause(&job, any(&job, job.subject), 1, 0);
    check(pm_build_tree(&job) && job.root->kind == PM_NODE_EXPR, "the expression runs first");
    check(job.root->yes->kind == PM_NODE_CASES && job.root->no->kind == PM_NODE_BODY, "then the case test");
}

/* (.a, _) then (~= e, .b): with .a the expression never runs. */
static void test_no_needless_effect(Arena *arena) {
    PmJob job;
    start(&job, arena, repeated_tuple(arena, &g_bool, 2));
    PmPat *first = tuple_pat(&job, job.subject), *second = tuple_pat(&job, job.subject);
    first->subs[0] = case_pat(&job, first->subs[0]->place, 1);
    second->subs[0] = expr_pat(&job, second->subs[0]->place);
    second->subs[1] = case_pat(&job, second->subs[1]->place, 1);
    add_clause(&job, first, 0, 0);
    add_clause(&job, second, 1, 0);
    check(pm_build_tree(&job) && job.root->kind == PM_NODE_CASES, "the case test runs first");
    check(job.root->edges[1]->kind == PM_NODE_BODY && job.root->edges[0]->kind == PM_NODE_EXPR,
          "the expression only runs if the first clause failed");
}

static void test_open_enum(Arena *arena) {
    PmJob job;
    PmTypeInfo type = *plain_enum(arena, 2, NULL);
    type.open = true;
    pm_job_init(&job, arena, &g_types, PM_FORM_SWITCH, &type);
    add_clause(&job, case_pat(&job, job.subject, 0), 0, 0);
    add_clause(&job, case_pat(&job, job.subject, 1), 1, 0);
    add_clause(&job, any(&job, job.subject), 2, 0)->is_unknown = true;
    check(pm_build_tree(&job) && job.root->edge_count == 3, "an open enum has one more edge");
    check(job.root->edges[2]->clause == &job.clauses[2], "an unknown case goes to @unknown default");
}

static void test_empty(Arena *arena) {
    PmJob job;
    start(&job, arena, &g_other);
    check(pm_build_tree(&job) && job.root->kind == PM_NODE_FAIL && job.node_count == 1, "no clause: fail");
}

static bool unknown_info(void *user, PmType type, PmTypeInfo *out) {
    (void)user;
    (void)type;
    (void)out;
    return false;
}

static void check_refused(PmJob *job, const char *what) {
    check(!pm_build_tree(job) && job->error && !job->root, what);
}

static void test_refusals(Arena *arena) {
    PmJob job;
    start(&job, arena, optional_of(arena, &g_bool));
    PmPat *pat = case_pat(&job, job.subject, 1);
    pat->subs[0] = case_pat(&job, pat->subs[0]->place, 1);
    pat->subs[0]->place = job.subject;
    add_clause(&job, pat, 0, 0);
    check_refused(&job, "a sub-pattern at the wrong place is refused");

    start(&job, arena, &g_bool);
    add_clause(&job, case_pat(&job, job.subject, 1), 0, 0)->pat->case_index = 2;
    check_refused(&job, "a case that the type does not have is refused");

    start(&job, arena, &g_other);
    add_clause(&job, new_pat(&job, PM_PAT_CASE, job.subject, 0), 0, 0);
    check_refused(&job, "a case of a type without cases is refused");

    start(&job, arena, &g_bool);
    add_clause(&job, NULL, 0, 0);
    check_refused(&job, "a clause without a pattern is refused");

    const PmTypes unknown = {.info = unknown_info};
    pm_job_init(&job, arena, &unknown, PM_FORM_SWITCH, &g_bool);
    add_clause(&job, new_pat(&job, PM_PAT_BOOL, job.subject, 0), 0, 0);
    check_refused(&job, "an unknown type is refused");
}

/* `levels` Optionals inside each other. */
static bool build_deep(Arena *arena, uint32_t levels) {
    PmType type = &g_bool;
    for (uint32_t i = 0; i < levels; i++) type = optional_of(arena, type);
    PmJob job;
    pm_job_init(&job, arena, &g_types, PM_FORM_SWITCH, type);
    PmPat *outer = case_pat(&job, job.subject, 1), *at = outer;
    for (uint32_t i = 1; i < levels; i++) at = at->subs[0] = case_pat(&job, at->subs[0]->place, 1);
    add_clause(&job, outer, 0, 0);
    bool built = pm_build_tree(&job);
    check(built ? job.node_count == levels + 2 : job.error != NULL, "one switch per level, a body and a fail");
    return built;
}

static void test_small(void) {
    Arena arena;
    arena_init(&arena, 1u << 20);
    test_double_optional(&arena);
    test_effect_before_case(&arena);
    test_no_needless_effect(&arena);
    test_open_enum(&arena);
    test_empty(&arena);
    test_refusals(&arena);
    check(build_deep(&arena, 1000), "1000 levels are fine");
    check(!build_deep(&arena, 1100), "1100 levels are refused");
    arena_free(&arena);
}

int main(int argc, char **argv) {
    unsigned long problems = argc > 1 ? strtoul(argv[1], NULL, 10) : 300000;
    uint64_t seed = argc > 2 ? strtoull(argv[2], NULL, 10) : 1;
    if (!LIMITED) test_small();
    if (!LIMITED) test_large();
    test_random(problems, seed);
    printf("%s\n", g_failed ? "FAILED" : "OK");
    return g_failed ? 1 : 0;
}
