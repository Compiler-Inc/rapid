/*
 * test_script.c: the scripted answers of tq_script.c. A source and a script that uses every item; each question of tq.h
 * is asked and compared. Then scripts that are wrong, and damaged ones, which must give a message and nothing worse.
 */
#include "tt_text.h"

#include "prelude_conf.h"

#include "desugar.h"
#include "parser.h"
#include "tq.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char source_text[] =
    "struct Box { var n: Int; weak var up: Node? }\n"
    "class Node { var n: Int = 0 }\n"
    "enum Shape { case dot, line(Int) }\n"
    "struct Oops: Error {}\n"
    "func add(_ a: Int, _ b: Int = 4, _ c: Int...) -> Int { return a + b }\n"
    "func use(_ a: Int, _ b: Box, _ s: Shape, _ xs: [Int], _ f: (Int) -> Int) throws -> Int {\n"
    "    let sum = add(a, 1)\n"
    "    let twice = { [k = a] (x: Int) in x * k }\n"
    "    let path = \\Box.n\n"
    "    let list = xs as [Int]\n"
    "    for x in xs { _ = f(x) }\n"
    "    do { throw Oops() } catch { }\n"
    "    func inner(_ q: Int) -> Int { return q }\n"
    "    switch s { case .line(let l): return l; case .dot: break }\n"
    "    return a + a\n"
    "}\n"
    "func one() -> Int { add(1) }\n"
    "func macro() -> Int { return 0 }\n"
    "func more(_ a: Int) async {\n"
    "    async let z = a\n"
    "    switch a { case 1: break; default: break }\n"
    "}\n";

static const char script_text[] =
    "in @\"M.add(_:_:_:)\"\n"
    "expr 5 \"a + b\" type=\"Swift.Int\" keeps\n"
    "     (call (ref @\"Swift.Int.+(_:_:)\" type of=\"Swift.Int\" direct) func=\"(Swift.Int, Swift.Int) -> Swift.Int\")\n"
    "expr 5 \"a\" type=\"Swift.Int\" keeps (ref @\"a\")\n"
    "in @\"M.use(_:_:_:_:_:)\"\n"
    "let 7 \"sum\" type=\"Swift.Int\"\n"
    "pattern 7 \"sum\" type=\"Swift.Int\" var=@\"sum\"\n"
    "expr 7 \"add(a, 1)\" type=\"Swift.Int\" want=\"Any\" forces\n"
    "     (call (ref @\"M.add(_:_:_:)\") func=\"(Swift.Int, Swift.Int, Swift.Int...) -> Swift.Int\"\n"
    "           args={0 1 (variadic)} order=\"1 0\" throws)\n"
    "     (hop to=\"_Concurrency.MainActor\" suspends)\n"
    "expr 7 \"1\" type=\"Swift.Int\"\n"
    "     (literal ty=\"Swift.Int\" init=@\"Swift.Int.init(integerLiteral:)\" raw=\"Swift.Int\")\n"
    "expr 8 \"{ [k = a] (x: Int) in x * k }\" type=\"(Swift.Int) -> Swift.Int\" iso=none thrown=none\n"
    "     (closure ty=\"(Swift.Int) -> Swift.Int\" params={(param @\"x\" ty=\"Swift.Int\")}\n"
    "              captures={(capture @\"k\" ty=\"Swift.Int\" let)} inherits_actor)\n"
    "expr 8 \"k\" type=\"Swift.Int\" (ref @\"k\")\n"
    "expr 9 \"\\Box.n\" type=\"Swift.WritableKeyPath<M.Box, Swift.Int>\"\n"
    "     (key_path ty=\"Swift.WritableKeyPath<M.Box, Swift.Int>\" root=\"M.Box\" value=\"Swift.Int\"\n"
    "               (member (ref @\"M.Box.n\" expr of=\"M.Box\") ty=\"Swift.Int\"))\n"
    "type 10 \"[Int]\" is=\"Swift.Array<Swift.Int>\"\n"
    "for 11 (for_in type=\"Swift.Array<Swift.Int>\" element=\"Swift.Int\" make=@\"Swift.Sequence.makeIterator()\")\n"
    "do 12 thrown=\"any Swift.Error\"\n"
    "throw 12 thrown=\"M.Oops\"\n"
    "func 13 @\"inner\"\n"
    "expr 13 \"q\" type=\"Swift.Int\" replaced=\"q + 1\"\n"
    "pattern 14 \".line(let l)\" type=\"M.Shape\" case=@\"M.Shape.line(_:)\"\n"
    "pattern 14 \"l\" type=\"Swift.Int\" var=@\"l\" let\n"
    "expr 14 \"l\" type=\"Swift.Int\" lvalue (ref @\"l\")\n"
    "expr 15 \"a\" nth=2 type=\"Swift.Int\" want=\"Swift.Optional<Swift.Int>\"\n"
    "body @\"M.one()\" implicit_return\n"
    "body @\"M.macro()\" source=\"return 7\"\n"
    "gap @\"M.macro()\" at=18:30\n"
    "gap @\"M.macro()\" at=18:31\n"
    "gap @\"M.macro()\" param=2 at=18:9\n"
    "in @\"M.more(_:)\"\n"
    "let 20 \"z\" async_thrown=none\n"
    "pattern 21 \"1\" type=\"Swift.Int\" (call (ref @\"Swift.Int.==(_:_:)\" type) func=\"(Swift.Int, Swift.Int) -> Swift.Bool\" args={0 given})\n";

static unsigned checks, failures;

static void check_at(bool ok, const char *what, int line) {
    checks++;
    if (ok) return;
    failures++;
    printf("FAIL test_script.c:%d: %s\n", line, what);
}
#define CHECK(x) check_at((x), #x, __LINE__)

static char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f || fseek(f, 0, SEEK_END)) {
        fprintf(stderr, "cannot read %s\n", path);
        exit(2);
    }
    size_t size = (size_t)ftell(f);
    char *text = malloc(size + 1);
    rewind(f);
    if (!text || fread(text, 1, size, f) != size) exit(2);
    text[size] = 0;
    fclose(f);
    return text;
}

static OneCx *open_source(void) {
    OneCx *cx = one_test_cx("M");
    const char *why = NULL;
    ParseResult result = {0};
    CHECK(dcl_add_prelude(cx, prelude, strlen(prelude), &why));
    SourceFile *file = parse_source_file(cx->module->arena, source_text, sizeof source_text - 1, &result);
    if (!file || !result.ok) {
        fprintf(stderr, "the source: %s\n", result.first_error.msg ? result.first_error.msg : "?");
        exit(2);
    }
    cx->source = cx->module->files[0].source = file;
    CHECK(dcl_add_source(cx, file, 0));
    return cx;
}

/* ---- Pieces of the source ---- */

typedef struct Want {
    Arena *arena;
    const char *text;
    uint32_t line, nth;
    const void *found;
} Want;

static void take(Want *w, const void *node) {
    if (!w->found && !w->nth--) w->found = node;
}
static DsWalk see_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    Want *w = ctx;
    DsPrintOptions o = {.keep_dollar = true};
    const char *why = NULL;
    (void)scope;
    if (!*slot || (*slot)->loc.line != w->line || w->found) return DS_GO;
    const char *text = ds_print_expr(w->arena, *slot, &o, &why);
    if (text && strcmp(text, w->text) == 0) take(w, *slot);
    return DS_GO;
}
static const AstExpr *expr_nth(OneCx *cx, uint32_t line, const char *text, uint32_t nth) {
    Want w = {cx->arena, text, line, nth, NULL};
    DsVisitor v = {.ctx = &w, .expr = see_expr};
    ds_walk_file(&v, cx->source);
    CHECK(w.found);
    return w.found;
}
static const AstExpr *expr(OneCx *cx, uint32_t line, const char *text) { return expr_nth(cx, line, text, 0); }

static AstStmt *stmt(OneCx *cx, uint32_t i) { return cx->source->decls[5]->as.func_decl.body[i]; }
static const AstPatternBinding *binding(OneCx *cx, uint32_t i) { return &stmt(cx, i)->as.decl->as.var_decl.bindings[0]; }

static bool is_type(OneCx *cx, const Ty *t, const char *text) { return t && strcmp(ty_str(cx, t), text) == 0; }
static bool is_dcl(OneCx *cx, const Dcl *d, const char *name) { return d && strcmp(dcl_full_name(cx, d), name) == 0; }

/* ---- Answers ---- */

static void ask_calls(OneCx *cx, const TqApi *q) {
    const AstExpr *add = expr(cx, 5, "a + b"), *call = expr(cx, 7, "add(a, 1)");
    const TqCall *plus = q->call(q->ctx, add), *c = q->call(q->ctx, call);
    bool known = false;
    CHECK(plus && plus->arg_count == 2 && plus->order_count == 2 && plus->args[0].exprs[0] == add->as.op_expr.lhs
          && plus->args[1].exprs[0] == add->as.op_expr.rhs && plus->callee.base == TQ_BASE_TYPE && plus->callee.direct);
    CHECK(plus && plus->func_type->as.func.param_count == 2 && !plus->can_throw);
    CHECK(!q->forces(q->ctx, add, &known) && known);
    CHECK(is_type(cx, q->type(q->ctx, call), "Swift.Int") && is_type(cx, q->want(q->ctx, call), "Any"));
    CHECK(q->forces(q->ctx, call, &known) && known);
    CHECK(c && is_dcl(cx, c->callee.decl, "M.add(_:_:_:)") && c->can_throw && c->arg_count == 3);
    CHECK(c && c->args[0].exprs[0] == call->as.call.args[0].value && c->args[2].kind == TQ_ARG_VARIADIC && !c->args[2].count);
    CHECK(c && c->order_count == 2 && c->order[0] == 1 && c->order[1] == 0);
    TqHop hop = {0};
    CHECK(q->hop(q->ctx, call, &hop) && hop.needed && hop.suspends && !hop.can_throw && hop.to.kind == DCL_ISO_GLOBAL_ACTOR);
    CHECK(q->hop(q->ctx, add, &hop) && !hop.needed);
}

static void ask_values(OneCx *cx, const TqApi *q) {
    const AstExpr *closure = expr(cx, 8, "{ [k = a] (x: Int) in x * k }");
    const TqLiteral *l = q->literal(q->ctx, expr(cx, 7, "1"));
    const TqClosure *c = q->closure(q->ctx, closure);
    const TqKeyPath *k = q->key_path(q->ctx, expr(cx, 9, "\\Box.n"));
    const TqRef *inner = q->ref(q->ctx, expr(cx, 8, "k"));
    bool known = false, lvalue = false;
    CHECK(l && is_type(cx, l->raw, "Swift.Int") && is_dcl(cx, l->init, "Swift.Int.init(integerLiteral:)"));
    CHECK(c && c->param_count == 1 && c->params[0]->kind == DCL_PARAM && c->capture_count == 1 && c->inherits_actor);
    CHECK(c && c->body == closure->as.closure.body && c->body_count == 1 && !c->drops_value);
    CHECK(c && inner && inner->decl == c->captures[0].inner && (inner->decl->flags & DCL_F_LET));
    CHECK(!q->closure_thrown(q->ctx, closure, &known) && known);
    CHECK(q->isolation(q->ctx, closure).kind == DCL_ISO_NONE);
    CHECK(k && k->part_count == 1 && k->parts[0].kind == TQ_KP_MEMBER && is_dcl(cx, k->parts[0].ref.decl, "M.Box.n"));
    CHECK(k && !k->as_function && is_type(cx, k->root, "M.Box") && is_type(cx, k->value, "Swift.Int"));
    CHECK(q->is_lvalue(q->ctx, expr(cx, 14, "l"), &lvalue) && lvalue);
    const AstExpr *new_one = q->replaced(q->ctx, expr(cx, 13, "q"));
    CHECK(new_one && new_one->kind == EXPR_BINARY && new_one->loc.line == 13 && new_one->as.op_expr.lhs->loc.col == 1
          && new_one->as.op_expr.rhs->loc.col == 5);
    CHECK(is_type(cx, q->want(q->ctx, expr_nth(cx, 15, "a", 1)), "Swift.Optional<Swift.Int>"));
}

static void ask_statements(OneCx *cx, const TqApi *q) {
    const AstPatternBinding *sum = binding(cx, 0), *list = binding(cx, 3);
    const TqForIn *loop = q->for_in(q->ctx, stmt(cx, 4));
    const AstStmt *catcher = stmt(cx, 5);
    bool known = false;
    CHECK(is_type(cx, q->binding_type(q->ctx, stmt(cx, 0)->as.decl, 0), "Swift.Int"));
    CHECK(is_type(cx, q->pattern_type(q->ctx, sum->pattern), "Swift.Int"));
    const Dcl *var = q->pattern_var(q->ctx, sum->pattern);
    CHECK(var && var->kind == DCL_VAR && sv_eq_cstr(var->name, "sum") && var->ast == stmt(cx, 0)->as.decl);
    CHECK(list->init && is_type(cx, q->written(q->ctx, list->init->as.cast.type), "Swift.Array<Swift.Int>"));
    CHECK(loop && is_type(cx, loop->element_type, "Swift.Int") && !loop->sequence && !loop->next && !loop->is_async);
    CHECK(loop && is_dcl(cx, loop->make_iterator, "Swift.Sequence.makeIterator()"));
    CHECK(is_type(cx, q->thrown(q->ctx, catcher, &known), "any Swift.Error") && known);
}

static void ask_bodies(OneCx *cx, const TqApi *q) {
    const Dcl *one = tt_find_dcl(cx, sv_from_cstr("M.one()"), NULL), *macro = tt_find_dcl(cx, sv_from_cstr("M.macro()"), NULL),
              *use = tt_find_dcl(cx, sv_from_cstr("M.use(_:_:_:_:_:)"), NULL);
    const TqBody *b = q->body_of(q->ctx, one);
    SrcLoc at = {0};
    CHECK(b && b->implicit_return && !b->drops_value && b->count == 1 && b->stmts == cx->source->decls[6]->as.func_decl.body);
    b = q->body_of(q->ctx, macro);
    CHECK(b && b->count == 1 && b->stmts[0]->kind == STMT_RETURN && b->stmts != cx->source->decls[7]->as.func_decl.body);
    b = q->body_of(q->ctx, use);
    CHECK(b && b->count == 9 && !b->implicit_return);
    CHECK(b && macro && q->gaps(q->ctx, macro, 0, &at) == 2 && at.line == 18 && at.col == 30 && !q->gaps(q->ctx, use, 0, NULL));
    CHECK(q->gaps(q->ctx, macro, 2, &at) == 1 && at.col == 9 && !q->gaps(q->ctx, macro, 1, NULL));
}

/* What `switch` and `async let` ask. */
static void ask_patterns(OneCx *cx, const TqApi *q) {
    AstStmt *const *more = cx->source->decls[8]->as.func_decl.body;
    const AstPattern *line = stmt(cx, 7)->as.switch_stmt.cases[0].patterns[0];
    const AstPattern *one = more[1]->as.switch_stmt.cases[0].patterns[0];
    const TqCall *same = q->pattern_match(q->ctx, one);
    bool known = false;
    CHECK(is_dcl(cx, q->pattern_case(q->ctx, line), "M.Shape.line(_:)") && !q->pattern_match(q->ctx, line));
    CHECK(strstr(q->why(q->ctx), "leaves out the comparison of a pattern in line 14"));
    CHECK(same && same->arg_count == 2 && same->args[0].count == 1 && !same->args[1].count);
    CHECK(!q->pattern_case(q->ctx, one) && strstr(q->why(q->ctx), "leaves out the case of a pattern in line 21"));
    CHECK(!q->async_let_thrown(q->ctx, more[0]->as.decl, 0, &known) && known);
    CHECK(!ty_known(q->binding_type(q->ctx, more[0]->as.decl, 0)) && strstr(q->why(q->ctx), "leaves out the type of a binding"));
}

/* What the script does not say is not known, and `why` tells what was missing. */
static void ask_unknown(OneCx *cx, const TqApi *q) {
    const AstExpr *b = expr(cx, 5, "b");
    bool known = true;
    CHECK(!ty_known(q->type(q->ctx, b)) && strstr(q->why(q->ctx), "the type of an expression in line 5"));
    CHECK(!q->ref(q->ctx, b) && !q->call(q->ctx, b) && !q->literal(q->ctx, b) && !q->replaced(q->ctx, b));
    CHECK(!q->forces(q->ctx, b, &known) && !known);
    known = true;
    CHECK(!q->closure_thrown(q->ctx, b, &known) && !known);
    CHECK(q->isolation(q->ctx, b).kind == DCL_ISO_UNKNOWN);
    CHECK(!ty_known(q->binding_type(q->ctx, stmt(cx, 0)->as.decl, 5)));
}

/* ---- Wrong scripts ---- */

static const struct { const char *text, *message; } wrong[] = {
    {"expr 5 \"a - b\" type=\"Swift.Int\"\n", "1:8: no such expression in line 5; it has"},
    {"expr 99 \"a\" type=\"Swift.Int\"\n", "no such expression in line 99; it has none"},
    {"expr \"a\" type=\"Swift.Int\"\n", "the number of the line has to come first"},
    {"expr 5 \"a\" nth=3 type=\"Swift.Int\"\n", "no such expression"},
    {"expr 5 \"a\" type=\"Swift.Nothing\"\n", "Swift.Nothing"},
    {"expr 5 \"a\" typo=\"Swift.Int\"\n", "typo"},
    {"expr 5 \"a\" (ref @\"nobody\")\n", "is called nobody"},
    {"expr 5 \"a\" (guess)\n", "is no part of an answer"},
    {"  expr 5 \"a\"\n", "an item has to begin here"},
    {"word 5\n", "an item has to begin here"},
    {"type 10 \"[String]\" is=\"Swift.Int\"\n", "no such type in line 10; it has"},
    {"pattern 7 \"x\" type=\"Swift.Int\"\n", "no such pattern in line 7; it has `sum`"},
    {"for 7 (for_in)\n", "no such for in line 7; it has none"},
    {"func 13 @\"inner\"\n", "it stands in no function"},
    {"expr 7 \"add(a, 1)\" (call (ref @\"M.add(_:_:_:)\") func=\"(Swift.Int, Swift.Int, Swift.Int...) -> Swift.Int\")\n",
     "3 parameters and 2 arguments: write args="},
    {"expr 7 \"add(a, 1)\" (call value args={0 5})\n", "there are only 2 operands"},
    {"expr 7 \"add(a, 1)\" (call value order=\"0 7\")\n", "there is no parameter 7"},
    {"expr 7 \"add(a, 1)\" (call)\n", "a call has either a (ref ...) or another kind"},
    {"expr 7 \"add(a, 1)\" (closure ty=\"() -> ()\")\n", "this is no closure"},
    {"expr 7 \"add(a, 1)\" (key_path)\n", "this is no key path"},
    {"expr 7 \"add(a, 1)\" replaced=\"a +\"\n", "the source does not parse"},
    {"body @\"M.nobody()\"\n", "is called M.nobody()"},
};

static void refuse_wrong(void) {
    OneCx *cx = open_source();
    for (uint32_t i = 0; i < sizeof wrong / sizeof *wrong; i++) {
        const char *why = NULL;
        const TqApi *q = tq_from_script(cx, wrong[i].text, &why);
        checks++;
        if (!q && why && strstr(why, wrong[i].message)) continue;
        failures++;
        printf("FAIL %s     says: %s\n", wrong[i].text, why ? why : "nothing");
    }
    one_test_cx_free(cx);
}

/* Any answer will do as long as nothing is read or written that is not there. */
static void damage(uint32_t times) {
    static const char chars[] = "(){}\"@=~:#0123 .x\n";
    OneCx *cx = open_source();
    uint32_t state = 7, len = sizeof script_text - 1;
    for (uint32_t i = 0; i < times; i++) {
        char *text = arena_alloc(cx->arena, sizeof script_text, 1);
        memcpy(text, script_text, sizeof script_text);
        uint32_t next[3];
        for (uint32_t k = 0; k < 3; k++) next[k] = (state = state * 1664525u + 1013904223u) >> 8;
        uint32_t at = next[0] % len;
        if (next[1] % 3 == 0) text[at] = 0;
        if (next[1] % 3 == 1) text[at] = chars[next[2] % (sizeof chars - 1)];
        if (next[1] % 3 == 2) memmove(text + at, text + at + 1, len - at);
        const char *why = NULL;
        const TqApi *q = tq_from_script(cx, text, &why);
        if (!q && !why) check_at(false, "a refused script has a reason", __LINE__);
    }
    one_test_cx_free(cx);
}

int main(int argc, char **argv) {
    prelude = read_file("tests/one/prelude.swift");
    OneCx *cx = open_source();
    const char *why = NULL;
    const TqApi *q = tq_from_script(cx, script_text, &why);
    if (!q) {
        failures++;
        printf("FAIL the script: %s\n", why ? why : "no reason");
    } else {
        ask_calls(cx, q);
        ask_values(cx, q);
        ask_statements(cx, q);
        ask_bodies(cx, q);
        ask_patterns(cx, q);
        ask_unknown(cx, q);
    }
    one_test_cx_free(cx);
    refuse_wrong();
    damage(argc > 1 ? (uint32_t)strtoul(argv[1], NULL, 10) : 500);
    printf("scripted answers: %u checks, %u failures\n", checks, failures);
    free((void *)(uintptr_t)prelude);
    return failures ? 1 : 0;
}
