/*
 * pattern_walk.c: turns the decision tree into calls of an emitter (see pattern.h).
 *
 * The tree is a graph without cycles. The walk first puts all steps in one line, then emits them from left to
 * right. Bodies stand in source order; every test stands just before the first body that needs it, and always
 * before the steps it leads to. So all jumps go forward and each label is placed exactly once.
 */
#include "pattern.h"

#include <stdlib.h>

#define NO_STEP UINT32_MAX

/* Step i below node_count is the node with id i. Step node_count + i undoes the names of the where node i. */
typedef struct Walk {
    PmJob *job;
    const PmEmitter *emitter;
    uint32_t node_count;
    const PmNode **nodes; /* by id; NULL if not reachable */
    uint32_t *found;      /* reachable node ids, in the order they were found */
    uint32_t found_count;
    uint32_t max_targets;
    uint32_t *pred_start; /* by step: its predecessors are preds[pred_start[s]] up to preds[pred_start[s + 1]] */
    uint32_t *preds;
    uint32_t *order;
    uint32_t order_count;
    PmLabel *labels; /* by step; PM_NO_LABEL until something jumps there */
    PmLabel *targets;
} Walk;

static bool no_memory(Walk *w) {
    return pm_refuse(w->job, "out of memory");
}

static bool bad_tree(Walk *w, const char *what) {
    return pm_refuse(w->job, "the decision tree is malformed: %s", what);
}

/* ---- The graph of steps ---- */

static uint32_t child_count(const PmNode *node) {
    switch (node->kind) {
        case PM_NODE_CASES: return node->edge_count;
        case PM_NODE_EXPR:
        case PM_NODE_IS:
        case PM_NODE_WHERE: return 2;
        case PM_NODE_FAIL:
        case PM_NODE_BODY: break;
    }
    return 0;
}

static const PmNode *child(const PmNode *node, uint32_t i) {
    if (node->kind == PM_NODE_CASES) return node->edges[i];
    return i ? node->no : node->yes;
}

static bool needs_unbind(const PmNode *node) {
    return node->kind == PM_NODE_WHERE && node->clause->bind_count > 0;
}

static uint32_t next_count(const Walk *w, uint32_t step) {
    return step < w->node_count ? child_count(w->nodes[step]) : 1;
}

/* The step behind edge `i`; NO_STEP for a case that cannot happen. */
static uint32_t next_step(const Walk *w, uint32_t step, uint32_t i) {
    if (step >= w->node_count) return w->nodes[step - w->node_count]->no->id;
    const PmNode *node = w->nodes[step];
    if (i == 1 && needs_unbind(node)) return w->node_count + step;
    const PmNode *to = child(node, i);
    return to ? to->id : NO_STEP;
}

/* ---- Finding and checking the nodes ---- */

static bool check_test(Walk *w, const PmNode *node, PmPatKind kind) {
    const PmPat *test = node->test;
    if (!test || test->kind != kind || !test->place) return bad_tree(w, "a test without its pattern");
    if (node->place && node->place != test->place) return bad_tree(w, "a test of another value than its pattern");
    return true;
}

static bool check_node(Walk *w, const PmNode *node) {
    switch (node->kind) {
        case PM_NODE_FAIL: return true;
        case PM_NODE_BODY: return node->clause || bad_tree(w, "a body without a clause");
        case PM_NODE_CASES:
            return (node->place && (node->edges || !node->edge_count)) || bad_tree(w, "a switch without a value");
        case PM_NODE_EXPR: return check_test(w, node, PM_PAT_EXPR);
        case PM_NODE_IS: return check_test(w, node, PM_PAT_IS);
        case PM_NODE_WHERE:
            if (!node->clause || !node->clause->where) return bad_tree(w, "a where test without a where clause");
            if (!node->yes || node->yes->kind != PM_NODE_BODY || node->yes->clause != node->clause) {
                return bad_tree(w, "a where clause that does not lead to its body");
            }
            return true;
    }
    return bad_tree(w, "an unknown kind of node");
}

/* The names of a clause with a where clause are bound by the where test, so its body has no other way in. */
static bool check_edge(Walk *w, const PmNode *from, uint32_t i) {
    const PmNode *to = child(from, i);
    if (!to) return from->kind == PM_NODE_CASES || bad_tree(w, "a test without an outcome");
    if (to->kind != PM_NODE_BODY || !to->clause || !to->clause->where) return true;
    if (from->kind == PM_NODE_WHERE && i == 0 && from->clause == to->clause) return true;
    return bad_tree(w, "a body that skips its where clause");
}

static bool find_node(Walk *w, const PmNode *node) {
    if (node->id >= w->node_count) return bad_tree(w, "a node id out of range");
    if (w->nodes[node->id] == node) return true;
    if (w->nodes[node->id]) return bad_tree(w, "two nodes with one id");
    if (!check_node(w, node)) return false;
    w->nodes[node->id] = node;
    w->found[w->found_count++] = node->id;
    if (child_count(node) > w->max_targets) w->max_targets = child_count(node);
    return true;
}

static bool find_nodes(Walk *w, const PmNode *root) {
    if (root->kind == PM_NODE_BODY && root->clause && root->clause->where) {
        return bad_tree(w, "a body that skips its where clause");
    }
    if (!find_node(w, root)) return false;
    for (uint32_t i = 0; i < w->found_count; i++) {
        const PmNode *node = w->nodes[w->found[i]];
        for (uint32_t k = 0; k < child_count(node); k++) {
            if (!check_edge(w, node, k)) return false;
            if (child(node, k) && !find_node(w, child(node, k))) return false;
        }
    }
    return true;
}

/* ---- Putting the steps in order ---- */

typedef void (*EdgeFn)(Walk *w, uint32_t from, uint32_t to);

static void each_edge_of(Walk *w, uint32_t step, EdgeFn fn) {
    for (uint32_t i = 0; i < next_count(w, step); i++) {
        uint32_t to = next_step(w, step, i);
        if (to != NO_STEP) fn(w, step, to);
    }
}

static void each_edge(Walk *w, EdgeFn fn) {
    for (uint32_t i = 0; i < w->found_count; i++) {
        uint32_t step = w->found[i];
        each_edge_of(w, step, fn);
        if (needs_unbind(w->nodes[step])) each_edge_of(w, w->node_count + step, fn);
    }
}

static void count_pred(Walk *w, uint32_t from, uint32_t to) {
    (void)from;
    w->pred_start[to + 1]++;
}

static void add_pred(Walk *w, uint32_t from, uint32_t to) {
    w->preds[w->pred_start[to + 1]++] = from;
}

static bool link_preds(Walk *w) {
    size_t edges = w->found_count; /* the unbind steps */
    for (uint32_t i = 0; i < w->found_count; i++) edges += child_count(w->nodes[w->found[i]]);
    if (edges >= UINT32_MAX) return pm_refuse(w->job, "too many cases");
    size_t steps = (size_t)w->node_count * 2;
    w->pred_start = ARENA_ALLOC_N(w->job->arena, uint32_t, steps + 2);
    w->preds = ARENA_ALLOC_N(w->job->arena, uint32_t, edges);
    if (!w->pred_start || !w->preds) return no_memory(w);

    /* Counts sit two places to the right, so that add_pred can move each start up to its end. */
    w->pred_start++;
    each_edge(w, count_pred);
    for (size_t s = 1; s <= steps; s++) w->pred_start[s] += w->pred_start[s - 1];
    w->pred_start--;
    each_edge(w, add_pred);
    return true;
}

typedef struct End { /* a step that leads nowhere */
    uint32_t body, pattern, step, found;
} End;

static int compare_numbers(uint32_t a, uint32_t b) {
    return (a > b) - (a < b);
}

static int compare_ends(const void *left, const void *right) {
    const End *a = (const End *)left, *b = (const End *)right;
    int by_body = compare_numbers(a->body, b->body);
    if (by_body) return by_body;
    int by_pattern = compare_numbers(a->pattern, b->pattern);
    return by_pattern ? by_pattern : compare_numbers(a->found, b->found);
}

/* Bodies in source order, then the rest. */
static End *sorted_ends(Walk *w, uint32_t *count) {
    End *ends = ARENA_ALLOC_N(w->job->arena, End, w->found_count);
    if (!ends) return NULL;
    *count = 0;
    for (uint32_t i = 0; i < w->found_count; i++) {
        const PmNode *node = w->nodes[w->found[i]];
        if (child_count(node)) continue;
        End end = {.body = UINT32_MAX, .pattern = UINT32_MAX, .step = node->id, .found = i};
        if (node->kind == PM_NODE_BODY) {
            end.body = node->clause->body;
            end.pattern = node->clause->pattern;
        }
        ends[(*count)++] = end;
    }
    qsort(ends, *count, sizeof(End), compare_ends);
    return ends;
}

typedef struct Visit {
    uint32_t *stack;
    uint32_t *next_pred; /* by step */
    enum { NEW = 0, OPEN, DONE } *state;
} Visit;

/* Appends `end` after everything that leads to it and is not placed yet. */
static bool place_with_preds(Walk *w, Visit *v, uint32_t end) {
    uint32_t depth = 0;
    v->stack[depth++] = end;
    v->state[end] = OPEN;
    while (depth) {
        uint32_t step = v->stack[depth - 1];
        uint32_t at = w->pred_start[step] + v->next_pred[step];
        if (at == w->pred_start[step + 1]) {
            v->state[step] = DONE;
            w->order[w->order_count++] = step;
            depth--;
            continue;
        }
        v->next_pred[step]++;
        uint32_t pred = w->preds[at];
        if (v->state[pred] == OPEN) return bad_tree(w, "a cycle");
        if (v->state[pred] == DONE) continue;
        v->state[pred] = OPEN;
        v->stack[depth++] = pred;
    }
    return true;
}

static bool order_steps(Walk *w) {
    Arena *arena = w->job->arena;
    size_t steps = (size_t)w->node_count * 2;
    Visit v = {.stack = ARENA_ALLOC_N(arena, uint32_t, steps), .next_pred = ARENA_ALLOC_N(arena, uint32_t, steps)};
    v.state = arena_alloc_zero(arena, steps * sizeof(*v.state), _Alignof(uint64_t));
    w->order = ARENA_ALLOC_N(arena, uint32_t, steps);
    uint32_t end_count = 0;
    End *ends = sorted_ends(w, &end_count);
    if (!v.stack || !v.next_pred || !v.state || !w->order || !ends) return no_memory(w);
    for (uint32_t i = 0; i < end_count; i++) {
        if (!place_with_preds(w, &v, ends[i].step)) return false;
    }
    for (uint32_t i = 0; i < w->found_count; i++) {
        if (v.state[w->found[i]] != DONE) return bad_tree(w, "a cycle");
    }
    return true;
}

/* ---- Emitting ---- */

static bool done(Walk *w, bool ok) {
    return ok || pm_refuse(w->job, "the code generator cannot emit this pattern match");
}

static bool label_of(Walk *w, uint32_t step, PmLabel *out) {
    if (w->labels[step] == PM_NO_LABEL) w->labels[step] = w->emitter->new_label(w->emitter->user);
    *out = w->labels[step];
    return done(w, *out != PM_NO_LABEL);
}

static bool emit_cases(Walk *w, const PmNode *node) {
    for (uint32_t i = 0; i < node->edge_count; i++) {
        uint32_t to = next_step(w, node->id, i);
        w->targets[i] = PM_NO_LABEL;
        if (to != NO_STEP && !label_of(w, to, &w->targets[i])) return false;
    }
    return done(w, w->emitter->switch_cases(w->emitter->user, node->place, w->targets, node->edge_count));
}

static bool emit_cast(Walk *w, const PmPat *test, PmLabel yes, PmLabel no) {
    const PmPlace *result = pm_place_cast(w->job, test->place, test->test_id, test->cast_type);
    if (!result || w->job->error) return false;
    return done(w, w->emitter->test_cast(w->emitter->user, test, result, yes, no));
}

static bool emit_bind(Walk *w, const PmClause *clause) {
    return !clause->bind_count || done(w, w->emitter->bind(w->emitter->user, clause));
}

static bool emit_test(Walk *w, const PmNode *node) {
    const PmEmitter *e = w->emitter;
    PmLabel yes, no;
    if (!label_of(w, next_step(w, node->id, 0), &yes) || !label_of(w, next_step(w, node->id, 1), &no)) return false;
    if (node->kind == PM_NODE_EXPR) return done(w, e->test_expr(e->user, node->test, yes, no));
    if (node->kind == PM_NODE_IS) return emit_cast(w, node->test, yes, no);
    return emit_bind(w, node->clause) && done(w, e->test_where(e->user, node->clause, yes, no));
}

static bool emit_body(Walk *w, const PmClause *clause) {
    if (!clause->where && !emit_bind(w, clause)) return false;
    return done(w, w->emitter->body(w->emitter->user, clause));
}

static bool emit_unbind(Walk *w, uint32_t step, uint32_t following) {
    const PmEmitter *e = w->emitter;
    if (!done(w, e->unbind(e->user, w->nodes[step - w->node_count]->clause))) return false;
    uint32_t to = next_step(w, step, 0);
    if (to == following) return true;
    PmLabel label;
    return label_of(w, to, &label) && done(w, e->jump(e->user, label));
}

static bool emit_step(Walk *w, uint32_t step, uint32_t following) {
    const PmEmitter *e = w->emitter;
    if (w->labels[step] != PM_NO_LABEL && !done(w, e->place_label(e->user, w->labels[step]))) return false;
    if (step >= w->node_count) return emit_unbind(w, step, following);
    const PmNode *node = w->nodes[step];
    switch (node->kind) {
        case PM_NODE_FAIL: return done(w, e->fail(e->user));
        case PM_NODE_BODY: return emit_body(w, node->clause);
        case PM_NODE_CASES: return emit_cases(w, node);
        case PM_NODE_EXPR:
        case PM_NODE_IS:
        case PM_NODE_WHERE: break;
    }
    return emit_test(w, node);
}

static bool emit_steps(Walk *w) {
    size_t steps = (size_t)w->node_count * 2;
    w->labels = ARENA_ALLOC_N(w->job->arena, PmLabel, steps);
    w->targets = ARENA_ALLOC_N(w->job->arena, PmLabel, w->max_targets);
    if (!w->labels || !w->targets) return no_memory(w);
    for (size_t i = 0; i < steps; i++) w->labels[i] = PM_NO_LABEL;
    for (uint32_t i = 0; i < w->order_count; i++) {
        uint32_t following = i + 1 < w->order_count ? w->order[i + 1] : NO_STEP;
        if (!emit_step(w, w->order[i], following)) return false;
    }
    return true;
}

bool pm_walk(PmJob *job, const PmEmitter *emitter) {
    if (job->error) return false;
    if (!job->root) return pm_refuse(job, "there is no decision tree to emit");
    if (job->node_count >= UINT32_MAX / 2) return pm_refuse(job, "too many cases");
    Walk w = {.job = job, .emitter = emitter, .node_count = (uint32_t)job->node_count};
    w.nodes = ARENA_ALLOC_N(job->arena, const PmNode *, job->node_count);
    w.found = ARENA_ALLOC_N(job->arena, uint32_t, job->node_count);
    if (!w.nodes || !w.found) return no_memory(&w);
    return find_nodes(&w, job->root) && link_preds(&w) && order_steps(&w) && emit_steps(&w);
}
