/*
 * lw_switch.c: switch and catch. The pattern compiler (compiler/pattern.h) decides the order of the tests; this file turns
 * its graph into blocks, one for each node.
 *
 * The value is held in one place and only looked at. A node finds the part it tests from there, so nothing has to be handed
 * from block to block. The one thing that is made on the way, the result of a cast, has memory of its own; it is ended on
 * the edge behind which nobody needs it.
 *
 * When a clause has been chosen, its variables get copies. Whether the value ends before the statements run or behind them
 * can be seen by a program, so it is decided as the stock compiler does it: see `find_late`. */
#include "lw_flow.h"
#include "tt_priv.h"

#include "../compiler/pattern.h"

#define NOWHERE UINT32_MAX

/* A clause that is entered from several places: it has more than one pattern, or the clause before it falls through. */
typedef struct Body {
    bool shared;
    LwJump jump;                 /* takes the variables that are objects */
    ONE_VEC(const TtPat *) vars; /* the VAR patterns of its first pattern */
    IrValue **memory;            /* for each variable: where its value goes if it exists only in memory */
    bool late;                   /* the value ends behind the statements */
} Body;

/* A piece of the value that lives and ends by itself: the elements of a tuple that all clauses take apart, else the whole. */
typedef struct Piece {
    struct Piece *of;            /* it is split into these, NULL: it is one */
    uint32_t count;
    LwVal owner;
    IrValue *v;                  /* to look at */
    bool *late;                  /* by clause: it ends behind the statements */
    bool used;                   /* a pattern tests it or gives it a name */
} Piece;

/* Something to end when a clause is chosen, though its cleanup is not the last one. */
typedef struct Early {
    enum { END_BORROW, DESTROY, DESTROY_ADDR } how;
    IrValue *v;
    LwCleanup cleanup;
    const Piece *piece;          /* what it ends or lends, NULL: nothing of the value itself */
} Early;

typedef struct Known { uint32_t node; IrValue *v; } Known;     /* found for the node with that number + 1 */

typedef struct Cast {
    const TtPat *is;
    bool used;                   /* somebody looks at the result */
    IrValue *memory;
    LwCleanup cleanup;           /* in the node that is being made */
    bool taken;                  /* a variable has it */
    bool moved;                  /* and it is no longer in the memory */
} Cast;

typedef struct LateTest { const TtPat *pat; const PmPlace *place; } LateTest;
typedef struct LateList { ONE_VEC(LateTest) items; } LateList;

typedef struct Sw {
    LwJump key;                  /* first: a fallthrough finds the switch by it. Not a place to go to */
    LwFn *f;
    const LwChoice *of;
    LwJump *end;
    PmJob job;
    Body *bodies;
    uint32_t now;                /* the clause whose statements are being made */
    Piece whole;                 /* object: borrowed; or memory */
    bool in_memory;
    bool copyable;               /* if not, a clause takes the value apart: nothing is looked at in a copy */
    bool lent;                   /* it cannot be copied and stays where it is stored: variables are lent their parts */
    ONE_VEC(Cast) casts;         /* by test id */
    ONE_VEC(LateList) late;      /* by clause of job: TT_P_EXPR tests that refer to a binding of the same clause */
    uint32_t words;              /* of a set of casts */
    uint64_t *live;              /* for each node: casts that it or a node behind it looks at */
    IrBlock **blocks;            /* by node */
    ONE_VEC(PmNode *) todo;
    Known *places, *payloads;    /* by place: its value, and the payload of the enum there */
    ONE_VEC(Early) held, early;  /* `held`: of the value itself; `early`: of the node */
    LwScope parts;               /* in a node: the scope behind the results of casts */
    PmNode *node;
    struct { uint32_t key, value; } *case_numbers;            /* key: id of the case + 1 */
    uint32_t case_count, case_cap;
    uint32_t *votes;             /* by node, for the most frequent target */
    bool *idle;                  /* by clause of the job: neither it nor a clause behind it looks at the value */
} Sw;

static const TtStmt falls_from;
static const TtExpr late_mark;

static bool refuse(Sw *w, OneWhy why, const char *what) {
    return lw_refuse(w->f, why, ONE_CAP_PATTERNS, w->of->loc, "%s", what);
}

/* ---- The number of a case in its enum ---- */

static uint32_t number_slot(const Sw *w, uint32_t key) {
    uint32_t i = key * 2654435769u;
    i ^= i >> 16;
    for (i &= w->case_cap - 1; w->case_numbers[i].key && w->case_numbers[i].key != key; i = (i + 1) & (w->case_cap - 1)) {}
    return i;
}

static void add_numbers(Sw *w, const DclList *all) {
    uint32_t need = 2 * (w->case_count + all->count) + 1;
    if (need > w->case_cap) {
        Sw old = *w;
        for (w->case_cap = 16; w->case_cap < need; w->case_cap *= 2) {}
        w->case_numbers = one_alloc(w->f->cx->arena, w->case_cap * sizeof *w->case_numbers);
        for (uint32_t i = 0; i < old.case_cap; i++) {
            if (old.case_numbers[i].key) w->case_numbers[number_slot(w, old.case_numbers[i].key)] = old.case_numbers[i];
        }
    }
    for (uint32_t i = 0; i < all->count; i++) {
        uint32_t at = number_slot(w, all->items[i]->id + 1);
        w->case_numbers[at].key = all->items[i]->id + 1;
        w->case_numbers[at].value = i;
    }
    w->case_count += all->count;
}

static bool case_number(Sw *w, const Ty *ty, const Dcl *decl, uint32_t *out) {
    DclList all;
    if (!decl || !lw_enum_cases(w->f, ty, &all)) return false;
    uint32_t key = decl->id + 1;
    if (!w->case_cap || !w->case_numbers[number_slot(w, key)].key) add_numbers(w, &all);
    uint32_t at = number_slot(w, key);
    *out = w->case_numbers[at].value;
    return w->case_numbers[at].key ? true : refuse(w, ONE_WHY_BUG, "a case pattern for a value of another enum");
}

/* ---- Patterns as the pattern compiler wants them ---- */

/* It asks only how many ways a test has. */
static bool describe(void *user, PmType type, PmTypeInfo *out) {
    Sw *w = user;
    const Ty *ty = type;
    const Dcl *decl = ty_decl(ty);
    DclList all;
    if (dcl_is_known(w->f->cx, decl, DCL_K_BOOL)) {
        out->shape = PM_SHAPE_BOOL;
        return true;
    }
    if (!lw_enum_cases(w->f, ty, &all)) return false;
    out->shape = PM_SHAPE_ENUM;
    out->case_count = all.count;
    out->open = lw_enum_is_open(w->f, decl);
    return true;
}

typedef struct Binds { ONE_VEC(PmBind) items; } Binds;

static PmPat *convert(Sw *w, const TtPat *pat, const PmPlace *place, Binds *binds);

static bool convert_subs(Sw *w, const TtPat *pat, PmPat *out, Binds *binds) {
    PmPat **subs = ONE_NEW_N(w->f->cx->arena, PmPat *, pat->sub_count + 1);
    for (uint32_t i = 0; i < pat->sub_count; i++) {
        const TtPat *sub = pat->subs[i];
        const PmPlace *at = pat->kind == TT_P_TUPLE ? pm_place_elem(&w->job, out->place, i, sub->ty)
                          : pat->kind == TT_P_IS    ? pm_place_cast(&w->job, out->place, out->test_id, sub->ty)
                          : pm_place_payload(&w->job, out->place, out->case_index, i, sub->ty);
        subs[i] = at ? convert(w, sub, at, binds) : NULL;
        if (!subs[i]) return false;
    }
    out->subs = subs;
    out->sub_count = pat->sub_count;
    return true;
}

static bool convert_case(Sw *w, const TtPat *pat, PmPat *out, Binds *binds) {
    const Dcl *decl = pat->kind == TT_P_SOME ? lw_optional_case(w->f, true) : pat->decl;
    const DclParam *values;
    uint32_t count;
    out->kind = PM_PAT_CASE;
    if (!case_number(w, pat->ty, decl, &out->case_index)) return false;
    if (!dcl_params(w->f->cx, decl, &values, &count)) return refuse(w, ONE_WHY_UNKNOWN, "the values of a case are not known");
    if (pat->sub_count == 1 && count > 1) {                  /* one variable for all values */
        const TtPat *sub = pat->subs[0];
        if (sub->kind == TT_P_ANY) return true;
        if (sub->kind != TT_P_VAR) return refuse(w, ONE_WHY_UNSUPPORTED, "one pattern for several values of a case");
        const PmPlace *all = pm_place_payload(&w->job, out->place, out->case_index, PM_ALL_PAYLOAD, sub->ty);
        return all && convert(w, sub, all, binds);
    }
    if (pat->sub_count && pat->sub_count != count) return refuse(w, ONE_WHY_BUG, "a wrong number of values in a case pattern");
    return convert_subs(w, pat, out, binds);
}

static void new_test(Sw *w, const TtPat *pat, PmPat *out, PmPatKind kind) {
    out->kind = kind;
    out->expr = pat;
    out->test_id = w->job.next_test++;
    *ONE_PUSH(w->f->cx->arena, &w->casts) = (Cast){.is = pat};
}

static PmPat *convert(Sw *w, const TtPat *pat, const PmPlace *place, Binds *binds) {
    PmPat *out = ONE_NEW(w->f->cx->arena, PmPat);
    *out = (PmPat){.kind = PM_PAT_ANY, .place = place, .type = pat->ty};
    switch (pat->kind) {
    case TT_P_ANY: return out;
    case TT_P_VAR:
        *ONE_PUSH(w->f->cx->arena, &binds->items) = (PmBind){.place = place, .type = pat->ty, .var = pat};
        return out;
    case TT_P_TUPLE:
        out->kind = PM_PAT_TUPLE;
        return convert_subs(w, pat, out, binds) ? out : NULL;
    case TT_P_CASE: case TT_P_SOME: return convert_case(w, pat, out, binds) ? out : NULL;
    case TT_P_BOOL:
        out->kind = PM_PAT_BOOL;
        out->case_index = pat->value;
        return out;
    case TT_P_IS:
        new_test(w, pat, out, PM_PAT_IS);
        w->casts.items[out->test_id].used = pat->sub_count && pat->subs[0]->kind != TT_P_ANY;
        return convert_subs(w, pat, out, binds) ? out : NULL;
    case TT_P_EXPR: new_test(w, pat, out, PM_PAT_EXPR); return out;
    }
    refuse(w, ONE_WHY_BUG, "a pattern without a kind");
    return NULL;
}

typedef struct FindBind { const Binds *binds; bool hit; } FindBind;

static bool check_bind_ref(void *ctx, const TtExpr *e) {
    FindBind *fb = ctx;
    if (fb->hit) return false;
    if (e->kind == TT_E_VAR && e->as.ref.decl) {
        for (uint32_t i = 0; i < fb->binds->items.count; i++) {
            const TtPat *v = fb->binds->items.items[i].var;
            if (v && v->decl == e->as.ref.decl) { fb->hit = true; return false; }
        }
    }
    return true;
}

static void defer_self_exprs(Sw *w, PmPat *p, const Binds *binds, LateList *out) {
    if (!p) return;
    if (p->kind == PM_PAT_EXPR && p->expr && binds->items.count) {
        const TtPat *pat = p->expr;
        FindBind fb = {.binds = binds, .hit = false};
        const TtVisit v = {.ctx = &fb, .expr = check_bind_ref};
        tt_walk_expr(&v, pat->match);
        if (fb.hit) {
            *ONE_PUSH(w->f->cx->arena, &out->items) = (LateTest){.pat = pat, .place = p->place};
            p->kind = PM_PAT_ANY;
            p->expr = NULL;
            p->test_id = 0;
            return;
        }
    }
    for (uint32_t i = 0; i < p->sub_count; i++) defer_self_exprs(w, p->subs[i], binds, out);
}

static bool add_clause(Sw *w, uint32_t body, uint32_t pattern, const TtPat *pat, const TtExpr *where) {
    Binds binds = {0};
    PmPat *made;
    if (pat) {
        made = convert(w, pat, w->job.subject, &binds);
    } else {
        made = ONE_NEW(w->f->cx->arena, PmPat);
        *made = (PmPat){.kind = PM_PAT_ANY, .place = w->job.subject, .type = w->of->formal};
    }
    LateList late = {0};
    if (made && binds.items.count) defer_self_exprs(w, made, &binds, &late);
    if (late.items.count && !where) where = &late_mark;
    PmClause *c = made ? pm_add_clause(&w->job) : NULL;
    if (!c) return false;
    *ONE_PUSH(w->f->cx->arena, &w->late) = late;
    *c = (PmClause){.pat = made, .where = where, .binds = binds.items.items, .bind_count = binds.items.count, .body = body,
                    .pattern = pattern, .is_default = !pat};
    if (!pattern) {
        for (uint32_t i = 0; i < c->bind_count; i++) *ONE_PUSH(w->f->cx->arena, &w->bodies[body].vars) = c->binds[i].var;
    }
    return true;
}

static bool add_clauses(Sw *w) {
    for (uint32_t i = 0; i < w->of->clause_count; i++) {
        const TtClause *c = &w->of->clauses[i];
        for (uint32_t p = 0; p < c->pat_count; p++) {
            if (!add_clause(w, i, p, c->pats[p], c->wheres ? c->wheres[p] : NULL)) return false;
        }
        if (!c->pat_count && !add_clause(w, i, 0, NULL, NULL)) return false;
        w->bodies[i].shared |= c->pat_count > 1;
    }
    return true;
}

/* ---- When the value ends ---- */

/* The stock compiler tries the clauses in runs: neighbours that test the same part. If other clauses follow a run, they may
 * still need the value, so the run only borrows it, and the borrow lasts until its statements have run. The last run takes
 * the value apart, and what no variable has taken ends at once. What is in a box is always borrowed.
 *
 * A tuple that is taken apart before anything is tested falls into pieces, and each of them ends by itself: a borrowed run
 * keeps only those that it tests. */
typedef struct Row {
    uint32_t body, column_count;
    const TtPat **columns;       /* NULL: anything */
    struct Row *next;            /* with the same case */
} Row;

/* What the columns are. */
typedef struct Table {
    Piece **pieces;              /* by column: the piece that it is or lies in */
    bool untested;               /* the columns are pieces themselves, still owned */
    Row ***by_case;
} Table;

static void find_late_in(Sw *w, Row **rows, uint32_t count, const Table *t);

static bool names_a_case(const TtPat *pat) { return pat->kind == TT_P_CASE || pat->kind == TT_P_SOME; }

/* `.some`, `x?` and `nil` are cases of one enum, however they are written. */
static bool in_one_run(const TtPat *a, const TtPat *b) {
    if (!b || a->kind == TT_P_EXPR) return false;
    if (names_a_case(a) && names_a_case(b)) return true;
    if (a->kind != b->kind) return false;
    return a->kind != TT_P_IS || a->cast == b->cast;
}

static uint32_t run_length(Row *const *rows, uint32_t count, uint32_t column) {
    const TtPat *first = rows[0]->columns[column];
    uint32_t n = 1;
    if (!first) return 0;
    while (n < count && in_one_run(first, rows[n]->columns[column])) n++;
    return n;
}

static const TtPat *test_in(const TtPat *pat) { return pat->kind == TT_P_ANY || pat->kind == TT_P_VAR ? NULL : pat; }

/* The row behind the test of one column: the parts found there take its place. */
static Row *open_row(Sw *w, const Row *row, uint32_t column) {
    Arena *arena = w->f->cx->arena;
    const TtPat *pat = row->columns[column];
    Row *r = ONE_NEW(arena, Row);
    *r = (Row){.body = row->body, .columns = ONE_NEW_N(arena, const TtPat *, row->column_count + pat->sub_count + 1)};
    for (uint32_t i = 0; i < row->column_count; i++) if (i != column) r->columns[r->column_count++] = row->columns[i];
    if (pat->sub_count > 1 && pat->kind != TT_P_TUPLE) {     /* the values of a case are a tuple of their own */
        TtPat *all = ONE_NEW(arena, TtPat);
        *all = *pat;
        all->kind = TT_P_TUPLE;
        r->columns[r->column_count++] = all;
        return r;
    }
    for (uint32_t i = 0; i < pat->sub_count; i++) r->columns[r->column_count++] = test_in(pat->subs[i]);
    return r;
}

/* The columns behind the test of one of them, as `open_row` arranges them. */
static Table open_table(Sw *w, const Table *t, const Row *row, uint32_t column, uint32_t columns) {
    Piece *opened = t->pieces[column];
    const TtPat *pat = row->columns[column];
    Table inner = {ONE_NEW_N(w->f->cx->arena, Piece *, columns + 1), t->untested && pat->kind == TT_P_TUPLE, t->by_case};
    uint32_t at = 0;
    for (uint32_t i = 0; i < row->column_count; i++) if (i != column) inner.pieces[at++] = t->pieces[i];
    if (inner.untested) {
        opened->count = pat->sub_count;
        opened->of = ONE_NEW_N(w->f->cx->arena, Piece, pat->sub_count + 1);
        for (uint32_t i = 0; i < pat->sub_count; i++) opened->of[i].late = ONE_NEW_N(w->f->cx->arena, bool, w->of->clause_count + 1);
    }
    for (uint32_t i = 0; at < columns; i++) inner.pieces[at++] = inner.untested ? &opened->of[i] : opened;
    return inner;
}

/* Rows with the same case, in their order. A value without parts still has to have as many columns as its neighbours. */
static void run_same(Sw *w, Row *first, uint32_t column, const Table *t) {
    uint32_t count = 0, most = 0;
    for (Row *r = first; r; r = r->next) count++;
    Row **rows = ONE_NEW_N(w->f->cx->arena, Row *, count + 1);
    count = 0;
    for (Row *r = first; r; r = r->next) {
        rows[count] = open_row(w, r, column);
        if (rows[count]->column_count > most) most = rows[count]->column_count;
        count++;
    }
    for (uint32_t i = 0; i < count; i++) {
        if (rows[i]->column_count == most) continue;
        const TtPat **wider = ONE_NEW_N(w->f->cx->arena, const TtPat *, most + 1);
        memcpy(wider, rows[i]->columns, rows[i]->column_count * sizeof *wider);
        rows[i]->columns = wider;
        rows[i]->column_count = most;
    }
    const Table inner = open_table(w, t, first, column, most);
    find_late_in(w, rows, count, &inner);
}

static bool in_box(Sw *w, const Dcl *decl, const Ty *ty) {
    LwCase c;
    return decl && lw_case(w->f, lw_type(w->f, ty), decl, &c) && c.boxed;
}

static void keep(Sw *w, const Table *t, const Row *row, uint32_t column) {
    w->bodies[row->body].late = t->pieces[column]->late[row->body] = true;
}

/* Several cases of one enum. `by_case` has room for each case that a pattern names, and is empty between two calls. */
static void take_apart(Sw *w, Row **rows, uint32_t count, uint32_t column, const Table *t) {
    Row ***by_case = t->by_case;
    Row **firsts = ONE_NEW_N(w->f->cx->arena, Row *, count + 1);
    uint32_t *slots = ONE_NEW_N(w->f->cx->arena, uint32_t, count + 1), found = 0;
    for (uint32_t i = 0; i < count; i++) {
        const TtPat *pat = rows[i]->columns[column];
        const Dcl *decl = pat->kind == TT_P_SOME ? lw_optional_case(w->f, true) : pat->kind == TT_P_CASE ? pat->decl : NULL;
        if (in_box(w, decl, pat->ty)) keep(w, t, rows[i], column);
        uint32_t slot = decl ? number_slot(w, decl->id + 1) : pat->kind == TT_P_BOOL && pat->value ? w->case_cap + 1 : w->case_cap;
        rows[i]->next = NULL;
        if (!by_case[slot]) { firsts[found] = rows[i]; slots[found++] = slot; }
        else *by_case[slot] = rows[i];
        by_case[slot] = &rows[i]->next;
    }
    for (uint32_t i = 0; i < found; i++) by_case[slots[i]] = NULL;
    for (uint32_t i = 0; i < found; i++) run_same(w, firsts[i], column, t);
}

/* A comparison is a call that gets the value for a moment. */
static bool borrows(const Row *row, uint32_t column) { return row->columns[column] && row->columns[column]->kind != TT_P_EXPR; }

/* A run that only borrows the value: each of its clauses keeps what one of them looks at. */
static void keep_tested(Sw *w, Row *const *rows, uint32_t count, const Table *t) {
    for (uint32_t c = 0; c < rows[0]->column_count; c++) {
        bool any = false;
        for (uint32_t i = 0; i < count; i++) any |= borrows(rows[i], c);
        for (uint32_t i = 0; any && i < count; i++) keep(w, t, rows[i], c);
    }
}

static void find_late_in(Sw *w, Row **rows, uint32_t count, const Table *t) {
    Table behind = *t;
    for (uint32_t first = 0, length; first < count; first += length) {
        uint32_t best = 0;
        length = 0;
        for (uint32_t i = 0; i < rows[first]->column_count; i++) {
            uint32_t n = run_length(rows + first, count - first, i);
            if (n > length) { length = n; best = i; }
        }
        if (!length) { length = 1; behind.untested = false; continue; }
        if (first + length == count) { take_apart(w, rows + first, length, best, &behind); return; }
        keep_tested(w, rows + first, length, t);
        behind.untested = false;
    }
}

static void find_late(Sw *w) {
    Arena *arena = w->f->cx->arena;
    Row **rows = ONE_NEW_N(arena, Row *, w->job.clause_count + 1);
    uint32_t count = 0;
    for (uint32_t i = 0; i < w->of->clause_count; i++) {
        const TtClause *c = &w->of->clauses[i];
        for (uint32_t p = 0; p < (c->pat_count ? c->pat_count : 1); p++) {
            Row *r = rows[count++] = ONE_NEW(arena, Row);
            *r = (Row){.body = i, .column_count = 1, .columns = ONE_NEW_N(arena, const TtPat *, 1)};
            if (c->pat_count) r->columns[0] = test_in(c->pats[p]);
        }
    }
    Piece *whole = &w->whole;
    const bool written_out = w->of->subject && w->of->subject->kind == TT_E_TUPLE;      /* its elements never share memory */
    const Table t = {&whole, w->copyable && (written_out || !w->in_memory), ONE_NEW_N(arena, Row **, w->case_cap + 2)};
    whole->late = ONE_NEW_N(arena, bool, w->of->clause_count + 1);
    find_late_in(w, rows, count, &t);
    if (whole->of) w->in_memory = false;
}

/* ---- Which clauses are entered from several places ---- */

/* A fallthrough belongs to the innermost switch, so those inside are not looked at. */
static bool falls(TtStmt *const *items, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        const TtStmt *s = items[i];
        if (s->kind == TT_S_FALLTHROUGH) return true;
        if ((s->kind == TT_S_IF || s->kind == TT_S_GUARD) &&
            (falls(s->as.if_.then_items, s->as.if_.then_count) || falls(s->as.if_.else_items, s->as.if_.else_count))) return true;
        if ((s->kind == TT_S_WHILE || s->kind == TT_S_REPEAT) && falls(s->as.loop.items, s->as.loop.count)) return true;
        if (s->kind == TT_S_FOR_IN && falls(s->as.for_in.items, s->as.for_in.count)) return true;
        if (s->kind == TT_S_BLOCK && falls(s->as.block.items, s->as.block.count)) return true;
        if (s->kind != TT_S_DO) continue;
        if (falls(s->as.do_.items, s->as.do_.count)) return true;
        for (uint32_t c = 0; c < s->as.do_.catch_count; c++) {
            if (falls(s->as.do_.catches[c].body, s->as.do_.catches[c].body_count)) return true;
        }
    }
    return false;
}

static void find_shared(Sw *w) {
    for (uint32_t i = 0; i + 1 < w->of->clause_count; i++) {
        if (falls(w->of->clauses[i].body, w->of->clauses[i].body_count)) w->bodies[i + 1].shared = true;
    }
}

/* ---- The graph: an order in which every node comes behind those that lead to it, and what is needed where ---- */

static void order_nodes(Sw *w, PmNode *n, PmNode **order, uint32_t *count) {
    struct { PmNode *n; uint32_t next; } *stack = one_alloc(w->f->cx->arena, (w->job.node_count + 1) * sizeof *stack);
    bool *seen = ONE_NEW_N(w->f->cx->arena, bool, w->job.node_count + 1);
    uint32_t depth = 0;
    stack[depth++].n = n;
    seen[n->id] = true;
    while (depth) {
        PmNode *top = stack[depth - 1].n, *next = NULL;
        uint32_t i = stack[depth - 1].next++, ways = top->kind == PM_NODE_CASES ? top->edge_count : 2;
        if (i >= ways) { order[(*count)++] = top; depth--; continue; }
        next = top->kind == PM_NODE_CASES ? top->edges[i] : i ? top->no : top->yes;
        if (!next || seen[next->id]) continue;
        seen[next->id] = true;
        stack[depth].next = 0;
        stack[depth++].n = next;
    }
}

static uint64_t *live_at(const Sw *w, const PmNode *n) { return &w->live[(size_t)n->id * w->words]; }

static void need_place(uint64_t *set, const PmPlace *p) {
    for (; p; p = p->base) if (p->kind == PM_PLACE_CAST) set[p->test_id / 64] |= 1ull << (p->test_id % 64);
}

static void need_behind(Sw *w, uint64_t *set, const PmNode *next) {
    if (!next) return;
    for (uint32_t i = 0; i < w->words; i++) set[i] |= live_at(w, next)[i];
}

static void find_live(Sw *w, const PmNode *n) {
    uint64_t *set = live_at(w, n);
    if (n->kind == PM_NODE_CASES) for (uint32_t i = 0; i < n->edge_count; i++) need_behind(w, set, n->edges[i]);
    need_behind(w, set, n->yes);
    if (n->kind == PM_NODE_IS) set[n->test->test_id / 64] &= ~(1ull << (n->test->test_id % 64));
    need_behind(w, set, n->no);
    need_place(set, n->place);
    if (n->kind != PM_NODE_WHERE && n->kind != PM_NODE_BODY) return;
    for (uint32_t i = 0; i < n->clause->bind_count; i++) need_place(set, n->clause->binds[i].place);
}

/* Several `where` tests that lead to one clause: with a graph that is shared, or one too large to stay exact. */
static void share_after_where(Sw *w, PmNode *const *order, uint32_t count) {
    uint32_t *tests = ONE_NEW_N(w->f->cx->arena, uint32_t, w->of->clause_count + 1);
    for (uint32_t i = 0; i < count; i++) {
        if (order[i]->kind == PM_NODE_WHERE && ++tests[order[i]->clause->body] > 1) w->bodies[order[i]->clause->body].shared = true;
    }
}

/* No value has this type: an enum without cases, or a tuple with one inside. */
static bool is_empty(Sw *w, const Ty *ty) {
    const Dcl *decl = ty_decl(ty);
    DclList all;
    if (decl && decl->kind == DCL_ENUM) return dcl_cases(w->f->cx, decl, &all) && !all.count;
    for (uint32_t i = 0; ty_is(ty, TY_TUPLE) && i < ty->as.tuple.count; i++) {
        if (is_empty(w, ty->as.tuple.elems[i].type)) return true;
    }
    return false;
}

/* A switch may leave such a case out. */
static bool never_comes(Sw *w, const Ty *ty, const Dcl *decl) {
    const DclParam *values;
    uint32_t count;
    if (decl->flags & DCL_F_UNAVAILABLE) return true;
    if (!dcl_params(w->f->cx, decl, &values, &count) || !count) return false;
    return is_empty(w, ty_of_member(w->f->cx, ty, decl, w->f->sig));
}

__attribute__((weak)) bool tt_bridges_to(OneCx *cx, const Ty *from, const Ty *to, const GenSig *in) {
    (void)cx; (void)from; (void)to; (void)in;
    return false;
}

/* Whether a runtime cast from `from` to `to` is statically guaranteed to succeed. */
static bool always_casts(Sw *w, const Ty *from, const Ty *to) {
    if (!from || !to) return false;
    if (from == to) return true;
    OneCx *cx = w->f->cx;
    const GenSig *sig = w->f->sig;
    if (tt_bridges_to(cx, from, to, sig)) return true;
    if (ty_is(to, TY_EXIST)) {
        if (to->as.exist.inverses || to->as.exist.req_count) return false;
        if (to->as.exist.any_object && !ty_is_class(cx, from, sig) && !ty_is_object_existential(from)) return false;
        if (to->as.exist.superclass && !always_casts(w, from, to->as.exist.superclass)) return false;
        for (uint32_t i = 0; i < to->as.exist.proto_count; i++) {
            const Conf *conf = NULL;
            if (ty_conforms(cx, from, to->as.exist.protos[i], sig, &conf) != TY_YES) return false;
        }
        return true;
    }
    if (ty_is_class(cx, from, sig) && ty_is(to, TY_NOMINAL)) {
        for (const Ty *s = ty_superclass(cx, from, sig); s && ty_known(s); s = ty_superclass(cx, s, sig)) {
            if (s == to) return true;
        }
    }
    return false;
}

/* The type checker has refused a switch that leaves out a value. If one comes here all the same, it must not become a
 * trap. Only a case that nobody knew when this was compiled may lead to no clause. */
static bool covers_all(Sw *w, PmNode *const *order, uint32_t count) {
    if (is_empty(w, w->job.subject_type)) return true;
    bool *known = ONE_NEW_N(w->f->cx->arena, bool, w->job.node_count + 1);
    known[w->job.root->id] = true;
    for (uint32_t i = count; i-- > 0;) {                     /* each comes behind those that lead to it */
        const PmNode *n = order[i];
        if (!known[n->id]) continue;
        if (n->kind == PM_NODE_FAIL) return refuse(w, ONE_WHY_SOURCE, "a switch does not handle every value");
        if (n->kind == PM_NODE_IS && n->test && n->test->expr) {
            const TtPat *is = n->test->expr;
            if (always_casts(w, is->ty, is->cast)) {
                if (n->yes) known[n->yes->id] = true;
                continue;
            }
        }
        if (n->yes) known[n->yes->id] = true;
        if (n->no) known[n->no->id] = true;
        if (n->kind != PM_NODE_CASES) continue;
        const Ty *ty = n->place->type;
        const bool is_bool = dcl_is_known(w->f->cx, ty_decl(ty), DCL_K_BOOL);
        DclList all = {.count = 2};
        if (!is_bool && !lw_enum_cases(w->f, ty, &all)) return false;
        for (uint32_t c = 0; c < all.count; c++) {
            if (n->edges[c] && (is_bool || !never_comes(w, ty, all.items[c]))) known[n->edges[c]->id] = true;
        }
    }
    return true;
}

static bool study_graph(Sw *w) {
    Arena *arena = w->f->cx->arena;
    PmNode **order = ONE_NEW_N(arena, PmNode *, w->job.node_count + 1);
    uint32_t count = 0;
    order_nodes(w, w->job.root, order, &count);
    share_after_where(w, order, count);
    if (!w->of->error && !w->job.forgets && !covers_all(w, order, count)) return false;
    bool any = false;
    for (uint32_t i = 0; i < w->casts.count; i++) any |= w->casts.items[i].used;
    w->words = any ? (w->casts.count + 63) / 64 : 0;
    w->live = ONE_NEW_N(arena, uint64_t, w->job.node_count * w->words + 1);
    if (any) for (uint32_t i = 0; i < count; i++) find_live(w, order[i]);
    w->blocks = ONE_NEW_N(arena, IrBlock *, w->job.node_count + 1);
    w->votes = ONE_NEW_N(arena, uint32_t, w->job.node_count + 1);
    w->places = ONE_NEW_N(arena, Known, w->job.next_place + 1);
    w->payloads = ONE_NEW_N(arena, Known, w->job.next_place + 1);
    return true;
}

/* From a clause that takes everything and names nothing on, if those behind it are like that too, nobody needs the value.
 * It ends on the way there, before a `where` is asked. */
static void find_idle(Sw *w) {
    const size_t count = w->job.clause_count;
    w->idle = ONE_NEW_N(w->f->cx->arena, bool, count + 1);
    if (w->in_memory || w->of->error) return;                  /* the stock compiler keeps a value in memory longer */
    for (size_t i = count; i-- > 0;) {
        const PmClause *c = &w->job.clauses[i];
        w->idle[i] = c->pat->kind == PM_PAT_ANY && !c->bind_count && (!c->where || w->idle[i + 1]);
    }
}

static bool is_idle(const Sw *w, const PmNode *n) {
    return n && n->clause && w->held.count && w->idle[n->clause - w->job.clauses];
}

/* ---- Ways from node to node ---- */

static bool is_live(const Sw *w, const PmNode *n, uint32_t cast) {
    return w->words && live_at(w, n)[cast / 64] >> (cast % 64) & 1;
}

/* The first cast from `at` on whose result `n` or a node behind it looks at. The number of casts: there is none. */
static uint32_t next_live(const Sw *w, const PmNode *n, uint32_t at) {
    while (w->words && at < w->casts.count) {
        uint64_t rest = live_at(w, n)[at / 64] >> (at % 64);
        if (rest & 1) return at;
        at = rest ? at + 1 : (at / 64 + 1) * 64;
    }
    return w->casts.count;
}

static IrBlock *block_of(Sw *w, PmNode *n) {
    if (!w->blocks[n->id]) {
        w->blocks[n->id] = irb_block(&w->f->b);
        *ONE_PUSH(w->f->cx->arena, &w->todo) = n;
    }
    return w->blocks[n->id];
}

static void end_now(LwFn *f, const Early *e) {
    lw_cleanup_off(f, e->cleanup);
    if (e->how == END_BORROW) irb_end_borrow(&f->b, e->v);
    else if (e->how == DESTROY) irb_destroy(&f->b, e->v);
    else irb_destroy_addr(&f->b, e->v);
}

static void switch_held(Sw *w, bool on) {
    for (uint32_t i = 0; i < w->held.count; i++) {
        if (on) lw_cleanup_on(w->f, w->held.items[i].cleanup);
        else lw_cleanup_off(w->f, w->held.items[i].cleanup);
    }
}

/* The piece held at `i`, its loan first. Gives the place of the next one. */
static uint32_t end_piece(Sw *w, uint32_t i) {
    const Early *e = &w->held.items[i], *loan = e + 1;
    const bool lent = i + 1 < w->held.count && loan->how == END_BORROW;
    if (lent) end_now(w->f, loan);
    end_now(w->f, e);
    return i + 1 + lent;
}

/* The value itself. Its cleanups stay off: whoever goes on with a way on which it is still there turns them on. */
static void end_held(Sw *w) {
    for (uint32_t i = 0; i < w->held.count;) i = end_piece(w, i);
}

/* On the way to `next` the result of a cast ends that nobody looks at any more. */
static bool leave_cast(Sw *w, const PmNode *next, uint32_t id) {
    const Cast *c = &w->casts.items[id];
    if (is_live(w, next, id)) {
        return !c->moved || refuse(w, ONE_WHY_BUG, "the result of a cast is needed after a variable has taken it");
    }
    if (!c->moved && !lw_class(w->f, c->memory->ty).trivial) irb_destroy_addr(&w->f->b, c->memory);
    return true;
}

/* `made`: the cast that has just worked, or NOWHERE. */
static bool go_to(Sw *w, PmNode *next, uint32_t made) {
    LwFn *f = w->f;
    if (!next) { if (irb_reachable(&f->b)) irb_unreachable(&f->b); return true; }
    IrBlock *to = block_of(w, next);
    if (!irb_reachable(&f->b)) return true;
    lw_leave_to(f, w->parts, false);
    for (uint32_t i = 0; (i = next_live(w, w->node, i)) < w->casts.count; i++) {
        if (i != made && !leave_cast(w, next, i)) return false;
    }
    if (made != NOWHERE && !leave_cast(w, next, made)) return false;
    if (is_idle(w, next) && !is_idle(w, w->node)) { end_held(w); switch_held(w, true); }
    irb_br(&f->b, to, NULL, 0);
    return true;
}

/* Nothing is to be done on the way there. */
static bool is_free(const Sw *w, const PmNode *next) {
    if (!next || lw_scope(w->f) != w->parts || (is_idle(w, next) && !is_idle(w, w->node))) return false;
    for (uint32_t i = 0; i < w->words; i++) if (live_at(w, w->node)[i] & ~live_at(w, next)[i]) return false;
    return true;
}

static bool fork(Sw *w, IrValue *bit, PmNode *yes, PmNode *no) {
    LwFn *f = w->f;
    if (!irb_reachable(&f->b)) return true;
    PmNode *const to[2] = {yes, no};
    IrBlock *blocks[2];
    for (uint32_t i = 0; i < 2; i++) blocks[i] = is_free(w, to[i]) ? block_of(w, to[i]) : irb_block(&f->b);
    irb_cond_br(&f->b, bit, blocks[0], blocks[1]);
    for (uint32_t i = 0; i < 2; i++) {
        if (to[i] && blocks[i] == w->blocks[to[i]->id]) continue;
        irb_at(&f->b, blocks[i]);
        if (!go_to(w, to[i], NOWHERE)) return false;
    }
    return true;
}

/* ---- Finding a part of the value ---- */

static void end_early(Sw *w, int how, IrValue *v, LwCleanup cleanup) {
    if (cleanup.index) *ONE_PUSH(w->f->cx->arena, &w->early) = (Early){how, v, cleanup, NULL};
}

static bool only_in_memory(Sw *w, const Ty *ty) { return lw_class(w->f, ty).address_only; }

/* What may be an object is looked at as one. */
static IrValue *look(Sw *w, IrValue *v) {
    if (!v->is_addr || only_in_memory(w, v->ty)) return v;
    IrValue *loan = irb_load_borrow(&w->f->b, v);
    end_early(w, END_BORROW, loan, lw_push_end_borrow(w->f, loan));
    return loan;
}

static IrValue *member(LwFn *f, IrOp op, IrValue *v, const Dcl *decl) {
    return irb_inst(&f->b, op, &v, 1, &(IrAttrs){.decl = decl}, NULL, 0)->results[0];
}

static IrValue *payload_of(Sw *w, IrValue *v, const LwCase *c) {
    LwFn *f = w->f;
    if (!v->is_addr) return member(f, IR_UNCHECKED_ENUM_DATA_OP, v, c->decl);
    if (lw_payload_in_place(f, v->ty)) return member(f, IR_ENUM_DATA_ADDR_OP, v, c->decl);
    if (!lw_class(f, v->ty).copyable) {
        lw_refuse(f, ONE_WHY_TODO, ONE_CAP_OWNERSHIP, w->of->loc, "a payload that only the runtime finds, in a value that has no copy");
        return NULL;
    }
    IrValue *copy = lw_temp(f, v->ty);
    irb_copy_addr(&f->b, v, copy, IR_F_INIT);
    IrValue *payload = member(f, IR_TAKE_ENUM_DATA_ADDR_OP, copy, c->decl);
    end_early(w, DESTROY_ADDR, payload, lw_push_destroy_addr(f, payload));
    return payload;
}

/* The piece at a place, NULL: it is somewhere inside of one. */
static const Piece *piece_at(const Sw *w, const PmPlace *p) {
    if (p->kind == PM_PLACE_SUBJECT) return &w->whole;
    const Piece *around = p->kind == PM_PLACE_ELEM ? piece_at(w, p->base) : NULL;
    return around && around->of && p->index < around->count ? &around->of[p->index] : NULL;
}

static IrValue *find(Sw *w, const PmPlace *p);

/* Several values of one case share the way to them. */
static IrValue *find_payload(Sw *w, const PmPlace *p) {
    LwFn *f = w->f;
    DclList all;
    LwCase c;
    IrValue *v = find(w, p->base);
    if (!v || !lw_enum_cases(f, v->ty, &all) || !lw_case(f, v->ty, all.items[p->case_index], &c)) return NULL;
    Known *known = &w->payloads[p->base->id];
    if (known->node != w->node->id + 1) {
        *known = (Known){w->node->id + 1, payload_of(w, v, &c)};
        if (!known->v) return NULL;
        if (c.boxed) known->v = irb_project_box(&f->b, look(w, known->v), c.values_type);
    }
    LwVal part = lw_plain(known->v);
    if (p->index != PM_ALL_PAYLOAD && c.value_count > 1) part.v = irb_elem(&f->b, part.v, p->index);
    part.v = look(w, part.v);
    return lw_exact_part(f, part, p->type, &c, p->index, &part) ? part.v : NULL;
}

/* Never deeper than a pattern is nested. */
static IrValue *find(Sw *w, const PmPlace *p) {
    Known *known = &w->places[p->id];
    if (known->node == w->node->id + 1) return known->v;
    IrValue *v = NULL;
    const Piece *piece = piece_at(w, p);
    if (piece && piece->of) refuse(w, ONE_WHY_BUG, "a tuple that has been taken apart is needed as a whole");
    if (piece) v = piece == &w->whole ? piece->v : look(w, piece->v);
    switch (piece ? PM_PLACE_SUBJECT : p->kind) {
    case PM_PLACE_SUBJECT: break;
    case PM_PLACE_CAST: v = look(w, w->casts.items[p->test_id].memory); break;
    case PM_PLACE_PAYLOAD: v = find_payload(w, p); break;
    case PM_PLACE_ELEM: v = find(w, p->base); if (v) v = look(w, irb_elem(&w->f->b, v, p->index)); break;
    }
    if (v) *known = (Known){w->node->id + 1, v};
    return v;
}

/* ---- Tests ---- */

/* The way that most cases take. */
static PmNode *most_common(Sw *w, const PmNode *n, uint32_t count, uint32_t *votes) {
    PmNode *best = NULL;
    *votes = 0;
    for (uint32_t i = 0; i < count; i++) {
        PmNode *to = n->edges[i];
        if (to && ++w->votes[to->id] > *votes) { best = to; *votes = w->votes[to->id]; }
    }
    for (uint32_t i = 0; i < count; i++) if (n->edges[i]) w->votes[n->edges[i]->id] = 0;
    return best;
}

typedef struct Arms {
    IrCase *cases;
    IrBlock **blocks;
    PmNode **to;
    bool *direct;                /* the block is that of the node */
    uint32_t count;
} Arms;

static void add_arm(Sw *w, Arms *arms, IrOwn own, const Dcl *decl, const Ty *takes, PmNode *to) {
    LwFn *f = w->f;
    uint32_t i = arms->count++;
    arms->cases[i] = (IrCase){.decl = decl, .is_default = !decl};
    arms->to[i] = to;
    arms->direct[i] = !takes && is_free(w, to);
    arms->blocks[i] = arms->direct[i] ? block_of(w, to) : irb_block(&f->b);
    if (takes) irb_param(&f->b, arms->blocks[i], takes, false, lw_class(f, takes).trivial ? IR_NONE : own);
}

static bool switch_on(Sw *w, IrValue *v) {
    LwFn *f = w->f;
    Arena *arena = f->cx->arena;
    const PmNode *n = w->node;
    DclList all;
    if (!lw_enum_cases(f, v->ty, &all)) return false;
    uint32_t votes, most = all.count + 1;
    PmNode *common = most_common(w, n, all.count, &votes);
    PmNode *rest = n->edge_count > all.count ? n->edges[all.count] : votes > 1 ? common : NULL;
    if (votes == all.count && (!rest || rest == common)) return go_to(w, common, NOWHERE);
    Arms arms = {ONE_NEW_N(arena, IrCase, most), ONE_NEW_N(arena, IrBlock *, most), ONE_NEW_N(arena, PmNode *, most),
                 ONE_NEW_N(arena, bool, most), 0};
    for (uint32_t i = 0; i < all.count; i++) {
        LwCase c;
        if (rest && (n->edges[i] == rest || !n->edges[i])) continue;
        if (!lw_case(f, v->ty, all.items[i], &c)) return false;
        add_arm(w, &arms, v->own, c.decl, v->is_addr ? NULL : c.payload, n->edges[i]);
    }
    if (rest) add_arm(w, &arms, v->own, NULL, v->is_addr ? NULL : v->ty, rest);
    irb_switch_enum(&f->b, v, arms.cases, arms.blocks, arms.count);
    for (uint32_t i = 0; i < arms.count; i++) {
        if (arms.direct[i]) continue;
        irb_at(&f->b, arms.blocks[i]);
        if (!go_to(w, arms.to[i], NOWHERE)) return false;
    }
    return true;
}

static bool test_case(Sw *w) {
    const PmNode *n = w->node;
    IrValue *v = find(w, n->place);
    if (!v) return false;
    if (!dcl_is_known(w->f->cx, ty_decl(v->ty), DCL_K_BOOL)) return switch_on(w, v);
    IrValue *bit = lw_truth(w->f, lw_plain(v));
    return bit && fork(w, bit, n->edges[1], n->edges[0]);
}

static bool test_expr(Sw *w) {
    LwFn *f = w->f;
    const TtPat *pat = w->node->test->expr;
    IrValue *v = find(w, w->node->place);
    if (!v) return false;
    lw_bind_hole(f, pat->hole, lw_plain(v));
    LwScope temporaries = lw_scope(f);
    LwVal result;
    TtExpr match = *pat->match;                              /* nobody wrote the call of `~=` */
    if (w->of->place.line) match.loc = w->of->place;
    if (!lw_expr(f, &match, lw_want(LW_ANY), &result)) return false;
    IrValue *bit = lw_truth(f, result);
    if (!bit) return false;
    lw_end_scope(f, temporaries);
    return fork(w, bit, w->node->yes, w->node->no);
}

static bool test_cast(Sw *w) {
    LwFn *f = w->f;
    const PmNode *n = w->node;
    uint32_t id = n->test->test_id;
    Cast *c = &w->casts.items[id];
    IrValue *v = find(w, n->place), *bit;
    if (!v) return false;
    if (!c->used) return lw_is_of_type(f, v, c->is, &bit) && fork(w, bit, n->yes, n->no);
    LwJump no = lw_jump_here(f);
    const Dcl *some = lw_optional_case(f, true);
    LwVal optional, result;
    if (!some || !lw_try_cast(f, v, c->is, &optional) || !lw_open_case(f, optional, some, &no, &result)) return false;
    if (irb_reachable(&f->b)) lw_put(f, result, c->memory);
    c->moved = false;
    if (!go_to(w, n->yes, id)) return false;
    lw_end_scope(f, no.scope);
    lw_go_on(f, &no);
    return go_to(w, n->no, NOWHERE);
}

/* ---- A clause has been chosen ---- */

/* Ends all of the value that no variable has taken. The memory stays: it is freed in the order of the stack. */
static void end_value(Sw *w) {
    if (!irb_reachable(&w->f->b)) return;
    for (uint32_t i = w->early.count; i > 0; i--) end_now(w->f, &w->early.items[i - 1]);
    for (uint32_t i = 0; (i = next_live(w, w->node, i)) < w->casts.count; i++) {
        const Cast *c = &w->casts.items[i];
        if (!c->taken && c->cleanup.index) end_now(w->f, &(Early){DESTROY_ADDR, c->memory, c->cleanup, NULL});
    }
    if (!is_idle(w, w->node)) end_held(w);
}

static bool part_for(Sw *w, const PmBind *b, LwVal *out) {
    if (b->place->kind == PM_PLACE_SUBJECT) { *out = lw_plain(w->whole.v); return true; }
    if (b->place->kind == PM_PLACE_CAST) {
        Cast *c = &w->casts.items[b->place->test_id];
        const TtPat *var = b->var;
        c->taken = true;
        c->moved = !((var->decl->flags & DCL_F_LET) && only_in_memory(w, c->memory->ty));
        *out = (LwVal){c->memory, c->cleanup};
        return true;
    }
    *out = lw_plain(find(w, b->place));
    return out->v != NULL;
}

static bool declare(Sw *w, const PmClause *clause) {
    for (uint32_t i = 0; i < clause->bind_count; i++) {
        LwVal v;
        const TtPat *var = clause->binds[i].var;
        if (!part_for(w, &clause->binds[i], &v)) return false;
        if (w->lent && v.v && !lw_class(w->f, v.v->ty).copyable) lw_bind(w->f, var->decl, v);
        else if (!lw_pattern(w->f, var, v)) return false;
    }
    return true;
}

/* In memory a value is ended as a whole, but the objects in it are loaded and then treated like others. */
static bool holds_objects(Sw *w, const TtPat *pat) {
    LwCase c;
    const Dcl *decl = !pat ? NULL : pat->kind == TT_P_SOME ? lw_optional_case(w->f, true) : pat->kind == TT_P_CASE ? pat->decl : NULL;
    return decl && lw_case(w->f, w->whole.v->ty, decl, &c) && c.payload && !only_in_memory(w, c.payload);
}

static const TtPat *pattern_of(const Sw *w, const PmClause *clause) {
    const TtClause *c = &w->of->clauses[clause->body];
    return clause->pattern < c->pat_count ? c->pats[clause->pattern] : NULL;
}

static bool ends_late(Sw *w, const PmClause *clause) {
    const TtPat *pat = pattern_of(w, clause);
    if (w->of->error) return !pat || pat->kind != TT_P_ANY;
    return w->bodies[clause->body].late || (w->in_memory && !holds_objects(w, pat));
}

/* What no variable takes while an owned value is taken apart ends when that is done. */
static bool take(Sw *w, const TtPat *pat, LwVal v, LwRests *rests);

static bool take_parts(Sw *w, const TtPat *pat, LwVal v, const LwCase *c, LwRests *rests) {
    LwFn *f = w->f;
    const uint32_t count = c ? c->value_count : pat->sub_count;
    if (count == 1) return lw_exact_part(f, v, pat->subs[0]->ty, c, 0, &v) && take(w, pat->subs[0], v, rests);
    const LwVal *parts = lw_split(f, v, count);
    for (uint32_t i = 0; i < count; i++) {
        LwVal part = parts[i];
        const TtPat *sub = pat->sub_count ? pat->subs[i] : NULL;
        if (!sub || sub->kind == TT_P_ANY) { lw_leave(f, part, rests); continue; }
        if ((c && !lw_exact_part(f, part, sub->ty, c, i, &part)) || !take(w, sub, part, rests)) return false;
    }
    return true;
}

/* The tests have been made: the pattern fits. */
static bool take(Sw *w, const TtPat *pat, LwVal v, LwRests *rests) {
    LwFn *f = w->f;
    if (pat->kind == TT_P_VAR) return lw_pattern(f, pat, lw_newest(f, v));
    if (pat->kind == TT_P_TUPLE && pat->sub_count && v.v) return take_parts(w, pat, v, NULL, rests);
    if ((pat->kind == TT_P_CASE || pat->kind == TT_P_SOME) && v.v) {
        LwCase c;
        if (!lw_case(f, v.v->ty, pat->kind == TT_P_SOME ? lw_optional_case(f, true) : pat->decl, &c)) return false;
        if (!c.payload) { lw_drop(f, v); return true; }
        const IrOp part = v.v->is_addr ? IR_TAKE_ENUM_DATA_ADDR_OP : IR_UNCHECKED_ENUM_DATA_OP;
        LwVal payload = {member(f, part, lw_forward(f, v), c.decl), {0}};
        if (payload.v->is_addr || payload.v->own == IR_OWNED) payload = lw_own(f, payload.v);
        const TtPat *only = pat->sub_count == 1 ? pat->subs[0] : NULL;
        if (only && only->kind != TT_P_ANY && c.value_count > 1) {
            return lw_exact_part(f, payload, only->ty, &c, LW_ALL_VALUES, &payload) && take(w, only, payload, rests);
        }
        if (pat->sub_count && !(only && only->kind == TT_P_ANY)) return take_parts(w, pat, payload, &c, rests);
        if (c.value_count > 1) return take_parts(w, &(TtPat){.kind = TT_P_CASE}, payload, &c, rests);
        v = payload;
    }
    lw_leave(f, v, rests);
    return true;
}

static bool has_cast(const TtPat *pat) {
    if (pat->kind == TT_P_IS) return true;
    for (uint32_t i = 0; i < pat->sub_count; i++) if (has_cast(pat->subs[i])) return true;
    return false;
}

/* An object that nobody else needs is taken apart, so that its variables get the parts themselves. */
static bool can_take(const Sw *w, const PmClause *clause) {
    const TtPat *pat = pattern_of(w, clause);
    return pat && !clause->where && (!w->in_memory || !w->copyable) && !is_idle(w, w->node) && w->held.count && !has_cast(pat);
}

/* All clauses have a tuple pattern for what is split. */
static bool take_piece(Sw *w, const TtPat *pat, const Piece *piece, LwRests *rests) {
    if (!piece->of) {
        rests->whole = pat->kind != TT_P_ANY;
        return take(w, pat, piece->owner, rests);
    }
    for (uint32_t i = 0; i < piece->count; i++) if (!take_piece(w, pat->subs[i], &piece->of[i], rests)) return false;
    return true;
}

static bool take_value(Sw *w, const PmClause *clause) {
    LwRests rests = {0};
    for (uint32_t i = w->held.count; i-- > 0;) if (w->held.items[i].how == END_BORROW) end_now(w->f, &w->held.items[i]);
    if (!take_piece(w, pattern_of(w, clause), &w->whole, &rests)) return false;
    lw_end_rests(w->f, &rests);
    return true;
}

/* The value of a variable of a clause: from the variable if it is declared, else from the matched value. */
static bool value_for(Sw *w, const PmClause *clause, uint32_t *next, const Dcl *decl, LwVal *out) {
    if (clause->where) {
        const LwVar *var = lw_var(w->f, decl);
        if (!var) return refuse(w, ONE_WHY_BUG, "a pattern does not bind all variables of its clause");
        *out = lw_plain(var->addr ? var->addr : var->value);
        return true;
    }
    for (uint32_t i = 0; i < clause->bind_count; i++) {      /* the order is mostly the same */
        const PmBind *b = &clause->binds[(*next + i) % clause->bind_count];
        if (((const TtPat *)b->var)->decl != decl) continue;
        *next += i + 1;
        return part_for(w, b, out);
    }
    return refuse(w, ONE_WHY_BUG, "a pattern does not bind all variables of its clause");
}

/* Puts a value where the block of the clause expects it. */
static void hand_over(LwFn *f, const Body *b, uint32_t i, LwVal v, IrValue **args, uint32_t *count) {
    if (b->memory[i]) lw_put(f, v, b->memory[i]);
    else if (v.v && !ty_is_void(v.v->ty)) args[(*count)++] = lw_forward(f, v);
}

static bool enter_shared(Sw *w, const PmClause *clause) {
    LwFn *f = w->f;
    Body *b = &w->bodies[clause->body];
    IrValue **args = ONE_NEW_N(f->cx->arena, IrValue *, b->vars.count + 1);
    uint32_t count = 0, next = 0;
    for (uint32_t i = 0; i < b->vars.count; i++) {
        LwVal v;
        if (!value_for(w, clause, &next, b->vars.items[i]->decl, &v)) return false;
        hand_over(f, b, i, v, args, &count);
    }
    end_value(w);
    lw_go(f, &b->jump, args, count);
    return true;
}

/* The pieces that the clause does not keep. */
static void end_pieces(Sw *w, uint32_t body) {
    if (!w->whole.of || !irb_reachable(&w->f->b)) return;
    for (uint32_t i = 0; i < w->held.count;) i = w->held.items[i].piece->late[body] ? i + 1 : end_piece(w, i);
}

static bool run_clause(Sw *w, uint32_t body) {
    w->now = body;
    const TtClause *c = &w->of->clauses[body];
    if (!lw_block(w->f, c->body, c->body_count, w->of->error ? c->place : one_no_loc())) return false;
    lw_go(w->f, w->end, NULL, 0);
    return true;
}

static bool choose(Sw *w, const PmClause *clause) {
    if (!irb_reachable(&w->f->b)) return true;
    bool ok;
    if (w->bodies[clause->body].shared) {
        ok = enter_shared(w, clause);
    } else {
        bool late = w->lent || (w->copyable && ends_late(w, clause));
        if (!late && can_take(w, clause)) {
            ok = take_value(w, clause);
        } else {
            ok = clause->where || declare(w, clause);
            if (ok && late) end_pieces(w, clause->body);
            else if (ok) end_value(w);
        }
        ok = ok && run_clause(w, clause->body);
    }
    switch_held(w, true);
    return ok;
}

/* The variables of `where` are those of the clause: a change that it makes is seen there. */
static bool test_where(Sw *w) {
    LwFn *f = w->f;
    const PmNode *n = w->node;
    LwJump no = lw_jump_here(f);
    if (!declare(w, n->clause)) return false;
    const uint32_t ci = (uint32_t)(n->clause - w->job.clauses);
    if (ci < w->late.count) {
        for (uint32_t i = 0; i < w->late.items[ci].items.count; i++) {
            const LateTest *lt = &w->late.items[ci].items.items[i];
            IrValue *v = find(w, lt->place);
            if (!v) return false;
            lw_bind_hole(f, lt->pat->hole, lw_plain(v));
            if (!lw_test(f, lt->pat->match, &no)) return false;
        }
    }
    const TtExpr *where = (const TtExpr *)n->clause->where;
    if (where == &late_mark) where = NULL;
    if ((where && !lw_test(f, where, &no)) || !choose(w, n->clause)) return false;
    lw_end_scope(f, no.scope);
    lw_go_on(f, &no);
    return go_to(w, n->no, NOWHERE);
}

/* No clause fits. An error goes on; a switch meets a value that nobody knew when this was compiled. */
static bool nothing_fits(Sw *w) {
    LwFn *f = w->f;
    if (w->of->error && w->of->exhaustive) {                   /* the last test was a cast to NSError, which never fails */
        irb_unreachable(&f->b);
        return true;
    }
    if (w->of->error) {
        if (w->held.count && w->held.items[w->held.count - 1].how == END_BORROW) {
            end_now(f, &w->held.items[w->held.count - 1]);
        }
        lw_throw(f, w->whole.owner, w->of->formal);
        switch_held(w, true);
        return true;
    }
    irb_cond_fail(&f->b, irb_int(&f->b, ty_builtin(f->cx, "Int1"), -1), "a value that no case of a switch matches");
    irb_unreachable(&f->b);
    return true;
}

/* ---- The whole ---- */

/* The parts of a lent value can be reached where they are. In memory that needs an enum that is not changed by looking.
 * The value as a whole gets no second name, and one label has one pattern: the stock compiler does not have these either. */
static bool lends_parts(Sw *w, const PmNode *n) {
    if (n->kind == PM_NODE_IS || (n->clause && w->bodies[n->clause->body].shared)) return false;
    for (uint32_t i = 0; n->clause && i < n->clause->bind_count; i++) if (n->clause->binds[i].place->kind == PM_PLACE_SUBJECT) return false;
    return !w->in_memory || lw_payload_in_place(w->f, w->whole.v->ty);
}

/* What the rest of this file does without a copy when the value cannot have one: tests of the whole value, a clause that
 * takes it apart, and one whose variables are lent what they name. */
static bool needs_no_copy(Sw *w, const PmNode *n) {
    if (w->copyable || n->kind == PM_NODE_FAIL) return true;
    bool ok = n->kind == PM_NODE_CASES && (!w->in_memory || n->place->kind == PM_PLACE_SUBJECT || lends_parts(w, n));
    if (w->lent && !ok) {
        ok = lends_parts(w, n);
    } else if (n->kind == PM_NODE_BODY) {
        ok = !w->bodies[n->clause->body].shared && (!n->clause->bind_count || can_take(w, n->clause));
    }
    return ok || lw_refuse(w->f, ONE_WHY_TODO, ONE_CAP_OWNERSHIP, w->of->loc, "a match that needs a copy of a value that has none");
}

/* The program is at the value while a switch looks at it, and at the clause while a `catch` does. */
static void stand(Sw *w, const PmClause *clause) {
    const SrcLoc place = clause && w->of->error ? w->of->clauses[clause->body].place : w->of->place;
    if (place.line) w->f->b.loc = place;
}

static bool make_node(Sw *w, PmNode *n) {
    LwFn *f = w->f;
    w->node = n;
    if (!needs_no_copy(w, n)) return false;
    w->early.count = 0;
    irb_at(&f->b, w->blocks[n->id]);
    stand(w, n->clause);
    LwScope scope = lw_scope(f);
    for (uint32_t i = 0; (i = next_live(w, n, i)) < w->casts.count; i++) {
        Cast *c = &w->casts.items[i];
        c->taken = c->moved = false;
        c->cleanup = lw_push_destroy_addr(f, c->memory);
    }
    w->parts = lw_scope(f);
    if (is_idle(w, n)) switch_held(w, false);
    bool ok = false;
    switch (n->kind) {
    case PM_NODE_FAIL: ok = nothing_fits(w); break;
    case PM_NODE_BODY: ok = choose(w, n->clause); break;
    case PM_NODE_CASES: ok = test_case(w); break;
    case PM_NODE_EXPR: ok = test_expr(w); break;
    case PM_NODE_IS: ok = test_cast(w); break;
    case PM_NODE_WHERE: ok = test_where(w); break;
    }
    if (ok) lw_end_scope(f, scope);
    switch_held(w, true);
    return ok;
}

static bool make_nodes(Sw *w) {
    if (is_idle(w, w->job.root)) { end_held(w); switch_held(w, true); }
    irb_br(&w->f->b, block_of(w, w->job.root), NULL, 0);
    while (w->todo.count) if (!make_node(w, w->todo.items[--w->todo.count])) return false;
    irb_at(&w->f->b, NULL);
    return true;
}

/* Memory first: the jumps to these blocks must not free it. */
static void prepare_shared(Sw *w) {
    LwFn *f = w->f;
    for (uint32_t i = 0; i < w->of->clause_count; i++) {
        Body *b = &w->bodies[i];
        if (!b->shared) continue;
        b->memory = ONE_NEW_N(f->cx->arena, IrValue *, b->vars.count + 1);
        for (uint32_t n = 0; n < b->vars.count; n++) {
            const Ty *ty = lw_type(f, b->vars.items[n]->ty);
            if (only_in_memory(w, ty)) b->memory[n] = lw_temp(f, ty);
        }
    }
    for (uint32_t i = 0; i < w->of->clause_count; i++) {
        Body *b = &w->bodies[i];
        if (!b->shared) continue;
        b->jump = lw_jump_here(f);
        for (uint32_t n = 0; n < b->vars.count; n++) {
            const Ty *ty = lw_type(f, b->vars.items[n]->ty);
            if (b->memory[n] || ty_is_void(ty)) continue;
            irb_param(&f->b, b->jump.block, ty, false, lw_class(f, ty).trivial ? IR_NONE : IR_OWNED);
        }
    }
}

static bool make_shared(Sw *w, uint32_t body) {
    LwFn *f = w->f;
    Body *b = &w->bodies[body];
    if (!b->shared || !b->jump.used) return true;
    irb_at(&f->b, b->jump.block);
    f->b.loc = w->of->place.line ? w->of->place : f->b.loc;
    uint32_t next = 0;
    for (uint32_t i = 0; i < b->vars.count; i++) {
        const TtPat *var = b->vars.items[i];
        bool is_void = ty_is_void(lw_type(f, var->ty));
        IrValue *v = b->memory[i] ? b->memory[i] : is_void ? NULL : b->jump.block->params.items[next++];
        if (!lw_pattern(f, var, lw_own(f, v))) return false;
    }
    if (!run_clause(w, body)) return false;
    lw_end_scope(f, b->jump.scope);
    return true;
}

/* What lives in memory stays there behind the statements. */
static void keep_always(Sw *w, Piece *piece) {
    for (uint32_t b = 0; b < w->of->clause_count; b++) w->bodies[b].late = piece->late[b] = true;
}

/* An object is lent for as long as the match lasts, so that its parts can be looked at. */
static void hold(Sw *w, Piece *piece, LwVal v) {
    LwFn *f = w->f;
    piece->owner = v;
    piece->v = v.v;
    if (piece == &w->whole && !v.cleanup.index) piece->of = NULL;       /* nothing to end */
    if (piece->of) {
        const LwVal *parts = lw_split(f, v, piece->count);
        for (uint32_t i = piece->count; i-- > 0;) hold(w, &piece->of[i], lw_newest(f, parts[i]));
        return;
    }
    if (!v.cleanup.index) return;
    *ONE_PUSH(f->cx->arena, &w->held) = (Early){v.v->is_addr ? DESTROY_ADDR : DESTROY, v.v, v.cleanup, piece};
    if (v.v->is_addr) { if (piece != &w->whole) keep_always(w, piece); return; }
    piece->v = irb_borrow(&f->b, v.v);
    *ONE_PUSH(f->cx->arena, &w->held) = (Early){END_BORROW, piece->v, lw_push_end_borrow(f, piece->v), piece};
}

/* One piece of memory for the results of all casts, as every way out of the switch frees it. What has no known size gets
 * its own. */
static void make_room(Sw *w) {
    LwFn *f = w->f;
    ONE_VEC(TyElem) parts = {0};
    for (uint32_t i = 0; i < w->casts.count; i++) {
        Cast *c = &w->casts.items[i];
        if (!c->used) continue;
        const Ty *ty = lw_type(f, c->is->cast);
        if (lw_class(f, ty).address_only) c->memory = lw_temp(f, ty);
        else *ONE_PUSH(f->cx->arena, &parts) = (TyElem){.type = ty};
    }
    if (!parts.count) return;
    const Ty *whole = parts.count == 1 ? parts.items[0].type : ty_tuple(f->cx, parts.items, parts.count);
    IrValue *room = lw_temp(f, whole);
    uint32_t next = 0;
    for (uint32_t i = 0; i < w->casts.count; i++) {
        Cast *c = &w->casts.items[i];
        if (!c->used || c->memory) continue;
        c->memory = parts.count == 1 ? room : irb_elem(&f->b, room, next++);
    }
}

/* A value that cannot be copied stays where it is, and a `let` in a pattern is lent its part. One `var` for a part that
 * cannot be copied makes the whole switch take the value. */
static bool only_looks(const Sw *w) {
    for (size_t i = 0; i < w->job.clause_count; i++) {
        const PmClause *c = &w->job.clauses[i];
        for (uint32_t b = 0; b < c->bind_count; b++) {
            const TtPat *var = c->binds[b].var;
            if (!(var->decl->flags & DCL_F_LET) && !lw_class(w->f, lw_type(w->f, var->ty)).copyable) return false;
        }
    }
    return !w->copyable;
}

static void find_used(Piece *p, const TtPat *pat) {
    if (!p->of) p->used |= pat->kind != TT_P_ANY;
    else for (uint32_t i = 0; i < p->count; i++) find_used(&p->of[i], pat->subs[i]);
}

/* What a piece looks like to lw_make_parts. */
typedef struct Shape { TtPat pat; Piece *piece; } Shape;          /* `pat` first: the way back from it */

static TtPat *shape_of(Sw *w, Piece *p, const TtExpr *e) {
    const bool more = e && e->kind == TT_E_TUPLE && p->of && e->as.list.count == p->count;
    const bool in_memory = e && only_in_memory(w, lw_type(w->f, e->ty));

    Shape *s = ONE_NEW(w->f->cx->arena, Shape);
    TtPat **subs = ONE_NEW_N(w->f->cx->arena, TtPat *, p->count + 1);
    const uint32_t count = p->of ? p->count : 0;
    for (uint32_t i = 0; i < count; i++) subs[i] = shape_of(w, &p->of[i], more ? e->as.list.items[i] : NULL);
    *s = (Shape){{.kind = p->of ? TT_P_TUPLE : p->used || in_memory ? TT_P_VAR : TT_P_ANY, .subs = subs, .sub_count = count}, p};
    return &s->pat;
}

/* The elements of a tuple that is written out: objects that no clause looks at are gone before the next one is made. The
 * last one is held first: at the end of a clause the first one goes first, and objects before what is in memory. */
static bool hold_elements(Sw *w) {
    const LwChoice *of = w->of;
    LwParts parts = {0};
    for (uint32_t c = 0; c < of->clause_count; c++) {
        for (uint32_t p = 0; p < of->clauses[c].pat_count; p++) find_used(&w->whole, of->clauses[c].pats[p]);
    }
    if (!lw_make_parts(w->f, of->subject, shape_of(w, &w->whole, of->subject), &parts)) return false;
    for (uint32_t i = 2 * parts.items.count; i-- > 0 && irb_reachable(&w->f->b);) {
        const LwPart *p = &parts.items.items[i % parts.items.count];
        const bool in_memory = i >= parts.items.count;
        if (p->v.v && p->v.v->is_addr == in_memory) hold(w, ((const Shape *)(const void *)p->pat)->piece, lw_newest(w->f, p->v));
    }
    make_room(w);
    return true;
}

static bool hold_value(Sw *w) {
    LwFn *f = w->f;
    LwVal v;
    if (w->of->subject) {
        const TtExpr *subject = w->of->subject;
        const bool looks = only_looks(w);
        if (subject->kind == TT_E_TUPLE && w->copyable && !w->in_memory && !lw_class(f, lw_type(f, subject->ty)).trivial) return hold_elements(w);
        if (!(looks ? lw_expr(f, subject, lw_want(LW_ANY), &v) : lw_make(f, subject, &v))) return false;
        w->lent = looks && !v.cleanup.index;                 /* else it is a new value, and nobody else has it */
    } else {
        v = lw_own(f, w->of->error);
    }
    if (!irb_reachable(&f->b)) return true;
    hold(w, &w->whole, v);
    make_room(w);
    return true;
}

static bool plan(Sw *w) {
    if (add_clauses(w) && pm_build_tree(&w->job)) return study_graph(w);
    return w->job.error ? refuse(w, ONE_WHY_UNSUPPORTED, w->job.error) : false;
}

bool lw_choose(LwFn *f, const LwChoice *choice, LwJump *end) {
    Sw w = {.f = f, .of = choice, .end = end};
    const PmTypes types = {.user = &w, .info = describe};
    TlClass c = lw_class(f, lw_type(f, choice->formal));
    if (!c.known) return refuse(&w, ONE_WHY_UNKNOWN, "it is not known how the matched value is held");
    w.copyable = c.copyable;
    w.in_memory = c.address_only;
    w.bodies = ONE_NEW_N(f->cx->arena, Body, choice->clause_count + 1);
    pm_job_init(&w.job, f->cx->arena, &types, choice->error ? PM_FORM_CATCH : PM_FORM_SWITCH, choice->formal);
    if (!choice->error) find_shared(&w);
    if (!plan(&w)) return false;
    find_idle(&w);
    if (!choice->error) find_late(&w);
    LwScope whole = lw_scope(f);
    prepare_shared(&w);
    LwScope outer = lw_scope(f);
    if (!hold_value(&w)) return false;
    if (!choice->error) lw_push_target(f, &falls_from, &w.key, NULL);
    if (irb_reachable(&f->b) && !make_nodes(&w)) return false;
    lw_end_scope(f, outer);
    for (uint32_t i = 0; i < choice->clause_count; i++) if (!make_shared(&w, i)) return false;
    if (!choice->error) lw_pop_target(f);
    lw_end_scope(f, whole);
    return true;
}

static bool parse_nonneg_dec(StrView s, uint64_t *out) {
    if (!s.ptr || !s.len) return false;
    uint64_t val = 0;
    for (uint32_t i = 0; i < s.len; i++) {
        if (s.ptr[i] == '_') continue;
        unsigned d = (unsigned)(s.ptr[i] - '0');
        if (d > 9u || val > (UINT64_MAX - d) / 10u) return false;
        val = val * 10u + d;
    }
    *out = val;
    return true;
}

static bool is_return_bool_clause(const TtClause *c, bool want) {
    if (c->body_count != 1 || c->body[0]->kind != TT_S_RETURN) return false;
    const TtExpr *e = c->body[0]->as.expr;
    return e && e->kind == TT_E_BOOL && sv_eq_cstr(e->as.lit.text, want ? "true" : "false");
}

static const TlCase *tl_case_find(const TlEnum *en, const Dcl *decl) {
    for (uint32_t i = 0; i < en->case_count; i++) {
        if (en->cases[i].decl == decl) return &en->cases[i];
    }
    return NULL;
}

/* Fold `switch e { case .c_i: target = i; ... }` over a contiguous no-payload enum into a direct tag read. */
static bool try_enum_index_switch(LwFn *f, const TtStmt *s, bool *handled) {
    *handled = false;
    const TtExpr *subj = s->as.switch_.subject;
    const TtClause *clauses = s->as.switch_.clauses;
    uint32_t count = s->as.switch_.clause_count;
    if (!subj || count < 2) return true;
    const Ty *ty = lw_type(f, subj->ty);
    const TlEnum *en = tl_enum(f->cx, ty, f->sig);
    if (!en || en->open || en->case_count != count) return true;
    const TlInfo *info = tl_info(f->cx, ty, f->sig);
    if (!info || !info->is.known || !info->fixed) return true;
    uint32_t size = info->size;
    if (size != 1 && size != 2 && size != 4 && size != 8) return true;
    uint64_t all = size == 8 ? UINT64_MAX : (UINT64_C(1) << (size * 8u)) - 1u;
    for (uint32_t i = 0; i < en->case_count; i++) {
        const TlCase *c = &en->cases[i];
        if (c->bit_count != 1) return true;
        const TlBits *b = &c->bits[0];
        if (b->offset != 0 || b->size != size || (b->mask & all) != all || b->value != c->tag) return true;
    }
    const Dcl *target_decl = NULL;
    const Ty *target_formal = NULL;
    bool *seen = ONE_NEW_N(f->cx->scratch, bool, en->case_count);
    for (uint32_t k = 0; k < count; k++) {
        const TtClause *cl = &clauses[k];
        if (cl->is_default || cl->is_unknown || cl->pat_count != 1 || (cl->wheres && cl->wheres[0])) return true;
        const TtPat *p = cl->pats[0];
        if (!p || p->kind != TT_P_CASE || p->sub_count != 0) return true;
        const TlCase *tc = tl_case_find(en, p->decl);
        if (!tc || seen[tc - en->cases]) return true;
        if (cl->body_count != 1 || cl->body[0]->kind != TT_S_EXPR) return true;
        const TtExpr *as = cl->body[0]->as.expr;
        if (!as || as->kind != TT_E_ASSIGN) return true;
        const TtExpr *lhs = as->as.binary.lhs, *rhs = as->as.binary.rhs;
        if (!lhs || lhs->kind != TT_E_VAR || !lhs->lvalue || !lhs->as.ref.decl) return true;
        if (!dcl_is_known(f->cx, ty_decl(lhs->ty), DCL_K_INT)) return true;
        if (!target_decl) { target_decl = lhs->as.ref.decl; target_formal = lhs->ty; }
        else if (lhs->as.ref.decl != target_decl) return true;
        if (!rhs || rhs->kind != TT_E_INT || rhs->as.lit.negative) return true;
        uint64_t val = 0;
        if (!parse_nonneg_dec(rhs->as.lit.text, &val) || val != tc->tag) return true;
        seen[tc - en->cases] = true;
    }
    LwVar *var = lw_var(f, target_decl);
    if (!var || !var->addr) return true;
    const Ty *int_ty = lw_type(f, target_formal);
    const TlInfo *int_info = tl_info(f->cx, int_ty, f->sig);
    if (!int_info || !int_info->is.known || !int_info->fixed || int_info->size != 8) return true;
    if (!ty_is(int_ty, TY_NOMINAL)) return true;

    *handled = true;
    LwScope scope = lw_scope(f);
    LwVal v;
    if (!lw_expr(f, subj, lw_want(LW_ANY), &v)) return false;
    if (!irb_reachable(&f->b)) { lw_end_scope(f, scope); return true; }
    const char *raw_name = size == 1 ? "Int8" : size == 2 ? "Int16" : size == 4 ? "Int32" : "Int64";
    IrValue *tag = irb_cast(&f->b, IR_UNCHECKED_BITCAST_OP, v.v, ty_builtin(f->cx, raw_name));
    if (size < 8) {
        const char *ext = one_printf(f->cx->arena, "zext_Int%u_Int64", size * 8u);
        tag = irb_builtin(&f->b, ext, NULL, ty_builtin(f->cx, "Int64"), &tag, 1);
    }
    IrValue *int_val = irb_struct(&f->b, int_ty, &tag, 1);
    LwPlace *place = lw_place_of_var(f, var, target_formal);
    if (!lw_place_write(f, place, lw_plain(int_val))) return false;
    lw_end_scope(f, scope);
    return true;
}

static bool bind_pair_case_pat(LwFn *f, const TtPat *pat, IrValue *payload, const LwCase *c) {
    if (!pat->sub_count || !c->payload || !payload) return true;
    LwVal v = payload->own == IR_OWNED ? lw_own(f, payload) : lw_plain(payload);
    const TtPat *only = pat->sub_count == 1 ? pat->subs[0] : NULL;
    if (only && only->kind == TT_P_ANY) return true;
    if (only && c->value_count > 1) {
        LwVal part;
        return lw_exact_part(f, v, only->ty, c, LW_ALL_VALUES, &part) && lw_pattern(f, only, lw_newest(f, part));
    }
    if (c->value_count == 1) {
        LwVal part;
        return lw_exact_part(f, v, pat->subs[0]->ty, c, 0, &part) && lw_pattern(f, pat->subs[0], lw_newest(f, part));
    }
    const LwVal *parts = lw_split(f, v, c->value_count);
    for (uint32_t i = 0; i < c->value_count; i++) {
        const TtPat *sub = pat->subs[i];
        if (!sub || sub->kind == TT_P_ANY) continue;
        LwVal part;
        if (!lw_exact_part(f, parts[i], sub->ty, c, i, &part) || !lw_pattern(f, sub, lw_newest(f, part))) return false;
    }
    return true;
}

static bool is_wildcard_case(const TtPat *p) {
    if (!p || p->kind != TT_P_CASE) return false;
    for (uint32_t i = 0; i < p->sub_count; i++) {
        if (!p->subs[i] || p->subs[i]->kind != TT_P_ANY) return false;
    }
    return true;
}

static const TtExpr *unwrap_load(const TtExpr *e) {
    while (e && e->kind == TT_E_LOAD) e = e->as.load.place;
    return e;
}

static bool match_index_switch_decl(LwFn *f, const TtStmt *st, const TlEnum *en, const Dcl *want_var, uint64_t *out_idx) {
    if (!st || st->kind != TT_S_SWITCH || st->as.switch_.clause_count != en->case_count) return false;
    const TtExpr *subj = unwrap_load(st->as.switch_.subject);
    if (!subj || subj->kind != TT_E_VAR || !subj->as.ref.decl) return false;
    bool *seen = ONE_NEW_N(f->cx->scratch, bool, en->case_count);
    for (uint32_t k = 0; k < en->case_count; k++) {
        const TtClause *cl = &st->as.switch_.clauses[k];
        if (cl->is_default || cl->is_unknown || cl->pat_count != 1 || (cl->wheres && cl->wheres[0])) return false;
        const TtPat *p = cl->pats[0];
        if (!is_wildcard_case(p)) return false;
        const TlCase *tc = tl_case_find(en, p->decl);
        if (!tc || seen[tc - en->cases]) return false;
        if (cl->body_count != 1 || cl->body[0]->kind != TT_S_EXPR) return false;
        const TtExpr *as = cl->body[0]->as.expr;
        if (!as || as->kind != TT_E_ASSIGN) return false;
        const TtExpr *lhs = as->as.binary.lhs, *rhs = as->as.binary.rhs;
        if (!lhs || lhs->kind != TT_E_VAR || !lhs->lvalue || lhs->as.ref.decl != want_var) return false;
        if (!rhs || rhs->kind != TT_E_INT || rhs->as.lit.negative) return false;
        uint64_t val = 0;
        if (!parse_nonneg_dec(rhs->as.lit.text, &val) || val > (uint64_t)INT32_MAX) return false;
        out_idx[tc - en->cases] = val;
        seen[tc - en->cases] = true;
    }
    return true;
}

/* Match `var index_a: Int; switch a { ... }; var index_b: Int; switch b { ... }; return index_a < index_b`. */
static bool match_less_default(LwFn *f, const TtClause *def, const TlEnum *en, const TtExpr *ea, const TtExpr *eb,
                               uint64_t *out_idx) {
    ea = unwrap_load(ea);
    eb = unwrap_load(eb);
    if (def->body_count != 5 || !ea || !eb || ea->kind != TT_E_VAR || eb->kind != TT_E_VAR) return false;
    const TtStmt *va = def->body[0], *sa = def->body[1], *vb = def->body[2], *sb = def->body[3], *ret = def->body[4];
    if (va->kind != TT_S_LET_VAR || va->as.let_var.init || !va->as.let_var.pat || va->as.let_var.pat->kind != TT_P_VAR) return false;
    if (vb->kind != TT_S_LET_VAR || vb->as.let_var.init || !vb->as.let_var.pat || vb->as.let_var.pat->kind != TT_P_VAR) return false;
    const Dcl *da = va->as.let_var.pat->decl, *db = vb->as.let_var.pat->decl;
    if (!da || !db || !dcl_is_known(f->cx, ty_decl(va->as.let_var.pat->ty), DCL_K_INT)) return false;
    if (!dcl_is_known(f->cx, ty_decl(vb->as.let_var.pat->ty), DCL_K_INT)) return false;
    if (sa->kind != TT_S_SWITCH || !unwrap_load(sa->as.switch_.subject) || unwrap_load(sa->as.switch_.subject)->kind != TT_E_VAR ||
        unwrap_load(sa->as.switch_.subject)->as.ref.decl != ea->as.ref.decl) return false;
    if (sb->kind != TT_S_SWITCH || !unwrap_load(sb->as.switch_.subject) || unwrap_load(sb->as.switch_.subject)->kind != TT_E_VAR ||
        unwrap_load(sb->as.switch_.subject)->as.ref.decl != eb->as.ref.decl) return false;
    uint64_t *idx_b = ONE_NEW_N(f->cx->scratch, uint64_t, en->case_count);
    if (!match_index_switch_decl(f, sa, en, da, out_idx) || !match_index_switch_decl(f, sb, en, db, idx_b)) return false;
    for (uint32_t i = 0; i < en->case_count; i++) {
        if (out_idx[i] != idx_b[i]) return false;
    }
    if (ret->kind != TT_S_RETURN || !ret->as.expr || ret->as.expr->kind != TT_E_CALL) return false;
    const TtCall *call = &ret->as.expr->as.call;
    if (!call->callee.decl || !sv_eq_cstr(call->callee.decl->name, "<") || call->arg_count != 2) return false;
    const TtExpr *a0 = unwrap_load(call->args[0].expr), *a1 = unwrap_load(call->args[1].expr);
    if (!a0 || !a1 || a0->kind != TT_E_VAR || a1->kind != TT_E_VAR) return false;
    return a0->as.ref.decl == da && a1->as.ref.decl == db;
}

/* Fold derived `switch (a, b)` equality or `<` over enums with >= 2 no-payload cases: compare case index/tag once,
 * then switch `a` once with only payload arms (all no-payload cases collapse into a single `default: return true/false`). */
static bool try_enum_pair_compare(LwFn *f, const TtStmt *s, LwJump *end, bool *handled) {
    *handled = false;
    const TtExpr *subj = s->as.switch_.subject;
    const TtClause *clauses = s->as.switch_.clauses;
    uint32_t count = s->as.switch_.clause_count;
    if (!subj || subj->kind != TT_E_TUPLE || subj->as.list.count != 2 || count < 3) return true;
    const TtExpr *ea = subj->as.list.items[0], *eb = subj->as.list.items[1];
    const Ty *ty = lw_type(f, ea->ty);
    if (lw_type(f, eb->ty) != ty) return true;
    const TlEnum *en = tl_enum(f->cx, ty, f->sig);
    if (!en || en->open || en->case_count < 2 || count != en->case_count + 1) return true;
    TlClass cls = lw_class(f, ty);
    if (!cls.known || cls.address_only) return true;
    if (f->func->sig->result_count != 1 || !dcl_is_known(f->cx, ty_decl(f->func->sig->results[0].ty), DCL_K_BOOL)) return true;
    const TtClause *def = &clauses[count - 1];
    if (!def->is_default || def->is_unknown) return true;

    uint64_t *case_vals = ONE_NEW_N(f->cx->scratch, uint64_t, en->case_count);
    bool is_less = false;
    if (is_return_bool_clause(def, false)) {
        for (uint32_t i = 0; i < en->case_count; i++) case_vals[i] = en->cases[i].tag;
    } else if (match_less_default(f, def, en, ea, eb, case_vals)) {
        is_less = true;
    } else {
        return true;
    }
    bool empty_ret = !is_less;

    bool *seen = ONE_NEW_N(f->cx->scratch, bool, en->case_count);
    uint32_t *pay_idx = ONE_NEW_N(f->cx->scratch, uint32_t, en->case_count);
    uint32_t pay_count = 0, empty_count = 0;
    const TtClause *first_empty = NULL;
    for (uint32_t k = 0; k < count - 1; k++) {
        const TtClause *cl = &clauses[k];
        if (cl->is_default || cl->is_unknown || cl->pat_count != 1 || (cl->wheres && cl->wheres[0])) return true;
        const TtPat *tp = cl->pats[0];
        if (!tp || tp->kind != TT_P_TUPLE || tp->sub_count != 2) return true;
        const TtPat *p0 = tp->subs[0], *p1 = tp->subs[1];
        if (!p0 || !p1 || p0->kind != TT_P_CASE || p1->kind != TT_P_CASE || p0->decl != p1->decl) return true;
        const TlCase *tc = tl_case_find(en, p0->decl);
        if (!tc || seen[tc - en->cases]) return true;
        seen[tc - en->cases] = true;
        if (p0->sub_count == 0 && p1->sub_count == 0 && is_return_bool_clause(cl, empty_ret)) {
            if (!first_empty) first_empty = cl;
            empty_count++;
        } else {
            if (((tc->decl->flags | ty_decl(ty)->flags) & DCL_F_INDIRECT) != 0) return true;
            pay_idx[pay_count++] = k;
        }
    }
    if (empty_count < 2 || !first_empty) return true;
    Arena *arena = f->cx->arena;
    LwCase *lcases = ONE_NEW_N(arena, LwCase, pay_count ? pay_count : 1u);
    for (uint32_t i = 0; i < pay_count; i++) {
        const TtClause *cl = &clauses[pay_idx[i]];
        if (!lw_case(f, ty, cl->pats[0]->subs[0]->decl, &lcases[i])) return true;
    }

    *handled = true;
    LwScope scope = lw_scope(f);
    LwVal va, vb;
    if (!lw_expr(f, ea, lw_want(LW_ANY), &va)) return false;
    if (!irb_reachable(&f->b)) { lw_end_scope(f, scope); return true; }
    if (!lw_expr(f, eb, lw_want(LW_ANY), &vb)) return false;
    if (!irb_reachable(&f->b)) { lw_end_scope(f, scope); return true; }
    IrValue *au = va.v->own == IR_OWNED ? irb_borrow(&f->b, va.v) : va.v;
    if (au != va.v) lw_push_end_borrow(f, au);
    IrValue *bu = vb.v->own == IR_OWNED ? irb_borrow(&f->b, vb.v) : vb.v;
    if (bu != vb.v) lw_push_end_borrow(f, bu);

    const Ty *i32 = ty_builtin(f->cx, "Int32");
    const Ty *i1 = ty_builtin(f->cx, "Int1");
    IrCase *scases = ONE_NEW_N(arena, IrCase, en->case_count);
    IrValue **ops_a = ONE_NEW_N(arena, IrValue *, en->case_count + 1);
    IrValue **ops_b = ONE_NEW_N(arena, IrValue *, en->case_count + 1);
    ops_a[0] = au;
    ops_b[0] = bu;
    for (uint32_t i = 0; i < en->case_count; i++) {
        scases[i] = (IrCase){.decl = en->cases[i].decl};
        IrValue *lit = irb_int(&f->b, i32, (int64_t)case_vals[i]);
        ops_a[i + 1] = lit;
        ops_b[i + 1] = lit;
    }
    IrAttrs sat = {.cases = scases, .case_count = en->case_count, .ty = i32};
    IrValue *ta = irb_inst(&f->b, IR_SELECT_ENUM_OP, ops_a, en->case_count + 1, &sat, NULL, 0)->results[0];
    IrValue *tb = irb_inst(&f->b, IR_SELECT_ENUM_OP, ops_b, en->case_count + 1, &sat, NULL, 0)->results[0];
    IrValue *tags_pair[2] = {ta, tb};
    IrValue *same = irb_builtin(&f->b, "cmp_eq_Int32", NULL, i1, tags_pair, 2);
    IrBlock *bb_same = irb_block(&f->b);
    IrBlock *bb_diff = irb_block(&f->b);
    irb_cond_br(&f->b, same, bb_same, bb_diff);

    irb_at(&f->b, bb_diff);
    if (!is_less) {
        if (!lw_block(f, def->body, def->body_count, one_no_loc())) return false;
        if (irb_reachable(&f->b)) lw_go(f, end, NULL, 0);
    } else {
        IrValue *lt = irb_builtin(&f->b, "cmp_slt_Int32", NULL, i1, tags_pair, 2);
        IrValue *res = irb_struct(&f->b, f->func->sig->results[0].ty, &lt, 1);
        if (!lw_return(f, lw_plain(res))) return false;
    }

    irb_at(&f->b, bb_same);
    if (!pay_count) {
        if (!lw_block(f, first_empty->body, first_empty->body_count, one_no_loc())) return false;
        if (irb_reachable(&f->b)) lw_go(f, end, NULL, 0);
        lw_end_scope(f, scope);
        return true;
    }

    uint32_t arm_count = pay_count + 1;
    IrCase *arms = ONE_NEW_N(arena, IrCase, arm_count);
    IrBlock **blocks = ONE_NEW_N(arena, IrBlock *, arm_count);
    for (uint32_t i = 0; i < pay_count; i++) {
        arms[i] = (IrCase){.decl = lcases[i].decl};
        blocks[i] = irb_block(&f->b);
        if (lcases[i].payload) {
            irb_param(&f->b, blocks[i], lcases[i].payload, false,
                      lw_class(f, lcases[i].payload).trivial ? IR_NONE : au->own);
        }
    }
    arms[pay_count] = (IrCase){.is_default = true};
    blocks[pay_count] = irb_block(&f->b);
    irb_param(&f->b, blocks[pay_count], ty, false, cls.trivial ? IR_NONE : au->own);
    irb_switch_enum(&f->b, au, arms, blocks, arm_count);

    for (uint32_t i = 0; i < pay_count; i++) {
        const TtClause *cl = &clauses[pay_idx[i]];
        const TtPat *p0 = cl->pats[0]->subs[0], *p1 = cl->pats[0]->subs[1];
        irb_at(&f->b, blocks[i]);
        LwScope arm_scope = lw_scope(f);
        IrValue *ap = lcases[i].payload ? blocks[i]->params.items[0] : NULL;
        IrValue *bp = lcases[i].payload ? member(f, IR_UNCHECKED_ENUM_DATA_OP, bu, lcases[i].decl) : NULL;
        if (!bind_pair_case_pat(f, p0, ap, &lcases[i]) || !bind_pair_case_pat(f, p1, bp, &lcases[i])) return false;
        if (!lw_block(f, cl->body, cl->body_count, one_no_loc())) return false;
        lw_end_scope(f, arm_scope);
        if (irb_reachable(&f->b)) lw_go(f, end, NULL, 0);
    }

    irb_at(&f->b, blocks[pay_count]);
    LwScope emp_scope = lw_scope(f);
    if (!lw_block(f, first_empty->body, first_empty->body_count, one_no_loc())) return false;
    lw_end_scope(f, emp_scope);
    if (irb_reachable(&f->b)) lw_go(f, end, NULL, 0);

    lw_end_scope(f, scope);
    return true;
}

static bool match_hash_combine_clause(LwFn *f, const TtClause *cl, const Dcl **out_fn, const Dcl **out_hasher,
                                      uint64_t *out_val) {
    if (cl->body_count != 1 || cl->body[0]->kind != TT_S_EXPR) return false;
    const TtExpr *e = cl->body[0]->as.expr;
    if (!e || e->kind != TT_E_CALL) return false;
    const TtCall *call = &e->as.call;
    if (!call->callee.decl || !sv_eq_cstr(call->callee.decl->name, "combine") || call->arg_count != 1) return false;
    const TtExpr *base = call->callee.base;
    if (!base || base->kind != TT_E_VAR || !base->lvalue || !base->as.ref.decl) return false;
    if (call->args[0].kind != TT_ARG_VALUE || !call->args[0].expr) return false;
    const TtExpr *arg = call->args[0].expr;
    if (arg->kind != TT_E_INT || arg->as.lit.negative || !dcl_is_known(f->cx, ty_decl(arg->ty), DCL_K_INT)) return false;
    uint64_t val = 0;
    if (!parse_nonneg_dec(arg->as.lit.text, &val) || val > (uint64_t)INT32_MAX) return false;
    if (!*out_fn) { *out_fn = call->callee.decl; *out_hasher = base->as.ref.decl; }
    else if (call->callee.decl != *out_fn || base->as.ref.decl != *out_hasher) return false;
    *out_val = val;
    return true;
}

/* Fold derived `hash(into:)` switch over mixed/single-payload enums: collapse all no-payload `hasher.combine(i)` arms
 * into a single `default:` arm extracting the case index once. */
static bool try_enum_hash_switch(LwFn *f, const TtStmt *s, LwJump *end, bool *handled) {
    *handled = false;
    const TtExpr *subj = s->as.switch_.subject;
    const TtClause *clauses = s->as.switch_.clauses;
    uint32_t count = s->as.switch_.clause_count;
    if (!subj || count < 3) return true;
    const Ty *ty = lw_type(f, subj->ty);
    const TlEnum *en = tl_enum(f->cx, ty, f->sig);
    if (!en || en->open || en->case_count != count) return true;
    TlClass cls = lw_class(f, ty);
    if (!cls.known || cls.address_only) return true;

    bool *seen = ONE_NEW_N(f->cx->scratch, bool, en->case_count);
    uint64_t *case_vals = ONE_NEW_N(f->cx->scratch, uint64_t, en->case_count);
    uint32_t *pay_idx = ONE_NEW_N(f->cx->scratch, uint32_t, en->case_count);
    uint32_t pay_count = 0, empty_count = 0;
    const Dcl *combine_fn = NULL, *hasher_decl = NULL;
    const TtClause *first_empty = NULL;
    for (uint32_t i = 0; i < en->case_count; i++) case_vals[i] = en->cases[i].tag;

    for (uint32_t k = 0; k < count; k++) {
        const TtClause *cl = &clauses[k];
        if (cl->is_default || cl->is_unknown || cl->pat_count != 1 || (cl->wheres && cl->wheres[0])) return true;
        const TtPat *p = cl->pats[0];
        if (!p || p->kind != TT_P_CASE) return true;
        const TlCase *tc = tl_case_find(en, p->decl);
        if (!tc || seen[tc - en->cases]) return true;
        seen[tc - en->cases] = true;
        uint64_t val = 0;
        if (p->sub_count == 0 && match_hash_combine_clause(f, cl, &combine_fn, &hasher_decl, &val)) {
            case_vals[tc - en->cases] = val;
            if (!first_empty) first_empty = cl;
            empty_count++;
        } else {
            if (((tc->decl->flags | ty_decl(ty)->flags) & DCL_F_INDIRECT) != 0) return true;
            pay_idx[pay_count++] = k;
        }
    }
    if (empty_count < 2 || !pay_count || !first_empty) return true;

    const TtExpr *orig_call = first_empty->body[0]->as.expr;
    const Ty *int_formal = orig_call->as.call.args[0].expr->ty;
    const Ty *int_ty = lw_type(f, int_formal);
    const TlInfo *int_info = tl_info(f->cx, int_ty, f->sig);
    if (!int_info || !int_info->is.known || !int_info->fixed || int_info->size != 8) return true;

    Arena *arena = f->cx->arena;
    LwCase *lcases = ONE_NEW_N(arena, LwCase, pay_count);
    for (uint32_t i = 0; i < pay_count; i++) {
        if (!lw_case(f, ty, clauses[pay_idx[i]].pats[0]->decl, &lcases[i])) return true;
    }

    *handled = true;
    LwScope scope = lw_scope(f);
    LwVal sv;
    if (!lw_expr(f, subj, lw_want(LW_ANY), &sv)) return false;
    if (!irb_reachable(&f->b)) { lw_end_scope(f, scope); return true; }
    IrValue *su = sv.v->own == IR_OWNED ? irb_borrow(&f->b, sv.v) : sv.v;
    if (su != sv.v) lw_push_end_borrow(f, su);

    uint32_t arm_count = pay_count + 1;
    IrCase *arms = ONE_NEW_N(arena, IrCase, arm_count);
    IrBlock **blocks = ONE_NEW_N(arena, IrBlock *, arm_count);
    for (uint32_t i = 0; i < pay_count; i++) {
        arms[i] = (IrCase){.decl = lcases[i].decl};
        blocks[i] = irb_block(&f->b);
        if (lcases[i].payload) {
            irb_param(&f->b, blocks[i], lcases[i].payload, false,
                      lw_class(f, lcases[i].payload).trivial ? IR_NONE : su->own);
        }
    }
    arms[pay_count] = (IrCase){.is_default = true};
    blocks[pay_count] = irb_block(&f->b);
    irb_param(&f->b, blocks[pay_count], ty, false, cls.trivial ? IR_NONE : su->own);
    irb_switch_enum(&f->b, su, arms, blocks, arm_count);

    for (uint32_t i = 0; i < pay_count; i++) {
        const TtClause *cl = &clauses[pay_idx[i]];
        irb_at(&f->b, blocks[i]);
        LwScope arm_scope = lw_scope(f);
        IrValue *ap = lcases[i].payload ? blocks[i]->params.items[0] : NULL;
        if (!bind_pair_case_pat(f, cl->pats[0], ap, &lcases[i])) return false;
        if (!lw_block(f, cl->body, cl->body_count, one_no_loc())) return false;
        lw_end_scope(f, arm_scope);
        if (irb_reachable(&f->b)) lw_go(f, end, NULL, 0);
    }

    irb_at(&f->b, blocks[pay_count]);
    LwScope emp_scope = lw_scope(f);
    IrValue *e_val = blocks[pay_count]->params.items[0];
    const Ty *i32 = ty_builtin(f->cx, "Int32");
    IrCase *scases = ONE_NEW_N(arena, IrCase, en->case_count);
    IrValue **ops = ONE_NEW_N(arena, IrValue *, en->case_count + 1);
    ops[0] = e_val;
    for (uint32_t i = 0; i < en->case_count; i++) {
        scases[i] = (IrCase){.decl = en->cases[i].decl};
        ops[i + 1] = irb_int(&f->b, i32, (int64_t)case_vals[i]);
    }
    IrAttrs sat = {.cases = scases, .case_count = en->case_count, .ty = i32};
    IrValue *tag32 = irb_inst(&f->b, IR_SELECT_ENUM_OP, ops, en->case_count + 1, &sat, NULL, 0)->results[0];
    IrValue *tag64 = irb_builtin(&f->b, "zext_Int32_Int64", NULL, ty_builtin(f->cx, "Int64"), &tag32, 1);
    IrValue *int_val = irb_struct(&f->b, int_ty, &tag64, 1);

    const uint32_t hole = 0x7FFFF000u;
    TtExpr ph = {.kind = TT_E_PLACEHOLDER, .ty = int_formal, .loc = orig_call->loc, .as.hole = hole};
    TtArg arg = orig_call->as.call.args[0];
    arg.expr = &ph;
    TtExpr call_copy = *orig_call;
    call_copy.as.call.args = &arg;
    lw_bind_hole(f, hole, lw_plain(int_val));
    LwVal ignored;
    if (!lw_expr(f, &call_copy, lw_want(LW_ANY), &ignored)) return false;
    lw_end_scope(f, emp_scope);
    if (irb_reachable(&f->b)) lw_go(f, end, NULL, 0);

    lw_end_scope(f, scope);
    return true;
}

bool lw_stmt_switch(LwFn *f, const TtStmt *s) {
    bool handled = false;
    if (!try_enum_index_switch(f, s, &handled)) return false;
    if (handled) return true;
    LwJump end = lw_jump_here(f);
    if (!try_enum_pair_compare(f, s, &end, &handled)) return false;
    if (handled) { lw_go_on(f, &end); return true; }
    if (!try_enum_hash_switch(f, s, &end, &handled)) return false;
    if (handled) { lw_go_on(f, &end); return true; }
    const LwChoice choice = {.clauses = s->as.switch_.clauses, .clause_count = s->as.switch_.clause_count,
                             .formal = s->as.switch_.subject->ty, .subject = s->as.switch_.subject, .loc = s->loc,
                             .place = s->as.switch_.subject->loc};
    lw_push_target(f, s, &end, NULL);
    if (!lw_choose(f, &choice, &end)) return false;
    lw_pop_target(f);
    lw_go_on(f, &end);
    return true;
}

/* ---- fallthrough ---- */

static const Dcl *same_name(const Body *b, StrView name) {
    for (uint32_t i = 0; i < b->vars.count; i++) if (sv_eq(b->vars.items[i]->decl->name, name)) return b->vars.items[i]->decl;
    return NULL;
}

/* The variables of the next clause get the values of those with the same names. */
bool lw_stmt_fallthrough(LwFn *f, const TtStmt *s) {
    LwJump *key = lw_target(f, &falls_from, false);
    if (!key) return false;
    Sw *w = (Sw *)(void *)key;
    if (s->as.fall >= w->of->clause_count || !w->bodies[s->as.fall].shared) {
        return refuse(w, ONE_WHY_BUG, "a fallthrough to a clause that does not expect it");
    }
    Body *to = &w->bodies[s->as.fall];
    IrValue **args = ONE_NEW_N(f->cx->arena, IrValue *, to->vars.count + 1);
    uint32_t count = 0;
    for (uint32_t i = 0; i < to->vars.count; i++) {
        const Dcl *from = same_name(&w->bodies[w->now], to->vars.items[i]->decl->name);
        const LwVar *var = from ? lw_var(f, from) : NULL;
        if (!var) return refuse(w, ONE_WHY_SOURCE, "a fallthrough into a clause with a variable that this one does not have");
        hand_over(f, to, i, lw_plain(var->addr ? var->addr : var->value), args, &count);
    }
    lw_go(f, &to->jump, args, count);
    return true;
}
