/* Result builders (SE-0289, SE-0348, SE-0373): the body of a function, getter or closure with a builder becomes
 * ordinary statements that end in an explicit `return`. The steps are those of the reference compiler, so that every
 * call is type checked with the same neighbours and runs in the same order:
 *
 *     expression e        let $b0 = Builder.buildExpression(e)        `let $b0 = e` without buildExpression
 *     if / else / switch  let $b1                                     no type, no initial value: see below
 *                         if c { ...; let $b2 = Builder.buildBlock(...); $b1 = Builder.buildEither(first: $b2) }
 *                         else { ...; let $b3 = Builder.buildBlock(...); $b1 = Builder.buildEither(second: $b3) }
 *     if without else     $b1 = Builder.buildOptional(Swift.Optional.some($b2)), and nil in an `else` that is added
 *     for                 let $b4; do { var $b5: [_] = []; for ... { ...; $b5.append(Builder.buildBlock(...)) }
 *                                       $b4 = Builder.buildArray($b5) }
 *     do                  let $b6; do { ...; $b6 = Builder.buildBlock(...) }
 *     the end             return Builder.buildFinalResult(Builder.buildBlock($b0, $b1, ...))
 *
 * With buildPartialBlock, a chain of `let`s takes the place of buildBlock. Declarations and `throw` stay as they are.
 *
 * Types. `let $b1` without type and value cannot be written in source. It is the only form that keeps the meaning: a
 * closure would change `throw`, `await` and captures, and a branch of an `if` expression has room for one expression
 * only. A type checker has to find ONE type for ALL assignments to such a variable TOGETHER, not from the first one:
 * `buildEither(first:)` of a generic builder leaves the type of the second branch open. The branches before those
 * assignments are complete by themselves and are checked first. In the same way `[_]` gets its element from `append`.
 * tests/test_desugar_builder.c shows an equivalent that is legal source, and proves the meaning with that.
 *
 * `#if`. Its branches may add components, so what follows in the block is repeated in each branch. That is exact
 * without knowing which branch is active; a body that would grow too much is refused.
 *
 * Attributes stay where they are. The explicit `return` turns the builder off, as it does in source; this is also what
 * makes the pass idempotent. */

#include "desugar.h"

#define PASS "result builder"

/* Statements that the copies for `#if` may add to one body before it is refused. */
#define MAX_COPIED_STMTS 4000u

typedef struct StmtList {
    AstStmt **items;
    uint32_t count;
} StmtList;

typedef struct Rb {
    DsCtx *c;
    const DsBuilder *b;
    uint32_t copied;
} Rb;

/* What happens with the value of a block. */
typedef enum FinishKind {
    FINISH_RETURN,      /* the whole body */
    FINISH_ASSIGN,      /* `do`: target = value */
    FINISH_BRANCH,      /* one of several branches: target = its place in the tree of buildEither */
    FINISH_APPEND,      /* a loop: target.append(value) */
} FinishKind;

typedef struct Finish {
    FinishKind kind;
    StrView target;
    uint32_t index, total;  /* of the branch */
    bool optional;          /* there is no `else` */
    bool limited;           /* the branch is behind #available */
    SrcLoc loc;
} Finish;

static bool put_block(Rb *r, StmtList in, DsVec *out, DsVec *parts, const Finish *f);

static bool refuse(Rb *r, SrcLoc loc, const char *why) {
    return ds_refuse(r->c, PASS, loc, why);
}

static bool has(const Rb *r, uint32_t what) {
    return (r->b->has & what) == what;
}

/* ---- Small pieces of tree ---- */

static AstExpr *build_call(Rb *r, const char *method, const char *const *labels, AstExpr *const *args, uint32_t count,
                           SrcLoc loc) {
    AstExpr *builder = r->b->spell ? r->b->spell(r->b->spell_data, loc)
                                   : ds_type_expr(r->c, ds_clone_type(r->c, r->b->type), loc);
    return ds_call(r->c, ds_member(r->c, builder, method, loc), labels, args, count, loc);
}

static AstExpr *build_call1(Rb *r, const char *method, const char *label, AstExpr *arg, SrcLoc loc) {
    return build_call(r, method, label ? &label : NULL, &arg, 1, loc);
}

/* `let $b = value`; the name of the variable. */
static StrView capture(Rb *r, AstExpr *value, DsVec *out) {
    StrView name = ds_fresh(r->c, "builder");
    ds_push(r->c, out, ds_decl_stmt(r->c, ds_var(r->c, false, name, NULL, value, value->loc)));
    return name;
}

static void push_part(Rb *r, DsVec *parts, StrView name) {
    StrView *kept = ARENA_ALLOC(r->c->arena, StrView);
    *kept = name;
    ds_push(r->c, parts, kept);
}

static AstExpr *part_ref(Rb *r, const DsVec *parts, uint32_t i, SrcLoc loc) {
    return ds_ident(r->c, *(const StrView *)parts->items[i], loc);
}

static void push_assign(Rb *r, DsVec *out, StrView target, AstExpr *value, SrcLoc loc) {
    ds_push(r->c, out, ds_expr_stmt(r->c, ds_assign(r->c, ds_ident(r->c, target, loc), value, loc)));
}

/* `Swift.Optional.some(value)`: the plain name could be a type of the program. */
static AstExpr *some_of(Rb *r, AstExpr *value, SrcLoc loc) {
    AstExpr *type = ds_member(r->c, ds_ident(r->c, sv_from_cstr("Swift"), loc), "Optional", loc);
    return ds_call1(r->c, ds_member(r->c, type, "some", loc), NULL, value, loc);
}

static StmtList list_of(const DsVec *v) {
    StmtList l = { (AstStmt **)v->items, v->count };
    return l;
}

/* A copy with room of its own, so that two branches can go on from the same start. */
static DsVec copy_vec(Rb *r, const DsVec *v) {
    DsVec copy = { 0 };
    for (uint32_t i = 0; i < v->count; i++) ds_push(r->c, &copy, v->items[i]);
    return copy;
}

/* ---- The end of a block ---- */

static AstExpr *combine_partial(Rb *r, const DsVec *parts, DsVec *out, SrcLoc loc) {
    static const char *const labels[] = { "accumulated", "next" };
    AstExpr *first = build_call1(r, "buildPartialBlock", "first", part_ref(r, parts, 0, loc), loc);
    StrView so_far = capture(r, first, out);
    for (uint32_t i = 1; i < parts->count; i++) {
        AstExpr *args[] = { ds_ident(r->c, so_far, loc), part_ref(r, parts, i, loc) };
        so_far = capture(r, build_call(r, "buildPartialBlock", labels, args, 2, loc), out);
    }
    return ds_ident(r->c, so_far, loc);
}

/* The value of a block with these components. NULL if refused. */
static AstExpr *combine(Rb *r, const DsVec *parts, DsVec *out, SrcLoc loc) {
    if (parts->count > 0 && has(r, DS_RB_PARTIAL)) return combine_partial(r, parts, out, loc);
    const char *why = NULL;
    if (!has(r, DS_RB_BLOCK)) {
        why = parts->count ? "the builder has no buildBlock" : "the builder has no buildBlock for an empty block";
    } else if (parts->count > r->b->block_arity_max) {
        why = "more components than buildBlock takes";
    } else if (parts->count == 0 && !r->b->block_arity_zero && r->b->block_arity_max != UINT32_MAX) {
        why = "the builder has no buildBlock for an empty block";
    }
    if (why) {
        refuse(r, loc, why);
        return NULL;
    }
    AstExpr **args = ARENA_ALLOC_N(r->c->arena, AstExpr *, parts->count + 1);
    for (uint32_t i = 0; i < parts->count; i++) args[i] = part_ref(r, parts, i, loc);
    return build_call(r, "buildBlock", NULL, args, parts->count, loc);
}

/* The branches are the leaves of a binary tree that is filled from the left, all pairs of a level first. The way goes
 * from the leaf up; a node without a sibling moves up as it is. */
static AstExpr *inject(Rb *r, AstExpr *value, const Finish *f) {
    uint32_t at = f->index, last = f->total - 1;
    for (; last > 0; at /= 2, last /= 2) {
        if (at % 2 == 1) value = build_call1(r, "buildEither", "second", value, f->loc);
        else if (at < last) value = build_call1(r, "buildEither", "first", value, f->loc);
    }
    if (!f->optional) return value;
    return build_call1(r, r->b->optional_name, NULL, some_of(r, value, f->loc), f->loc);
}

static bool finish_branch(Rb *r, AstExpr *value, DsVec *out, const Finish *f) {
    StrView name = value->kind == EXPR_IDENT ? value->as.ident.name : capture(r, value, out);
    if (f->limited) {
        AstExpr *arg = ds_ident(r->c, name, f->loc);
        name = capture(r, build_call1(r, "buildLimitedAvailability", NULL, arg, f->loc), out);
    }
    push_assign(r, out, f->target, inject(r, ds_ident(r->c, name, f->loc), f), f->loc);
    return true;
}

static bool finish_block(Rb *r, const DsVec *parts, DsVec *out, const Finish *f) {
    AstExpr *value = combine(r, parts, out, f->loc);
    if (!value) return false;
    switch (f->kind) {
        case FINISH_RETURN:
            if (has(r, DS_RB_FINAL)) value = build_call1(r, "buildFinalResult", NULL, value, f->loc);
            ds_push(r->c, out, ds_return(r->c, value, f->loc));
            return true;
        case FINISH_ASSIGN:
            push_assign(r, out, f->target, value, f->loc);
            return true;
        case FINISH_APPEND: {
            AstExpr *append = ds_member(r->c, ds_ident(r->c, f->target, f->loc), "append", f->loc);
            ds_push(r->c, out, ds_expr_stmt(r->c, ds_call1(r->c, append, NULL, value, f->loc)));
            return true;
        }
        case FINISH_BRANCH: return finish_branch(r, value, out, f);
    }
    return false;
}

/* Rewrites a nested block in place of `items`. */
static bool nested_block(Rb *r, AstStmt ***items, uint32_t *count, const Finish *f) {
    DsVec out = { 0 }, parts = { 0 };
    StmtList in = { *items, *count };
    if (!put_block(r, in, &out, &parts, f)) return false;
    *items = (AstStmt **)out.items;
    *count = out.count;
    return true;
}

/* ---- Statements with blocks. Each returns a new statement that sets `target`, or NULL if refused. ---- */

static AstStmt *copy_node(Rb *r, const AstStmt *s) {
    AstStmt *copy = ARENA_ALLOC(r->c->arena, AstStmt);
    *copy = *s;
    return copy;
}

typedef enum Availability { AVAIL_NONE, AVAIL_AVAILABLE, AVAIL_UNAVAILABLE } Availability;

/* Only the first condition of this kind counts. The tree does not say which kind it is, but `*` does: #available needs
 * it, #unavailable does not take it. */
static Availability availability_of(const AstStmt *s) {
    for (uint32_t i = 0; i < s->as.if_stmt.cond_count; i++) {
        const AstCondition *cond = &s->as.if_stmt.conds[i];
        if (cond->kind != COND_AVAILABILITY) continue;
        bool star = cond->avail_text.len && memchr(cond->avail_text.ptr, '*', cond->avail_text.len);
        return star ? AVAIL_AVAILABLE : AVAIL_UNAVAILABLE;
    }
    return AVAIL_NONE;
}

/* An empty `else { }` has a list without elements, no `else` has no list. */
static bool has_final_else(const AstStmt *s) {
    return s->as.if_stmt.else_body != NULL || s->as.if_stmt.else_count > 0;
}

static uint32_t count_branches(const AstStmt *s, bool *optional) {
    uint32_t n = 1;
    for (; s->as.if_stmt.else_if; s = s->as.if_stmt.else_if) n++;
    *optional = !has_final_else(s);
    return *optional ? n : n + 1;
}

/* The `else` that is added to an `if` without one. */
static void add_none_branch(Rb *r, AstStmt *last, StrView target) {
    DsVec out = { 0 };
    AstExpr *none = build_call1(r, r->b->optional_name, NULL, ds_nil(r->c, last->loc), last->loc);
    push_assign(r, &out, target, none, last->loc);
    last->as.if_stmt.else_body = (AstStmt **)out.items;
    last->as.if_stmt.else_count = out.count;
}

static AstStmt *put_if(Rb *r, const AstStmt *s, StrView target) {
    Finish f = { .kind = FINISH_BRANCH, .target = target, .loc = s->loc };
    f.total = count_branches(s, &f.optional);
    if (f.optional && !(has(r, DS_RB_OPTIONAL) && r->b->optional_name)) {
        refuse(r, s->loc, "`if` without `else` needs buildOptional");
        return NULL;
    }
    if (f.total > 1 && !has(r, DS_RB_EITHER)) {
        refuse(r, s->loc, "`if` with `else` needs buildEither");
        return NULL;
    }
    AstStmt *head = NULL, **link = &head;
    for (const AstStmt *from = s; from; from = from->as.if_stmt.else_if) {
        AstStmt *to = *link = copy_node(r, from);
        link = &to->as.if_stmt.else_if;
        Availability avail = has(r, DS_RB_LIMITED) ? availability_of(from) : AVAIL_NONE;
        f.loc = from->loc;
        f.limited = avail == AVAIL_AVAILABLE;
        if (!nested_block(r, &to->as.if_stmt.then_body, &to->as.if_stmt.then_count, &f)) return NULL;
        f.index++;
        if (from->as.if_stmt.else_if) continue;
        f.limited = avail == AVAIL_UNAVAILABLE;
        if (f.optional) add_none_branch(r, to, target);
        else if (!nested_block(r, &to->as.if_stmt.else_body, &to->as.if_stmt.else_count, &f)) return NULL;
    }
    return head;
}

static bool is_real_case(const AstSwitchCase *sc) {
    return !sc->directive && !sc->if_config;
}

/* A switch without `#if` around cases. */
static AstStmt *put_switch(Rb *r, const AstStmt *s, StrView target) {
    AstStmt *copy = copy_node(r, s);
    uint32_t n = s->as.switch_stmt.case_count;
    Finish f = { .kind = FINISH_BRANCH, .target = target };
    for (uint32_t i = 0; i < n; i++) f.total += is_real_case(&s->as.switch_stmt.cases[i]);
    if (f.total == 0 || (f.total > 1 && !has(r, DS_RB_EITHER))) {
        refuse(r, s->loc, f.total ? "`switch` needs buildEither" : "`switch` without cases");
        return NULL;
    }
    AstSwitchCase *cases = ARENA_ALLOC_N(r->c->arena, AstSwitchCase, n);
    memcpy(cases, s->as.switch_stmt.cases, sizeof(*cases) * n);
    copy->as.switch_stmt.cases = cases;
    for (uint32_t i = 0; i < n; i++) {
        if (!is_real_case(&cases[i])) continue;
        if (cases[i].stmt_count == 0) {
            refuse(r, cases[i].loc, "a case without statements");
            return NULL;
        }
        f.loc = cases[i].loc;
        if (!nested_block(r, &cases[i].stmts, &cases[i].stmt_count, &f)) return NULL;
        f.index++;
    }
    return copy;
}

static AstStmt *labeled(Rb *r, AstStmt *s, const AstIdent *label) {
    if (!label || !s) return s;
    AstStmt *l = ds_stmt(r->c, STMT_LABELED, label->loc);
    l->as.labeled.label = *label;
    l->as.labeled.stmt = s;
    return l;
}

static AstStmt *put_for(Rb *r, const AstStmt *s, StrView target, const AstIdent *label) {
    if (!has(r, DS_RB_ARRAY)) {
        refuse(r, s->loc, "`for` needs buildArray");
        return NULL;
    }
    DsCtx *c = r->c;
    Finish f = { .kind = FINISH_APPEND, .target = ds_fresh(c, "builder"), .loc = s->loc };
    AstType *open = ds_named_type(c, sv_from_cstr("_"), NULL, 0, s->loc);
    AstType *array = ds_unary_type(c, TYPE_ARRAY, open, s->loc);
    DsVec body = { 0 };
    ds_push(c, &body, ds_decl_stmt(c, ds_var(c, true, f.target, array, ds_expr(c, EXPR_ARRAY, s->loc), s->loc)));
    AstStmt *loop = copy_node(r, s);
    if (!nested_block(r, &loop->as.for_in.body, &loop->as.for_in.body_count, &f)) return NULL;
    ds_push(c, &body, labeled(r, loop, label));
    push_assign(r, &body, target, build_call1(r, "buildArray", NULL, ds_ident(c, f.target, s->loc), s->loc), s->loc);
    AstStmt *whole = ds_stmt(c, STMT_DO, s->loc);
    whole->as.do_stmt.body = (AstStmt **)body.items;
    whole->as.do_stmt.body_count = body.count;
    return whole;
}

static AstStmt *put_do(Rb *r, const AstStmt *s, StrView target) {
    if (s->as.do_stmt.catch_count > 0 || s->as.do_stmt.throws_type) {
        refuse(r, s->loc, "`do` with `catch` in a builder");
        return NULL;
    }
    AstStmt *copy = copy_node(r, s);
    Finish f = { .kind = FINISH_ASSIGN, .target = target, .loc = s->loc };
    return nested_block(r, &copy->as.do_stmt.body, &copy->as.do_stmt.body_count, &f) ? copy : NULL;
}

static AstStmt *put_control(Rb *r, const AstStmt *s, StrView target) {
    const AstIdent *label = NULL;
    if (s->kind == STMT_LABELED) {
        label = &s->as.labeled.label;
        s = s->as.labeled.stmt;
    }
    switch (s->kind) {
        case STMT_IF: return labeled(r, put_if(r, s, target), label);
        case STMT_SWITCH: return labeled(r, put_switch(r, s, target), label);
        case STMT_DO: return labeled(r, put_do(r, s, target), label);
        case STMT_FOR_IN: return put_for(r, s, target, label);
        default:
            refuse(r, s->loc, "a control flow statement that a builder does not take");
            return NULL;
    }
}

/* ---- Expressions ---- */

static AstExpr *without_parens(AstExpr *e) {
    while (e && e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1 && e->as.tuple.elems[0].label.len == 0) {
        e = e->as.tuple.elems[0].value;
    }
    return e;
}

static bool name_is_one_of(StrView name, const char *const *names) {
    for (; *names; names++) {
        if (sv_eq_cstr(name, *names)) return true;
    }
    return false;
}

/* `then x`, `yield x`, `discard self` and `inout x = y` are kept by the parser as calls of these words. */
static bool is_word_statement(const AstExpr *e) {
    static const char *const words[] = { "then", "yield", "discard", "inout", NULL };
    return e->kind == EXPR_CALL && e->as.call.callee && e->as.call.callee->kind == EXPR_IDENT &&
           !e->as.call.callee->as.ident.backticked && e->as.call.arg_count == 1 && e->as.call.trailer_count == 0 &&
           e->as.call.args[0].label.len == 0 && name_is_one_of(e->as.call.callee->as.ident.name, words);
}

static bool is_control_expr(AstExpr *e) {
    for (;;) {
        e = without_parens(e);
        if (!e) return false;
        if (e->kind == EXPR_CAST) e = e->as.cast.expr;
        else if (e->kind == EXPR_TRY) e = e->as.try_expr.expr;
        else if (e->kind == EXPR_AWAIT || e->kind == EXPR_UNSAFE) e = e->as.unary.inner;
        else return e->kind == EXPR_IF || e->kind == EXPR_SWITCH || e->kind == EXPR_DO;
    }
}

static bool is_directive(const AstExpr *e) {
    static const char *const names[] = { "#warning", "#error", "#sourceLocation", NULL };
    return e->kind == EXPR_POUND_EXPR && name_is_one_of(e->as.pound.name, names);
}

static bool is_unexpanded_macro(const AstExpr *e) {
    static const char *const built_in[] = {
        "#file", "#fileID", "#filePath", "#function", "#line", "#column", "#dsohandle", "#isolation", "#selector",
        "#keyPath", "#colorLiteral", "#imageLiteral", "#fileLiteral", NULL,
    };
    return e->kind == EXPR_POUND_EXPR && !e->as.pound.macro && !name_is_one_of(e->as.pound.name, built_in);
}

static bool put_expr(Rb *r, AstStmt *s, DsVec *out, DsVec *parts) {
    AstExpr *e = s->as.expr;
    if (is_directive(e)) {
        ds_push(r->c, out, s);
        return true;
    }
    if (e->kind == EXPR_ERROR) return refuse(r, e->loc, "an expression that did not parse");
    if (is_unexpanded_macro(e)) return refuse(r, e->loc, "a macro that is not expanded may stand for declarations");
    if (is_word_statement(e)) return refuse(r, e->loc, "a statement that a builder does not take");
    if (is_control_expr(e)) return refuse(r, e->loc, "`if`, `switch` or `do` inside an expression statement");
    if (has(r, DS_RB_EXPRESSION)) e = build_call1(r, "buildExpression", NULL, e, e->loc);
    push_part(r, parts, capture(r, e, out));
    return true;
}

/* ---- `#if` ---- */

static AstStmt *new_if_config(Rb *r, AstIfConfigClause *clauses, uint32_t count, SrcLoc loc) {
    AstStmt *s = ds_stmt(r->c, STMT_IF_CONFIG, loc);
    s->as.if_config.clauses = clauses;
    s->as.if_config.clause_count = count;
    return s;
}

/* A copy of the clauses, with an `#else` added if there is none. */
static AstIfConfigClause *complete_clauses(Rb *r, const AstIfConfigClause *from, uint32_t *count, SrcLoc loc) {
    uint32_t n = *count;
    AstIfConfigClause *clauses = ARENA_ALLOC_N(r->c->arena, AstIfConfigClause, n + 1);
    memcpy(clauses, from, sizeof(*clauses) * n);
    if (n > 0 && !clauses[n - 1].condition) return clauses;
    clauses[n].directive = sv_from_cstr("#else");
    clauses[n].loc = loc;
    *count = n + 1;
    return clauses;
}

static bool is_unparsed_stand_in(const AstStmt *s) {
    return s->kind == STMT_DECL && s->as.decl->kind == DECL_MACRO;
}

/* What is left of the block after a `#if` goes into each of its branches: `rest`, or a copy of it for all but the last
 * one, so that no node is in the tree twice. */
static bool put_if_config(Rb *r, const AstStmt *s, StmtList rest, DsVec *out, const DsVec *parts, const Finish *f) {
    uint32_t n = s->as.if_config.clause_count;
    AstIfConfigClause *clauses = complete_clauses(r, s->as.if_config.clauses, &n, s->loc);
    if (rest.count > 0 && (uint64_t)rest.count * (n - 1) + r->copied > MAX_COPIED_STMTS) {
        return refuse(r, s->loc, "too many `#if` one after the other in a builder");
    }
    r->copied += rest.count * (n - 1);
    for (uint32_t i = 0; i < n; i++) {
        AstIfConfigClause *cl = &clauses[i];
        DsVec in = { 0 }, body = { 0 }, own_parts = copy_vec(r, parts);
        for (uint32_t k = 0; k < cl->stmt_count; k++) {
            if (is_unparsed_stand_in(cl->stmts[k])) return refuse(r, cl->loc, "a branch of `#if` that did not parse");
            ds_push(r->c, &in, cl->stmts[k]);
        }
        for (uint32_t k = 0; k < rest.count; k++) {
            ds_push(r->c, &in, i + 1 < n ? ds_clone_stmt(r->c, rest.items[k]) : rest.items[k]);
        }
        if (!put_block(r, list_of(&in), &body, &own_parts, f)) return false;
        cl->stmts = (AstStmt **)body.items;
        cl->stmt_count = body.count;
    }
    ds_push(r->c, out, new_if_config(r, clauses, n, s->loc));
    return true;
}

static const AstStmt *without_label(const AstStmt *s) {
    return s->kind == STMT_LABELED ? s->as.labeled.stmt : s;
}

/* The first `#if` around cases of a switch, or its case count. */
static uint32_t find_config_case(const AstStmt *s) {
    uint32_t i = 0;
    while (i < s->as.switch_stmt.case_count && !s->as.switch_stmt.cases[i].if_config) i++;
    return i;
}

/* A copy of the switch in `s` where the entry `at` is replaced by `count` cases. */
static AstStmt *switch_with_cases(Rb *r, const AstStmt *s, uint32_t at, const AstSwitchCase *cases, uint32_t count) {
    AstStmt *shell = ds_stmt(r->c, STMT_SWITCH, s->loc);
    uint32_t old = s->as.switch_stmt.case_count;
    AstSwitchCase *all = ARENA_ALLOC_N(r->c->arena, AstSwitchCase, old + count);
    memcpy(all, s->as.switch_stmt.cases, sizeof(*all) * at);
    if (count) memcpy(all + at, cases, sizeof(*all) * count);
    memcpy(all + at + count, s->as.switch_stmt.cases + at + 1, sizeof(*all) * (old - at - 1));
    shell->as.switch_stmt.subject = s->as.switch_stmt.subject;
    shell->as.switch_stmt.cases = all;
    shell->as.switch_stmt.case_count = old - 1 + count;
    return ds_clone_stmt(r->c, shell);
}

/* A switch with `#if` around cases, as a `#if` around whole switches. NULL if refused. */
static AstStmt *split_switch(Rb *r, const AstStmt *whole) {
    const AstStmt *s = without_label(whole);
    uint32_t at = find_config_case(s);
    const AstSwitchCase *entry = &s->as.switch_stmt.cases[at];
    uint32_t n = entry->if_config_count;
    AstIfConfigClause *clauses = complete_clauses(r, entry->if_config, &n, s->loc);
    r->copied += n * s->as.switch_stmt.case_count;
    if (r->copied > MAX_COPIED_STMTS) {
        refuse(r, s->loc, "too many `#if` around the cases of a `switch` in a builder");
        return NULL;
    }
    for (uint32_t i = 0; i < n; i++) {
        AstIfConfigClause *cl = &clauses[i];
        if (cl->case_count == 0 && cl->stmt_count > 0) {
            refuse(r, cl->loc, "a branch of `#if` that did not parse");
            return NULL;
        }
        AstStmt *one = switch_with_cases(r, s, at, cl->cases, cl->case_count);
        cl->cases = NULL;
        cl->case_count = 0;
        cl->stmts = ARENA_ALLOC_N(r->c->arena, AstStmt *, 1);
        cl->stmts[0] = labeled(r, one, whole->kind == STMT_LABELED ? &whole->as.labeled.label : NULL);
        cl->stmt_count = 1;
    }
    return new_if_config(r, clauses, n, s->loc);
}

/* ---- Blocks ---- */

static bool put_decl(Rb *r, AstStmt *s, DsVec *out) {
    AstDeclKind kind = s->as.decl->kind;
    if (kind != DECL_VAR && kind != DECL_LET) {
        return refuse(r, s->loc, "a declaration other than a variable in a builder");
    }
    ds_push(r->c, out, s);
    return true;
}

static bool put_stmt(Rb *r, AstStmt *s, DsVec *out, DsVec *parts) {
    switch (s->kind) {
        case STMT_DECL: return put_decl(r, s, out);
        case STMT_EXPR: return put_expr(r, s, out, parts);
        case STMT_THROW:
            ds_push(r->c, out, s);
            return true;
        case STMT_IF: case STMT_SWITCH: case STMT_FOR_IN: case STMT_DO: case STMT_LABELED: {
            StrView name = ds_fresh(r->c, "builder");
            ds_push(r->c, out, ds_decl_stmt(r->c, ds_var(r->c, false, name, NULL, NULL, s->loc)));
            AstStmt *control = put_control(r, s, name);
            if (!control) return false;
            ds_push(r->c, out, control);
            push_part(r, parts, name);
            return true;
        }
        case STMT_ERROR: return refuse(r, s->loc, "a statement that did not parse");
        case STMT_DEFER: return refuse(r, s->loc, "`defer` in a builder");
        case STMT_GUARD: return refuse(r, s->loc, "`guard` in a builder");
        case STMT_WHILE: case STMT_REPEAT_WHILE: return refuse(r, s->loc, "`while` in a builder");
        case STMT_BREAK: case STMT_CONTINUE: case STMT_FALLTHROUGH:
            return refuse(r, s->loc, "`break`, `continue` or `fallthrough` in a builder");
        case STMT_RETURN: return refuse(r, s->loc, "`return` in a builder");
        case STMT_IF_CONFIG: break; /* put_block takes it together with what follows */
    }
    return false;
}

/* Appends the rewritten statements of `in` to `out`. `parts` has the components so far. */
static bool put_block(Rb *r, StmtList in, DsVec *out, DsVec *parts, const Finish *f) {
    for (uint32_t i = 0; i < in.count; i++) {
        AstStmt *s = in.items[i];
        const AstStmt *inner = without_label(s);
        if (inner->kind == STMT_SWITCH && find_config_case(inner) < inner->as.switch_stmt.case_count) {
            s = split_switch(r, s);
            if (!s) return false;
        }
        if (s->kind == STMT_IF_CONFIG) {
            StmtList rest = { in.items + i + 1, in.count - i - 1 };
            return put_if_config(r, s, rest, out, parts, f);
        }
        if (!put_stmt(r, s, out, parts)) return false;
    }
    return finish_block(r, parts, out, f);
}

/* ---- Is there an explicit `return`? ---- */

typedef enum Returns { RETURNS_NO, RETURNS_YES, RETURNS_IN_SOME_BUILDS } Returns;

static Returns returns_in(const AstStmt *const *items, uint32_t count);

static Returns either(Returns a, Returns b) {
    if (a == RETURNS_YES || b == RETURNS_YES) return RETURNS_YES;
    return a == RETURNS_NO ? b : a;
}

#define RETURNS_IN(items, count) returns_in((const AstStmt *const *)(items), (count))

static Returns returns_in_cases(const AstSwitchCase *cases, uint32_t count);

/* Yes only if every build has one. */
static Returns returns_in_clauses(const AstIfConfigClause *clauses, uint32_t count) {
    bool all = count > 0 && !clauses[count - 1].condition, none = true;
    for (uint32_t i = 0; i < count; i++) {
        Returns x = either(RETURNS_IN(clauses[i].stmts, clauses[i].stmt_count),
                           returns_in_cases(clauses[i].cases, clauses[i].case_count));
        all = all && x == RETURNS_YES;
        none = none && x == RETURNS_NO;
    }
    if (none) return RETURNS_NO;
    return all ? RETURNS_YES : RETURNS_IN_SOME_BUILDS;
}

static Returns returns_in_cases(const AstSwitchCase *cases, uint32_t count) {
    Returns found = RETURNS_NO;
    for (uint32_t i = 0; i < count; i++) {
        found = either(found, RETURNS_IN(cases[i].stmts, cases[i].stmt_count));
        found = either(found, returns_in_clauses(cases[i].if_config, cases[i].if_config_count));
    }
    return found;
}

static Returns returns_in_if(const AstStmt *s) {
    Returns found = RETURNS_NO;
    for (; s; s = s->as.if_stmt.else_if) {
        found = either(found, RETURNS_IN(s->as.if_stmt.then_body, s->as.if_stmt.then_count));
        found = either(found, RETURNS_IN(s->as.if_stmt.else_body, s->as.if_stmt.else_count));
    }
    return found;
}

/* Those of nested functions and closures are not looked at. */
static Returns returns_in_stmt(const AstStmt *s) {
    Returns found = RETURNS_NO;
    switch (s->kind) {
        case STMT_RETURN: return RETURNS_YES;
        case STMT_IF: case STMT_GUARD: return returns_in_if(s);
        case STMT_SWITCH: return returns_in_cases(s->as.switch_stmt.cases, s->as.switch_stmt.case_count);
        case STMT_FOR_IN: return RETURNS_IN(s->as.for_in.body, s->as.for_in.body_count);
        case STMT_WHILE: return RETURNS_IN(s->as.while_stmt.body, s->as.while_stmt.body_count);
        case STMT_REPEAT_WHILE: return RETURNS_IN(s->as.repeat_while.body, s->as.repeat_while.body_count);
        case STMT_DEFER: return RETURNS_IN(s->as.block.body, s->as.block.body_count);
        case STMT_DO:
            found = RETURNS_IN(s->as.do_stmt.body, s->as.do_stmt.body_count);
            for (uint32_t i = 0; i < s->as.do_stmt.catch_count; i++) {
                found = either(found, RETURNS_IN(s->as.do_stmt.catches[i].body, s->as.do_stmt.catches[i].body_count));
            }
            return found;
        case STMT_LABELED: return returns_in_stmt(s->as.labeled.stmt);
        case STMT_IF_CONFIG: return returns_in_clauses(s->as.if_config.clauses, s->as.if_config.clause_count);
        default: return RETURNS_NO;
    }
}

static Returns returns_in(const AstStmt *const *items, uint32_t count) {
    Returns found = RETURNS_NO;
    for (uint32_t i = 0; i < count && found != RETURNS_YES; i++) found = either(found, returns_in_stmt(items[i]));
    return found;
}

/* ---- One body ---- */

bool ds_apply_builder(DsCtx *c, const DsBuilder *b, AstStmt ***body, uint32_t *count, SrcLoc loc) {
    Rb r = { .c = c, .b = b };
    Returns returns = RETURNS_IN(*body, *count);
    if (returns == RETURNS_YES) return true; /* it turns the builder off */
    if (returns == RETURNS_IN_SOME_BUILDS) {
        return refuse(&r, loc, "an explicit `return` in only some branches of a `#if`");
    }
    if (!b->type && !b->spell) return refuse(&r, loc, "the type of the builder is not known");
    Finish f = { .kind = FINISH_RETURN, .loc = loc };
    if (!nested_block(&r, body, count, &f)) return false;
    c->rewrites++;
    return true;
}

/* ---- The whole file ---- */

typedef struct Pass {
    DsCtx *c;
    DsVec arguments;    /* closures passed to calls whose visit is not over, the next one last */
    DsVec operands;     /* the same for operators */
    bool ok;
} Pass;

typedef enum Found { FOUND_NONE, FOUND_BUILDER, FOUND_REFUSED } Found;

/* The builder among the attributes. One that nobody knows could be a builder. */
static Found builder_among(Pass *p, const AstAttrList *attrs, const DsBuilder **out) {
    const DsFacts *facts = p->c->facts;
    *out = NULL;
    for (uint32_t i = 0; i < attrs->count; i++) {
        const AstAttr *a = &attrs->items[i];
        const DsBuilder *b = facts->builder ? facts->builder(facts->ctx, a) : NULL;
        if (b && *out) {
            p->ok = ds_refuse(p->c, PASS, a->loc, "two builders on one declaration");
            return FOUND_REFUSED;
        }
        if (b) *out = b;
        if (b || (facts->plain_attr && facts->plain_attr(facts->ctx, a))) continue;
        if (facts->wrapper && facts->wrapper(facts->ctx, a)) continue;
        p->ok = ds_refuse(p->c, PASS, a->loc, "an attribute that is not known here may be a builder");
        return FOUND_REFUSED;
    }
    return *out ? FOUND_BUILDER : FOUND_NONE;
}

static bool is_type_decl(const AstDecl *d) {
    switch (d->kind) {
        case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM: case DECL_EXTENSION: return true;
        default: return false;
    }
}

/* The builder that a protocol requirement gives to its implementation. */
static Found builder_of_requirement(Pass *p, const AstDecl *member, const DsScope *scope, const DsBuilder **out) {
    const DsFacts *facts = p->c->facts;
    if (!scope || !scope->decl || scope->accessor || !is_type_decl(scope->decl)) return FOUND_NONE;
    bool known = false;
    *out = facts->member_builder ? facts->member_builder(facts->ctx, scope->decl, member, &known) : NULL;
    if (known) return *out ? FOUND_BUILDER : FOUND_NONE;
    p->ok = ds_refuse(p->c, PASS, member->loc, "a protocol that is not known here may give this member a builder");
    return FOUND_REFUSED;
}

/* `own` are the attributes at the body itself, `outer` (may be NULL) those of the property around a getter. */
static void rewrite_member_body(Pass *p, const AstDecl *member, const AstAttrList *own, const AstAttrList *outer,
                                const DsScope *scope, AstStmt ***body, uint32_t *count) {
    if (RETURNS_IN(*body, *count) == RETURNS_YES) return;
    const DsBuilder *b = NULL;
    Found found = builder_among(p, own, &b);
    if (found == FOUND_NONE && outer) found = builder_among(p, outer, &b);
    if (found == FOUND_NONE) found = builder_of_requirement(p, member, scope, &b);
    if (found == FOUND_BUILDER) p->ok &= ds_apply_builder(p->c, b, body, count, member->loc);
}

/* An attribute on a property or subscript is meant for its getter; one on an accessor for that accessor. */
static void rewrite_accessors(Pass *p, const AstDecl *d, AstAccessor *accessors, uint32_t count,
                              const DsScope *scope) {
    static const char *const known[] = { "get", "set", NULL };
    for (uint32_t i = 0; i < count; i++) {
        AstAccessor *a = &accessors[i];
        if (!a->has_body) continue;
        if (sv_eq_cstr(a->kind, "get")) {
            rewrite_member_body(p, d, &a->attrs, &d->attrs, scope, &a->body, &a->body_count);
            continue;
        }
        const DsBuilder *b = NULL;
        if (a->attrs.count == 0 || builder_among(p, &a->attrs, &b) != FOUND_BUILDER) continue;
        if (name_is_one_of(a->kind, known)) p->ok &= ds_apply_builder(p->c, b, &a->body, &a->body_count, d->loc);
        else p->ok = ds_refuse(p->c, PASS, d->loc, "a builder on an accessor other than `get` and `set`");
    }
}

/* `_read` and addressors in place of a getter: a builder for the property has nothing to apply to. */
static bool has_reader_without_getter(const AstAccessor *accessors, uint32_t count) {
    static const char *const readers[] = { "_read", "read", "unsafeAddress", "borrow", NULL };
    bool reader = false;
    for (uint32_t i = 0; i < count; i++) {
        if (sv_eq_cstr(accessors[i].kind, "get")) return false;
        reader |= name_is_one_of(accessors[i].kind, readers);
    }
    return reader;
}

static void refuse_builder_on(Pass *p, const AstDecl *d, const char *why) {
    const DsFacts *facts = p->c->facts;
    for (uint32_t i = 0; i < d->attrs.count; i++) {
        if (!facts->builder || !facts->builder(facts->ctx, &d->attrs.items[i])) continue;
        p->ok = ds_refuse(p->c, PASS, d->loc, why);
        return;
    }
}

/* The arguments of a wrapper are only text here. A closure in them can get a builder from the wrapper's initializer. */
static void check_wrapper_arguments(Pass *p, const AstAttrList *attrs) {
    const DsFacts *facts = p->c->facts;
    for (uint32_t i = 0; i < attrs->count; i++) {
        const AstAttr *a = &attrs->items[i];
        if (!a->raw_args.len || !memchr(a->raw_args.ptr, '{', a->raw_args.len)) continue;
        if (!facts->wrapper || !facts->wrapper(facts->ctx, a)) continue;
        p->ok = ds_refuse(p->c, PASS, a->loc, "a closure in the arguments of a property wrapper may have a builder");
    }
}

/* `var x: T { }`: the empty getter is not in the tree. */
static void add_empty_getter(Pass *p, AstPatternBinding *b) {
    b->accessors = ARENA_ALLOC(p->c->arena, AstAccessor);
    b->accessors->kind = sv_from_cstr("get");
    b->accessors->has_body = true;
    b->accessor_count = 1;
}

static void rewrite_var(Pass *p, AstDecl *d, const DsScope *scope) {
    check_wrapper_arguments(p, &d->attrs);
    for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
        AstPatternBinding *b = &d->as.var_decl.bindings[i];
        if (!b->has_accessor_block) continue;
        bool empty = b->accessor_count == 0;
        if (empty) add_empty_getter(p, b);
        if (has_reader_without_getter(b->accessors, b->accessor_count)) {
            refuse_builder_on(p, d, "a builder on a property without `get`");
        }
        rewrite_accessors(p, d, b->accessors, b->accessor_count, scope);
        if (!empty || b->accessors->body_count > 0) continue;
        b->accessors = NULL; /* no builder: leave the tree as it was */
        b->accessor_count = 0;
    }
}

static void rewrite_func(Pass *p, AstDecl *d, const DsScope *scope) {
    if (!d->as.func_decl.has_body) return;
    rewrite_member_body(p, d, &d->attrs, NULL, scope, &d->as.func_decl.body, &d->as.func_decl.body_count);
}

static void rewrite_subscript(Pass *p, AstDecl *d, const DsScope *scope) {
    if (d->as.func_decl.accessor_count == 0) {
        rewrite_func(p, d, scope);
        return;
    }
    if (has_reader_without_getter(d->as.func_decl.accessors, d->as.func_decl.accessor_count)) {
        refuse_builder_on(p, d, "a builder on a subscript without `get`");
    }
    rewrite_accessors(p, d, d->as.func_decl.accessors, d->as.func_decl.accessor_count, scope);
}

/* Bodies are rewritten when the walk leaves them, the inner ones first: the facts know closures by their place in the
 * tree as it was, and an outer body may be copied. */
static void leave_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    Pass *p = (Pass *)ctx;
    AstDecl *d = *slot;
    switch (d->kind) {
        case DECL_FUNC: rewrite_func(p, d, scope); break;
        case DECL_SUBSCRIPT: rewrite_subscript(p, d, scope); break;
        case DECL_VAR: case DECL_LET: rewrite_var(p, d, scope); break;
        case DECL_INIT: case DECL_DEINIT: refuse_builder_on(p, d, "a builder on an initializer"); break;
        default: break;
    }
}

static void push_closure(Pass *p, DsVec *list, AstExpr *e) {
    e = without_parens(e);
    if (e && e->kind == EXPR_CLOSURE) ds_push(p->c, list, e);
}

static void push_arguments(Pass *p, const AstCallArg *args, uint32_t count, const AstTrailingClosure *trailers,
                           uint32_t trailer_count) {
    for (uint32_t i = trailer_count; i-- > 0;) push_closure(p, &p->arguments, trailers[i].closure);
    for (uint32_t i = count; i-- > 0;) push_closure(p, &p->arguments, args[i].value);
}

/* Only an argument has a parameter that can give it a builder; a cast or a choice around the closure prevents that. The
 * closures are noted before the walk gets to them, in reverse order, so that the next one is always the last. */
static DsWalk enter_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    Pass *p = (Pass *)ctx;
    AstExpr *e = *slot;
    switch (e->kind) {
        case EXPR_CALL: case EXPR_SUBSCRIPT:
            push_arguments(p, e->as.call.args, e->as.call.arg_count, e->as.call.trailers, e->as.call.trailer_count);
            break;
        case EXPR_POUND_EXPR:
            push_arguments(p, e->as.pound.args, e->as.pound.arg_count, e->as.pound.trailers, e->as.pound.trailer_count);
            break;
        case EXPR_BINARY: case EXPR_PREFIX: case EXPR_POSTFIX:
            push_closure(p, &p->operands, e->as.op_expr.rhs);
            push_closure(p, &p->operands, e->as.op_expr.lhs);
            break;
        default: break;
    }
    return DS_GO;
}

static bool take(DsVec *list, const AstExpr *closure) {
    if (list->count == 0 || list->items[list->count - 1] != closure) return false;
    list->count--;
    return true;
}

static void leave_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    Pass *p = (Pass *)ctx;
    AstExpr *e = *slot;
    if (e->kind != EXPR_CLOSURE) return;
    bool is_argument = take(&p->arguments, e), is_operand = take(&p->operands, e);
    if (!is_argument && !is_operand) return;
    if (RETURNS_IN(e->as.closure.body, e->as.closure.body_count) == RETURNS_YES) return;
    if (is_operand) { /* the facts are about calls only */
        p->ok = ds_refuse(p->c, PASS, e->loc, "a closure that is an operand of an operator may have a builder");
        return;
    }
    const DsFacts *facts = p->c->facts;
    bool known = false;
    const DsBuilder *b = facts->closure_builder ? facts->closure_builder(facts->ctx, e, &known) : NULL;
    if (!known) {
        p->ok = ds_refuse(p->c, PASS, e->loc, "the parameter for this closure is not known and may have a builder");
    } else if (b) {
        p->ok &= ds_apply_builder(p->c, b, &e->as.closure.body, &e->as.closure.body_count, e->loc);
    }
}

bool ds_result_builders(DsCtx *c, SourceFile *sf) {
    Pass p = { .c = c, .ok = true };
    DsVisitor v = { .ctx = &p, .expr = enter_expr, .leave_decl = leave_decl, .leave_expr = leave_expr };
    ds_walk_file(&v, sf);
    if (p.arguments.count + p.operands.count > 0) { /* `take` relies on the order of the walk */
        p.ok = ds_refuse(c, PASS, (SrcLoc){ 0 }, "a closure argument was not visited in order");
    }
    return p.ok;
}
