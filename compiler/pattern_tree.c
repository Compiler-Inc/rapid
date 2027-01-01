/*
 * pattern_tree.c: clauses -> decision tree (see pattern.h).
 *
 * Every clause becomes a row: its tests in source order, then its where clause. A state is the list of rows
 * that can still match, best first. A test in a row is answered in one of two ways:
 *   - A case test has no effects. It is answered for all rows at once, which removes it from them. A row whose
 *     case test failed keeps the tests with effects that come before it: they still have to run.
 *   - A cast, an expression or a where clause runs only when it is the next test of the first row.
 * So tests with effects run exactly as if the clauses were tried one by one. The stock compiler agrees for
 * `if case`; in a switch it can test the case in `(expression, .a)` first and then skip the expression.
 * Rows and states are kept once each, so an equal state is an equal pointer and gets one node.
 *
 * Unusual clauses could still need a huge tree. Past a limit, a failed row continues with the untouched rows
 * after it. That forgets answers and may ask for the same case again, but the rest of the tree is then as small
 * as the source. Such a tree of an exhaustive switch can contain a PM_NODE_FAIL that is never reached.
 */
#include "pattern.h"

#define PM_MAX_DEPTH 1000u
#ifndef PM_TREE_MIN_NODES
#define PM_TREE_MIN_NODES 1000u
#endif
#ifndef PM_TREE_NODES_PER_STEP
#define PM_TREE_NODES_PER_STEP 4u
#endif
#ifndef PM_TREE_MIN_WORK
#define PM_TREE_MIN_WORK 4000000u
#endif
#define PM_TREE_WORK_PER_STEP 32u

typedef enum StepKind {
    STEP_CASE, /* enum case, Optional or Bool: no effects */
    STEP_EXPR,
    STEP_IS,
    STEP_WHERE,
    STEP_ACCEPT, /* last step of a row that matches */
    STEP_DEAD,   /* last step of a row that cannot match */
} StepKind;

typedef struct Step {
    StepKind kind;
    uint32_t clause;
    const PmPat *pat;
    uint32_t edge_count; /* CASE */
} Step;

/* A row (head: Step) or a state (head: row). Equal lists are the same pointer. */
typedef struct List List;
struct List {
    void *head;
    List *tail;
    PmNode *node; /* of a state */
};

typedef struct Items {
    void **ptr;
    size_t count, cap;
} Items;

typedef struct Builder {
    PmJob *job;
    bool failed;
    List *nil; /* the row that cannot match, and the state without rows */
    List **table;
    size_t table_count, table_cap;
    List **after; /* by clause: the state of all untouched rows after it */
    Items todo;   /* states whose node is not filled in */
    Items steps, rows, choices;
    List **split;
    size_t split_cap;
    size_t *score; /* by place id */
    size_t score_count;
    size_t step_count, work;
    size_t node_count;
} Builder;

static void fail(Builder *b) {
    b->failed = true;
    pm_refuse(b->job, "out of memory");
}

static void add_item(Builder *b, Items *items, void *item) {
    if (items->count == items->cap) {
        size_t cap = items->cap ? items->cap * 2 : 32;
        void **ptr = ARENA_ALLOC_N(b->job->arena, void *, cap);
        if (!ptr) {
            fail(b);
            return;
        }
        if (items->count) memcpy(ptr, items->ptr, items->count * sizeof(*ptr));
        items->ptr = ptr;
        items->cap = cap;
    }
    items->ptr[items->count++] = item;
}

/* ---- Lists ---- */

static size_t list_slot(List *const *table, size_t cap, const void *head, const List *tail) {
    uint64_t hash = (uint64_t)(uintptr_t)head * 0x9E3779B97F4A7C15u;
    hash = (hash ^ (hash >> 29) ^ (uint64_t)(uintptr_t)tail) * 0xBF58476D1CE4E5B9u;
    size_t i = (size_t)(hash ^ (hash >> 32)) & (cap - 1);
    while (table[i] && (table[i]->head != head || table[i]->tail != tail)) i = (i + 1) & (cap - 1);
    return i;
}

static bool grow_table(Builder *b) {
    if (b->table_count < b->table_cap / 2) return true;
    size_t cap = b->table_cap ? b->table_cap * 2 : 256;
    List **table = ARENA_ALLOC_N(b->job->arena, List *, cap);
    if (!table) return false;
    for (size_t i = 0; i < b->table_cap; i++) {
        List *list = b->table[i];
        if (list) table[list_slot(table, cap, list->head, list->tail)] = list;
    }
    b->table = table;
    b->table_cap = cap;
    return true;
}

/* Without memory the result is nil, which is safe to use until the caller sees b->failed. */
static List *cons(Builder *b, void *head, List *tail) {
    if (!grow_table(b)) {
        fail(b);
        return b->nil;
    }
    size_t i = list_slot(b->table, b->table_cap, head, tail);
    if (b->table[i]) return b->table[i];
    List *list = ARENA_ALLOC(b->job->arena, List);
    if (!list) {
        fail(b);
        return b->nil;
    }
    list->head = head;
    list->tail = tail;
    b->table[i] = list;
    b->table_count++;
    return list;
}

static Step *first_step(const List *row) {
    return (Step *)row->head;
}

/* The state with `row` before the rows of `rest`. */
static List *add_row(Builder *b, List *row, List *rest) {
    StepKind kind = first_step(row)->kind;
    if (kind == STEP_DEAD) return rest;
    return cons(b, row, kind == STEP_ACCEPT ? b->nil : rest);
}

/* ---- Clauses to rows ---- */

static Step *new_step(Builder *b, StepKind kind, uint32_t clause, const PmPat *pat) {
    Step *step = ARENA_ALLOC(b->job->arena, Step);
    if (!step) {
        fail(b);
        return NULL;
    }
    step->kind = kind;
    step->clause = clause;
    step->pat = pat;
    add_item(b, &b->steps, step);
    b->step_count++;
    return step;
}

/* Number of edges of a node that tests `pat`; 0: refused. */
static uint32_t count_edges(PmJob *job, const PmPat *pat) {
    PmTypeInfo info = {0};
    PmType type = pat->place->type;
    if (!type || !job->types->info(job->types->user, type, &info)) {
        pm_refuse(job, "the type of a matched value is unknown");
        return 0;
    }
    uint32_t cases = 0;
    if (pat->kind == PM_PAT_BOOL) {
        cases = info.shape == PM_SHAPE_BOOL ? 2 : 0;
    } else if (info.shape == PM_SHAPE_OPTIONAL) {
        cases = 2;
    } else if (info.shape == PM_SHAPE_ENUM) {
        cases = info.case_count;
    }
    if (pat->case_index >= cases) {
        pm_refuse(job, "a case pattern does not fit the type of the matched value");
        return 0;
    }
    bool open = info.shape == PM_SHAPE_ENUM && info.open;
    if (open && cases == UINT32_MAX) {
        pm_refuse(job, "an enum has too many cases");
        return 0;
    }
    return cases + (open ? 1 : 0);
}

static bool is_place_of_sub(const PmPat *pat, uint32_t i) {
    const PmPlace *place = pat->subs[i]->place;
    if (!place || place->base != pat->place) return false;
    switch (pat->kind) {
        case PM_PAT_TUPLE: return place->kind == PM_PLACE_ELEM && place->index == i;
        case PM_PAT_CASE:
            return place->kind == PM_PLACE_PAYLOAD && place->case_index == pat->case_index && place->index == i;
        case PM_PAT_IS: return place->kind == PM_PLACE_CAST && place->test_id == pat->test_id && i == 0;
        case PM_PAT_ANY:
        case PM_PAT_BOOL:
        case PM_PAT_EXPR: break;
    }
    return false;
}

static bool add_steps(Builder *b, uint32_t clause, const PmPat *pat, uint32_t depth);

static bool add_sub_steps(Builder *b, uint32_t clause, const PmPat *pat, uint32_t depth) {
    for (uint32_t i = 0; i < pat->sub_count; i++) {
        if (!pat->subs || !pat->subs[i]) return pm_refuse(b->job, "a pattern is incomplete");
        if (pat->subs[i]->kind == PM_PAT_ANY) continue;
        if (!is_place_of_sub(pat, i)) return pm_refuse(b->job, "a pattern looks at the wrong part of the value");
        if (!add_steps(b, clause, pat->subs[i], depth + 1)) return false;
    }
    return true;
}

static bool add_case_step(Builder *b, uint32_t clause, const PmPat *pat, uint32_t depth) {
    uint32_t edge_count = count_edges(b->job, pat);
    if (!edge_count) return false;
    Step *step = new_step(b, STEP_CASE, clause, pat);
    if (!step) return false;
    step->edge_count = edge_count;
    if (pat->place->id >= b->score_count) b->score_count = (size_t)pat->place->id + 1;
    return add_sub_steps(b, clause, pat, depth);
}

/* Appends the tests of `pat` to b->steps, in the order of the source. */
static bool add_steps(Builder *b, uint32_t clause, const PmPat *pat, uint32_t depth) {
    if (depth > PM_MAX_DEPTH) return pm_refuse(b->job, "a pattern is nested too deeply");
    if (pat->kind == PM_PAT_ANY) return true;
    if (!pat->place) return pm_refuse(b->job, "a pattern has no value to look at");
    switch (pat->kind) {
        case PM_PAT_ANY: return true;
        case PM_PAT_TUPLE: return add_sub_steps(b, clause, pat, depth);
        case PM_PAT_CASE:
        case PM_PAT_BOOL: return add_case_step(b, clause, pat, depth);
        case PM_PAT_EXPR: return new_step(b, STEP_EXPR, clause, pat) != NULL;
        case PM_PAT_IS:
            return new_step(b, STEP_IS, clause, pat) && add_sub_steps(b, clause, pat, depth);
    }
    return pm_refuse(b->job, "a pattern of unknown kind");
}

/* The row of a clause; NULL if refused. */
static List *make_row(Builder *b, uint32_t index) {
    const PmClause *clause = &b->job->clauses[index];
    b->steps.count = 0;
    if (!clause->pat) {
        pm_refuse(b->job, "a clause has no pattern");
        return NULL;
    }
    if (!add_steps(b, index, clause->pat, 0)) return NULL;
    if (clause->where && !new_step(b, STEP_WHERE, index, NULL)) return NULL;
    if (!new_step(b, STEP_ACCEPT, index, NULL) || b->failed) return NULL;
    List *row = NULL;
    for (size_t i = b->steps.count; i > 0; i--) row = cons(b, b->steps.ptr[i - 1], row);
    return row;
}

/* The state of all clauses; NULL if refused. */
static List *make_first_state(Builder *b) {
    size_t count = b->job->clause_count;
    if (count > UINT32_MAX) {
        pm_refuse(b->job, "too many clauses");
        return NULL;
    }
    b->after = ARENA_ALLOC_N(b->job->arena, List *, count);
    if (!b->after) {
        fail(b);
        return NULL;
    }
    List *state = b->nil;
    for (size_t i = count; i > 0; i--) {
        List *row = make_row(b, (uint32_t)(i - 1));
        if (!row) return NULL;
        b->after[i - 1] = state;
        state = add_row(b, row, state);
    }
    return state;
}

/* ---- Answering a case test for all rows ---- */

/* The step of `row` that tests `place`, or NULL. */
static List *find_test(Builder *b, List *row, const PmPlace *place) {
    for (List *at = row; at; at = at->tail) {
        b->work++;
        const Step *step = first_step(at);
        if (step->kind == STEP_CASE && step->pat->place == place) return at;
    }
    return NULL;
}

/* `row` once the test at `at` is known to succeed or fail. */
static List *answer(Builder *b, List *row, const List *at, bool success) {
    b->steps.count = 0;
    for (List *before = row; before != at; before = before->tail) add_item(b, &b->steps, before->head);
    List *result = success ? at->tail : b->nil;
    for (size_t i = b->steps.count; i > 0; i--) {
        Step *step = (Step *)b->steps.ptr[i - 1];
        if (result == b->nil && step->kind == STEP_CASE) continue; /* no effect depends on it any more */
        result = cons(b, step, result);
    }
    return result;
}

static void add_row_to_all(Builder *b, List *row, uint32_t edge_count) {
    List *last = NULL, *last_result = NULL;
    for (uint32_t i = 0; i < edge_count; i++) {
        if (b->split[i] != last) {
            last = b->split[i];
            last_result = add_row(b, row, last);
            b->work++;
        }
        b->split[i] = last_result;
    }
}

/* Sets b->split[i] to what is left of `state` when the value at the place of `test` has case i. */
static void split_state(Builder *b, List *state, const Step *test) {
    b->rows.count = 0;
    for (List *at = state; at != b->nil; at = at->tail) add_item(b, &b->rows, at->head);
    for (size_t i = b->rows.count; i > 0; i--) {
        List *row = (List *)b->rows.ptr[i - 1];
        List *at = find_test(b, row, test->pat->place);
        if (!at) {
            add_row_to_all(b, row, test->edge_count);
            continue;
        }
        uint32_t hit = first_step(at)->pat->case_index;
        List *before = b->split[hit];
        List *missed = answer(b, row, at, false);
        if (missed != b->nil) add_row_to_all(b, missed, test->edge_count);
        b->split[hit] = add_row(b, answer(b, row, at, true), before);
    }
}

static bool reserve_split(Builder *b, uint32_t edge_count) {
    if (edge_count > b->split_cap) {
        size_t cap = (size_t)edge_count * 2;
        b->split = ARENA_ALLOC_N(b->job->arena, List *, cap);
        b->split_cap = b->split ? cap : 0;
        if (!b->split) fail(b);
    }
    return !b->failed;
}

/* ---- Which case test first ---- */

/* The case tests of `row` that no test with effects precedes. */
static void find_choices(Builder *b, List *row) {
    b->choices.count = 0;
    for (List *at = row; at && first_step(at)->kind == STEP_CASE; at = at->tail) {
        add_item(b, &b->choices, at->head);
        b->work++;
    }
}

/* Raises the score of the places that `row` tests too, if all rows before it did. */
static bool raise_scores(Builder *b, List *row, size_t rows_before) {
    bool any = false;
    for (List *at = row; at; at = at->tail) {
        const Step *step = first_step(at);
        b->work++;
        if (step->kind != STEP_CASE || b->score[step->pat->place->id] != rows_before) continue;
        b->score[step->pat->place->id]++;
        any = true;
    }
    return any;
}

/* The test of the first row that most of the rows directly below it need as well. On a tie the first one: an
   enclosing case comes before its parts and every row that needs a part needs the case, so it is never skipped. */
static const Step *choose_test(Builder *b, List *state) {
    find_choices(b, (List *)state->head);
    const Step *best = first_step((List *)state->head);
    if (b->choices.count < 2) return best;
    for (size_t i = 0; i < b->choices.count; i++) b->score[((Step *)b->choices.ptr[i])->pat->place->id] = 1;
    size_t row_count = 1;
    for (List *at = state->tail; at != b->nil && raise_scores(b, (List *)at->head, row_count); at = at->tail) {
        row_count++;
    }
    size_t best_score = 0;
    for (size_t i = 0; i < b->choices.count; i++) {
        const Step *step = (Step *)b->choices.ptr[i];
        size_t *score = &b->score[step->pat->place->id];
        if (*score > best_score) {
            best = step;
            best_score = *score;
        }
        *score = 0;
    }
    return best;
}

/* ---- Nodes ---- */

static PmNode *node_of(Builder *b, List *state) {
    if (!state->node) {
        state->node = ARENA_ALLOC(b->job->arena, PmNode);
        if (!state->node || b->node_count >= UINT32_MAX) {
            fail(b);
            return NULL;
        }
        state->node->id = (uint32_t)b->node_count++;
        add_item(b, &b->todo, state);
    }
    return state->node;
}

static PmNode *edge_to(Builder *b, List *state) {
    PmNode *node = node_of(b, state);
    if (node) node->uses++;
    return node;
}

static bool over_limit(Builder *b) {
    b->job->forgets |= b->node_count > PM_TREE_MIN_NODES + b->step_count * PM_TREE_NODES_PER_STEP ||
                       b->work > PM_TREE_MIN_WORK + b->step_count * PM_TREE_WORK_PER_STEP;
    return b->job->forgets;
}

static void fill_cases(Builder *b, List *state) {
    List *row = (List *)state->head;
    bool simple = over_limit(b);
    const Step *test = simple ? first_step(row) : choose_test(b, state);
    PmNode *node = state->node;
    node->kind = PM_NODE_CASES;
    node->place = test->pat->place;
    node->edge_count = test->edge_count;
    node->edges = ARENA_ALLOC_N(b->job->arena, PmNode *, test->edge_count);
    if (!node->edges) fail(b);
    if (!reserve_split(b, test->edge_count)) return;

    List *rest = simple ? b->after[test->clause] : b->nil;
    for (uint32_t i = 0; i < test->edge_count; i++) b->split[i] = rest;
    if (simple) {
        b->split[test->pat->case_index] = add_row(b, row->tail, rest);
    } else {
        split_state(b, state, test);
    }
    for (uint32_t i = 0; i < test->edge_count; i++) node->edges[i] = edge_to(b, b->split[i]);
}

static void fill_yes_no(Builder *b, List *state, PmNodeKind kind) {
    List *row = (List *)state->head;
    const Step *step = first_step(row);
    List *rest = over_limit(b) ? b->after[step->clause] : state->tail;
    PmNode *node = state->node;
    node->kind = kind;
    if (kind == PM_NODE_WHERE) {
        node->clause = &b->job->clauses[step->clause];
    } else {
        node->test = step->pat;
        node->place = step->pat->place;
    }
    node->yes = edge_to(b, add_row(b, row->tail, rest));
    node->no = edge_to(b, rest);
}

static void fill_node(Builder *b, List *state) {
    if (state == b->nil) {
        state->node->kind = PM_NODE_FAIL;
        return;
    }
    const Step *step = first_step((List *)state->head);
    switch (step->kind) {
        case STEP_CASE: fill_cases(b, state); return;
        case STEP_EXPR: fill_yes_no(b, state, PM_NODE_EXPR); return;
        case STEP_IS: fill_yes_no(b, state, PM_NODE_IS); return;
        case STEP_WHERE: fill_yes_no(b, state, PM_NODE_WHERE); return;
        case STEP_ACCEPT:
            state->node->kind = PM_NODE_BODY;
            state->node->clause = &b->job->clauses[step->clause];
            return;
        case STEP_DEAD: break;
    }
    b->failed = true;
    pm_refuse(b->job, "the decision tree has a row that cannot match");
}

bool pm_build_tree(PmJob *job) {
    if (job->error) return false;
    if (!job->types || !job->types->info) return pm_refuse(job, "the types of the matched value are unknown");
    Step dead = {.kind = STEP_DEAD};
    Builder b = {.job = job};
    b.nil = cons(&b, &dead, NULL);
    if (b.failed) return false;
    List *first = make_first_state(&b);
    if (!first) return false;
    b.score = ARENA_ALLOC_N(job->arena, size_t, b.score_count);
    if (!b.score) fail(&b);
    PmNode *root = node_of(&b, first);
    while (b.todo.count && !b.failed) fill_node(&b, (List *)b.todo.ptr[--b.todo.count]);
    if (b.failed || !root) return false;
    job->root = root;
    job->node_count = b.node_count;
    return true;
}
