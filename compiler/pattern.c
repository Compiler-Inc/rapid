/* pattern.c: memory, places, messages and readable dumps of the pattern-match compiler (see pattern.h). */
#include "pattern.h"

#include <stdarg.h>
#include <stdio.h>

#define PM_MAX_DEPTH 1000u

/* ---- Memory and messages ---- */

/* Room for one more element; NULL if there is no memory. */
static void *grow(Arena *arena, void *items, size_t count, size_t *cap, size_t size, size_t align) {
    if (count < *cap) return items;
    size_t new_cap = *cap ? *cap * 2 : 8;
    if (new_cap <= *cap || new_cap > SIZE_MAX / 2 / size) return NULL;
    void *bigger = arena_alloc_zero(arena, new_cap * size, align);
    if (!bigger) return NULL;
    if (count) memcpy(bigger, items, count * size);
    *cap = new_cap;
    return bigger;
}

static const char *format_text(Arena *arena, const char *fmt, va_list args) __attribute__((format(printf, 2, 0)));
static const char *format_text(Arena *arena, const char *fmt, va_list args) {
    va_list again;
    va_copy(again, args);
    int len = vsnprintf(NULL, 0, fmt, args);
    char *text = len < 0 ? NULL : (char *)arena_alloc(arena, (size_t)len + 1, 1);
    if (text) vsnprintf(text, (size_t)len + 1, fmt, again);
    va_end(again);
    return text;
}

bool pm_refuse(PmJob *job, const char *fmt, ...) {
    if (job->error) return false;
    va_list args;
    va_start(args, fmt);
    job->error = format_text(job->arena, fmt, args);
    va_end(args);
    if (!job->error) job->error = "out of memory";
    return false;
}

void pm_diag(PmJob *job, SrcLoc loc, bool is_error, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    const char *message = format_text(job->arena, fmt, args);
    va_end(args);
    PmDiag *diags = (PmDiag *)grow(job->arena, job->diags, job->diag_count, &job->diag_cap, sizeof(PmDiag),
                                   _Alignof(PmDiag));
    if (!message || !diags) {
        pm_refuse(job, "out of memory");
        return;
    }
    job->diags = diags;
    PmDiag *diag = &diags[job->diag_count++];
    diag->loc = loc;
    diag->is_error = is_error;
    diag->message = message;
}

PmClause *pm_add_clause(PmJob *job) {
    PmClause *clauses = (PmClause *)grow(job->arena, job->clauses, job->clause_count, &job->clause_cap,
                                         sizeof(PmClause), _Alignof(PmClause));
    if (!clauses) {
        pm_refuse(job, "out of memory");
        return NULL;
    }
    job->clauses = clauses;
    PmClause *clause = &clauses[job->clause_count++];
    memset(clause, 0, sizeof(*clause));
    return clause;
}

/* ---- Places ---- */

static size_t place_hash(const PmPlace *place) {
    const uint32_t parts[] = {place->base ? place->base->id : UINT32_MAX, (uint32_t)place->kind, place->case_index,
                              place->index, place->test_id};
    uint64_t hash = 14695981039346656037u;
    for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); i++) hash = (hash ^ parts[i]) * 1099511628211u;
    return (size_t)(hash ^ (hash >> 32));
}

static bool place_equal(const PmPlace *a, const PmPlace *b) {
    return a->kind == b->kind && a->base == b->base && a->case_index == b->case_index && a->index == b->index &&
           a->test_id == b->test_id;
}

/* The slot of `place`, or the free slot where it belongs. The table is never full. */
static uint32_t *place_slot(const PmJob *job, const PmPlace *place) {
    size_t mask = job->place_index_cap - 1;
    size_t i = place_hash(place) & mask;
    while (job->place_index[i] && !place_equal(job->places[job->place_index[i] - 1], place)) i = (i + 1) & mask;
    return &job->place_index[i];
}

static bool grow_place_index(PmJob *job) {
    if (job->place_count + 1 <= job->place_index_cap / 2) return true;
    size_t cap = job->place_index_cap ? job->place_index_cap * 2 : 32;
    if (job->place_count >= UINT32_MAX - 1 || cap > SIZE_MAX / 2 / sizeof(uint32_t)) return false;
    uint32_t *index = ARENA_ALLOC_N(job->arena, uint32_t, cap);
    if (!index) return false;
    job->place_index = index;
    job->place_index_cap = cap;
    for (size_t i = 0; i < job->place_count; i++) *place_slot(job, job->places[i]) = (uint32_t)i + 1;
    return true;
}

/* An equal place must have the same type: a different one would make the generated code read garbage. */
static const PmPlace *known_place(PmJob *job, PmPlace *place, PmType type) {
    if (!place->type) place->type = type;
    const PmTypes *types = job->types;
    if (type && type != place->type && types && types->same && !types->same(types->user, type, place->type)) {
        pm_refuse(job, "one place of the matched value has two types");
    }
    return place;
}

static const PmPlace *add_place(PmJob *job, PmPlace place) {
    if (!grow_place_index(job)) goto no_memory;
    uint32_t *slot = place_slot(job, &place);
    if (*slot) return known_place(job, job->places[*slot - 1], place.type);

    PmPlace **places = (PmPlace **)grow(job->arena, job->places, job->place_count, &job->place_cap,
                                        sizeof(PmPlace *), _Alignof(PmPlace *));
    PmPlace *added = ARENA_ALLOC(job->arena, PmPlace);
    if (!places || !added) goto no_memory;
    *added = place;
    added->id = job->next_place++;
    job->places = places;
    places[job->place_count++] = added;
    *slot = (uint32_t)job->place_count;
    return added;

no_memory:
    pm_refuse(job, "out of memory");
    return NULL;
}

static const PmPlace *add_place_below(PmJob *job, const PmPlace *base, PmPlace place) {
    if (!base) {
        pm_refuse(job, "a part of the matched value has no parent");
        return NULL;
    }
    place.base = base;
    return add_place(job, place);
}

const PmPlace *pm_place_elem(PmJob *job, const PmPlace *base, uint32_t index, PmType type) {
    return add_place_below(job, base, (PmPlace){.kind = PM_PLACE_ELEM, .index = index, .type = type});
}

const PmPlace *pm_place_payload(PmJob *job, const PmPlace *base, uint32_t case_index, uint32_t index, PmType type) {
    return add_place_below(
        job, base, (PmPlace){.kind = PM_PLACE_PAYLOAD, .case_index = case_index, .index = index, .type = type});
}

const PmPlace *pm_place_cast(PmJob *job, const PmPlace *base, uint32_t test_id, PmType type) {
    return add_place_below(job, base, (PmPlace){.kind = PM_PLACE_CAST, .test_id = test_id, .type = type});
}

void pm_job_init(PmJob *job, Arena *arena, const PmTypes *types, PmForm form, PmType subject_type) {
    memset(job, 0, sizeof(*job));
    job->arena = arena;
    job->types = types;
    job->form = form;
    job->subject_type = subject_type;
    job->subject = add_place(job, (PmPlace){.kind = PM_PLACE_SUBJECT, .type = subject_type});
}

/* ---- Text ---- */

typedef struct Text {
    Arena *arena;
    const PmTypes *types;
    char *ptr;
    size_t len, cap;
    bool failed;
} Text;

static bool text_reserve(Text *t, size_t extra) {
    if (t->failed) return false;
    if (extra < t->cap - t->len) return true;
    size_t cap = (t->len + extra + 1) * 2;
    char *ptr = (char *)arena_alloc(t->arena, cap, 1);
    if (!ptr) {
        t->failed = true;
        return false;
    }
    if (t->len) memcpy(ptr, t->ptr, t->len);
    ptr[t->len] = '\0';
    t->ptr = ptr;
    t->cap = cap;
    return true;
}

static void put_view(Text *t, StrView s) {
    if (!s.len || !text_reserve(t, s.len)) return;
    memcpy(t->ptr + t->len, s.ptr, s.len);
    t->len += s.len;
    t->ptr[t->len] = '\0';
}

static void put(Text *t, const char *s) {
    put_view(t, sv_from_cstr(s));
}

static void put_number(Text *t, const char *before, size_t number) {
    char digits[32];
    snprintf(digits, sizeof(digits), "%zu", number);
    put(t, before);
    put(t, digits);
}

static const char *finish_text(Text *t) {
    if (t->failed) return "<out of memory>";
    return t->ptr ? t->ptr : "";
}

static void put_type(Text *t, PmType type) {
    const char *name = type && t->types && t->types->name ? t->types->name(t->types->user, type) : NULL;
    put(t, name ? name : "?");
}

static void put_case_name(Text *t, PmType type, uint32_t index) {
    PmTypeInfo info = {0};
    bool known = type && t->types && t->types->info && t->types->info(t->types->user, type, &info);
    if (known && info.shape == PM_SHAPE_OPTIONAL && index < 2) {
        put(t, index ? "some" : "none");
    } else if (known && info.shape == PM_SHAPE_BOOL && index < 2) {
        put(t, index ? "true" : "false");
    } else if (known && info.shape == PM_SHAPE_ENUM && index < info.case_count) {
        put_view(t, info.cases[index].name);
    } else if (known && info.shape == PM_SHAPE_ENUM && info.open && index == info.case_count) {
        put(t, "unknown");
    } else {
        put_number(t, "case", index);
    }
}

/* `$` is the subject: `$.1`, `$.some(0)`, `$.pair(all)`, `$.as#3`. */
static void put_place(Text *t, const PmPlace *place, uint32_t depth) {
    if (!place || depth > PM_MAX_DEPTH) {
        put(t, "...");
        return;
    }
    if (place->kind == PM_PLACE_SUBJECT) {
        put(t, "$");
        return;
    }
    put_place(t, place->base, depth + 1);
    if (place->kind == PM_PLACE_CAST) {
        put_number(t, ".as#", place->test_id);
    } else if (place->kind == PM_PLACE_ELEM) {
        put_number(t, ".", place->index);
    } else {
        put(t, ".");
        put_case_name(t, place->base ? place->base->type : NULL, place->case_index);
        if (place->index == PM_ALL_PAYLOAD) {
            put(t, "(all)");
        } else {
            put_number(t, "(", place->index);
            put(t, ")");
        }
    }
}

/* Enough of an expression to recognize it. */
static void put_expr(Text *t, const AstExpr *e, uint32_t depth) {
    if (!e || depth > 8) {
        put(t, "...");
        return;
    }
    switch (e->kind) {
        case EXPR_INT:
        case EXPR_FLOAT:
        case EXPR_STRING: put_view(t, e->as.lit); return;
        case EXPR_BOOL: put(t, e->as.bool_val ? "true" : "false"); return;
        case EXPR_NIL: put(t, "nil"); return;
        case EXPR_IDENT: put_view(t, e->as.ident.name); return;
        case EXPR_IMPLICIT_MEMBER:
            put(t, ".");
            put_view(t, e->as.ident.name);
            return;
        case EXPR_PREFIX:
            put_view(t, e->as.op_expr.op);
            put_expr(t, e->as.op_expr.rhs, depth + 1);
            return;
        case EXPR_BINARY:
            put_expr(t, e->as.op_expr.lhs, depth + 1);
            put(t, " ");
            put_view(t, e->as.op_expr.op);
            put(t, " ");
            put_expr(t, e->as.op_expr.rhs, depth + 1);
            return;
        default:
            put(t, "<");
            put(t, ast_expr_kind_name(e->kind));
            put(t, ">");
            return;
    }
}

static void put_pattern(Text *t, const PmPat *pat, uint32_t depth);

static void put_subs(Text *t, const PmPat *pat, uint32_t depth) {
    put(t, "(");
    for (uint32_t i = 0; i < pat->sub_count; i++) {
        if (i) put(t, ", ");
        put_pattern(t, pat->subs[i], depth + 1);
    }
    put(t, ")");
}

static void put_cast(Text *t, const PmPat *pat, uint32_t depth) {
    const PmPat *sub = pat->sub_count ? pat->subs[0] : NULL;
    bool plain = !sub || sub->kind == PM_PAT_ANY;
    if (!plain) {
        put(t, "(");
        put_pattern(t, sub, depth + 1);
        put(t, " ");
    }
    put(t, plain ? "is " : "as ");
    put_type(t, pat->cast_type);
    if (!plain) put(t, ")");
}

static void put_pattern(Text *t, const PmPat *pat, uint32_t depth) {
    if (!pat || depth > PM_MAX_DEPTH) {
        put(t, "...");
        return;
    }
    switch (pat->kind) {
        case PM_PAT_ANY: put(t, "_"); return;
        case PM_PAT_TUPLE: put_subs(t, pat, depth); return;
        case PM_PAT_CASE:
            put(t, ".");
            put_case_name(t, pat->type, pat->case_index);
            if (pat->sub_count) put_subs(t, pat, depth);
            return;
        case PM_PAT_BOOL: put(t, pat->case_index ? "true" : "false"); return;
        case PM_PAT_EXPR:
            put(t, "~= ");
            put_expr(t, pat->expr, 0);
            return;
        case PM_PAT_IS: put_cast(t, pat, depth); return;
    }
    put(t, "?");
}

const char *pm_dump_pattern(Arena *arena, const PmTypes *types, const PmPat *pat) {
    Text t = {.arena = arena, .types = types};
    put_pattern(&t, pat, 0);
    return finish_text(&t);
}

/* ---- Dump of the tree: one line per node, numbered in the order a reader meets them ---- */

typedef struct TreeDump {
    Text text;
    const PmNode **order;
    size_t count;
    uint32_t *number; /* by node id: number + 1, 0 if not met yet */
    size_t node_count;
} TreeDump;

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

/* False if a node has a bad id. */
static bool number_nodes(TreeDump *d, const PmNode *root) {
    const PmNode **stack = NULL;
    size_t depth = 0, cap = 0;
    const PmNode *node = root;
    for (;;) {
        if (node && (node->id >= d->node_count)) return false;
        if (node && d->number[node->id] && d->order[d->number[node->id] - 1] != node) return false;
        if (node && !d->number[node->id]) {
            d->order[d->count++] = node;
            d->number[node->id] = (uint32_t)d->count;
            for (uint32_t i = child_count(node); i > 0; i--) {
                stack = (const PmNode **)grow(d->text.arena, stack, depth, &cap, sizeof(*stack), _Alignof(PmNode *));
                if (!stack) return false;
                stack[depth++] = child(node, i - 1);
            }
        }
        if (!depth) return true;
        node = stack[--depth];
    }
}

static void put_edge(TreeDump *d, const PmNode *to) {
    if (to) {
        put_number(&d->text, " -> n", d->number[to->id] - 1);
    } else {
        put(&d->text, " -> none");
    }
}

static void put_yes_no(TreeDump *d, const PmNode *node) {
    put(&d->text, ": yes");
    put_edge(d, node->yes);
    put(&d->text, ", no");
    put_edge(d, node->no);
}

static void put_clause(Text *t, const PmClause *clause) {
    if (!clause) {
        put(t, " ?");
        return;
    }
    put_number(t, " ", clause->body);
    put_number(t, ".", clause->pattern);
    for (uint32_t i = 0; i < clause->bind_count; i++) {
        put(t, i ? ", " : " [");
        put_view(t, clause->binds[i].name.name);
        put(t, " = ");
        put_place(t, clause->binds[i].place, 0);
    }
    if (clause->bind_count) put(t, "]");
}

static void put_cases_node(TreeDump *d, const PmNode *node) {
    put(&d->text, "switch ");
    put_place(&d->text, node->place, 0);
    put(&d->text, ":");
    for (uint32_t i = 0; i < node->edge_count; i++) {
        put(&d->text, i ? ", " : " ");
        put_case_name(&d->text, node->place ? node->place->type : NULL, i);
        put_edge(d, node->edges[i]);
    }
}

static void put_test_node(TreeDump *d, const PmNode *node) {
    Text *t = &d->text;
    put(t, "test ");
    put_place(t, node->place ? node->place : node->test ? node->test->place : NULL, 0);
    put(t, " ");
    if (!node->test) {
        put(t, "?");
    } else if (node->kind == PM_NODE_EXPR) {
        put(t, "~= ");
        put_expr(t, node->test->expr, 0);
    } else {
        put(t, "is ");
        put_type(t, node->test->cast_type);
        put_number(t, " #", node->test->test_id);
    }
    put_yes_no(d, node);
}

static void put_node(TreeDump *d, const PmNode *node) {
    Text *t = &d->text;
    switch (node->kind) {
        case PM_NODE_FAIL: put(t, "fail"); break;
        case PM_NODE_BODY:
            put(t, "body");
            put_clause(t, node->clause);
            break;
        case PM_NODE_CASES: put_cases_node(d, node); break;
        case PM_NODE_EXPR:
        case PM_NODE_IS: put_test_node(d, node); break;
        case PM_NODE_WHERE:
            put(t, "where");
            put_clause(t, node->clause);
            put(t, " ");
            put_expr(t, node->clause ? node->clause->where : NULL, 0);
            put_yes_no(d, node);
            break;
    }
    put(t, "\n");
}

const char *pm_dump_tree(Arena *arena, const PmJob *job) {
    if (!job->root) return "no tree\n";
    TreeDump d = {.text = {.arena = arena, .types = job->types}, .node_count = job->node_count};
    d.order = ARENA_ALLOC_N(arena, const PmNode *, job->node_count);
    d.number = ARENA_ALLOC_N(arena, uint32_t, job->node_count);
    if (!d.order || !d.number) return "<out of memory>";
    if (!number_nodes(&d, job->root)) return "bad node ids\n";
    for (size_t i = 0; i < d.count; i++) {
        put_number(&d.text, "n", i);
        put(&d.text, ": ");
        put_node(&d, d.order[i]);
    }
    return finish_text(&d.text);
}
