/*
 * The IR of version checks and of back-deployed functions, compared with expected.ir. That file follows what the stock
 * compiler prints with -emit-silgen, but for the checks that every possible system passes: those it folds a pass later.
 *
 *     test_availability --print       writes what expected.ir has to contain
 */
#include "check.h"

#include "standins.h"

typedef struct Test {
    OneCx *cx;
    IrModule *m;
    OneText out;
} Test;

/* A function is right if the verifier accepts it before and after the initialization pass. */
static void show(Test *t, const char *symbol) {
    const uint32_t mark = one_mark(t->cx);
    IrFunc *f = symbol ? ir_find_func(t->m, symbol) : NULL;
    if (!CHECK(f && !f->is_declaration && !f->refused)) return;
    ir_print_func(&t->out, f);
    CHECK(ir_verify_func(t->m, f) && ir_init_pass(t->m, f) && ir_verify_func(t->m, f));
    if (!one_clean_since(t->cx, mark)) say_refusals(t->cx, mark);
}

static const Dcl *in_library(Test *t, const char *type, const char *name) {
    const Dcl *d = dcl_find(t->cx, "Lib", type, name, NULL);
    if (!CHECK(d != NULL)) fprintf(stderr, "    %s is not in the library\n", name);
    return d;
}

/* ---- Checks ---- */

static const char checks[] =
    "decls {\n"
    "  func newer() -> Bool\n  func older() -> Bool\n  func always() -> Bool\n  func never() -> Bool\n"
    "  func elsewhere() -> Bool\n  func future() -> Bool\n  func past() -> Bool\n  func call(_ n: Int) -> Int\n"
    "}\n"
    "body @\"M.newer()\"#\"() -> Swift.Bool\" { (return (available ty=\"Swift.Bool\" version=\"27.1.2\")) }\n"
    "body @\"M.older()\"#\"() -> Swift.Bool\" { (return (available ty=\"Swift.Bool\" version=\"27.1.0\" negated)) }\n"
    "body @\"M.always()\"#\"() -> Swift.Bool\" { (return (available ty=\"Swift.Bool\" version=\"26.0.0\")) }\n"
    "body @\"M.never()\"#\"() -> Swift.Bool\" { (return (available ty=\"Swift.Bool\" version=\"18.4.0\" negated)) }\n"
    "body @\"M.future()\"#\"() -> Swift.Bool\" { (return (available ty=\"Swift.Bool\" version=\"27.3.1\")) }\n"
    "body @\"M.past()\"#\"() -> Swift.Bool\" { (return (available ty=\"Swift.Bool\" version=\"99.0.0\" negated)) }\n"
    "body @\"M.call(_:)\"#\"(Swift.Int) -> Swift.Int\" {\n"
    "  (return (call ty=\"Swift.Int\" ref=@\"Lib.plain(_:)\"#\"(Swift.Int) -> Swift.Int\" func=\"(Swift.Int) -> Swift.Int\"\n"
    "    (var ty=\"Swift.Int\" ref=@\"n\")))\n}\n";

static TtFile *read_tree(Test *t, const char *text) {
    const char *why = NULL;
    TtFile *file = tt_parse(t->cx, text, &why);
    if (!CHECK(file != NULL)) fprintf(stderr, "    %s\n", why ? why : "no reason");
    return file;
}

static void version_checks(Test *t) {
    const TtFile *file = read_tree(t, checks);
    if (!file) return;
    const uint32_t mark = one_mark(t->cx), asked = rq_count(t->cx->requests);
    for (uint32_t i = 0; i < file->bodies.count; i++) {
        const TtBody *body = file->bodies.items[i];
        const TlFuncRef ref = {.decl = body->decl};
        if (!CHECK(lw_body(t->m, body, ref))) say_refusals(t->cx, mark);
        else show(t, sym_func(t->cx, ref));
    }
    CHECK(rq_count(t->cx->requests) == asked + 1);
    const RqItem *item = rq_item(t->cx->requests, asked);
    CHECK(item && item->key.kind == RQ_BACK_DEPLOY && item->link.linkage == IR_SHARED && item->link.defined_here);
}

/* A text that leaves our platform to the `*`: `#available(macOS 99, *)` holds. */
static void other_platform(Test *t) {
    const Dcl *d = dcl_find(t->cx, "M", "", "elsewhere()", NULL);
    const Dcl *boolean = dcl_known(t->cx, DCL_K_BOOL);
    if (!CHECK(d && boolean)) return;
    const Ty *ty = dcl_type(t->cx, boolean);
    TtExpr *e = tt_expr(t->cx, TT_E_AVAILABLE, ty, one_no_loc());
    TtStmt *s = tt_stmt(t->cx, TT_S_RETURN, one_no_loc());
    s->as.expr = e;
    const TyFunc type = {.result = ty, .escaping = true};
    const TtBody body = {.decl = d, .type = ty_func(t->cx, &type), .stmts = &s, .stmt_count = 1};
    CHECK(lw_body(t->m, &body, (TlFuncRef){.decl = d}));
    show(t, sym_func(t->cx, (TlFuncRef){.decl = d}));
}

/* ---- Thunks ---- */

static void thunk(Test *t, const Dcl *func) {
    if (!func) return;
    const uint32_t mark = one_mark(t->cx);
    const char *symbol = sym_back_deploy(t->cx, func);
    if (!CHECK(symbol && lw_back_deploy_thunk(t->m, func, symbol, one_no_loc()))) {
        fprintf(stderr, "    %s\n", dcl_full_name(t->cx, func));
        say_refusals(t->cx, mark);
        return;
    }
    show(t, symbol);
    const IrFunc *there = ir_find_func(t->m, sym_func(t->cx, entry_of(func)));
    CHECK(there && there->is_declaration && there->linkage == IR_EXTERNAL_WEAK);
}

static void thunks(Test *t) {
    static const char *const names[] = {"plain(_:)", "early(_:)", "nothing()", "never()", "same(_:_:)", "pair(_:)",
                                        "throwing(_:)", "later(_:)", "laterThrowing(_:)", "quiet(_:)", "through(_:)", "packs(_:_:)"};
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) thunk(t, in_library(t, "", names[i]));
    thunk(t, in_library(t, "Box", "with(_:)"));
    thunk(t, in_library(t, "Box", "init(late:)"));
    thunk(t, in_library(t, "Point", "move(_:)"));
    thunk(t, in_library(t, "Point", "make()"));
    thunk(t, in_library(t, "Thing", "init(late:)"));
    thunk(t, in_library(t, "Thing", "me()"));
    thunk(t, in_library(t, "Box.Inner", "both(_:)"));
    const Dcl *twice = in_library(t, "Point", "twice");
    if (!twice) return;
    thunk(t, dcl_accessor(t->cx, twice, DCL_GET));
    thunk(t, dcl_accessor(t->cx, twice, DCL_SET));
    thunk(t, dcl_accessor(t->cx, twice, DCL_MODIFY));
    const Dcl *at = in_library(t, "Point", "subscript(_:)");
    if (at) thunk(t, dcl_accessor(t->cx, at, DCL_SET));
}

static bool refused_as(Test *t, bool done, uint32_t mark, OneWhy why) {
    return !done && !one_clean_since(t->cx, mark) && t->cx->refusals.items[mark].why == why;
}

static void refusals(Test *t) {
    const Dcl *typed = in_library(t, "", "typed(_:)"), *init = in_library(t, "Box", "init(late:)");
    if (!typed || !init) return;
    uint32_t mark = one_mark(t->cx);
    CHECK(refused_as(t, lw_back_deploy_thunk(t->m, typed, "typed", one_no_loc()), mark, ONE_WHY_UNSUPPORTED));
    mark = one_mark(t->cx);
    TtBody body = {.decl = init};
    CHECK(refused_as(t, lw_back_deploy_copy(t->m, init, &body, one_no_loc()), mark, ONE_WHY_TODO));
}

/* ---- The copy ---- */

static const char copy[] =
    "body @\"Lib.plain(_:)\"#\"(Swift.Int) -> Swift.Int\" { (return (var ty=\"Swift.Int\" ref=@\"n\")) }\n";

static void copied_body(Test *t) {
    TtFile *file = read_tree(t, copy);
    if (!file || !CHECK(file->bodies.count == 1)) return;
    TtBody *body = file->bodies.items[0];
    const uint32_t mark = one_mark(t->cx);
    if (!CHECK(lw_back_deploy_copy(t->m, body->decl, body, one_no_loc()))) { say_refusals(t->cx, mark); return; }
    const char *symbol = symbol_of_copy(t->cx, body->decl);
    show(t, symbol);
    CHECK(ir_find_func(t->m, symbol)->linkage == IR_SHARED);
}

/* What the request queue asks for: thunk and copy together, or a refusal that names the function. */
static const char made[] =
    "body @\"Lib.whole(_:)\"#\"(Swift.Int) -> Swift.Int\" { (return (var ty=\"Swift.Int\" ref=@\"n\")) }\n";

static void request(Test *t) {
    const Dcl *whole = in_library(t, "", "whole(_:)"), *missing = in_library(t, "", "missing(_:)");
    TtFile *file = read_tree(t, made);
    if (!whole || !missing || !file || !CHECK(file->bodies.count == 1)) return;
    set_interface(t->cx, file);
    uint32_t mark = one_mark(t->cx);
    RqItem item = {.key = {.kind = RQ_BACK_DEPLOY, .decl = whole}, .symbol = sym_back_deploy(t->cx, whole)};
    if (!CHECK(lw_make_back_deploy(t->m, &item))) say_refusals(t->cx, mark);
    show(t, item.symbol);
    show(t, symbol_of_copy(t->cx, whole));

    mark = one_mark(t->cx);
    item = (RqItem){.key = {.kind = RQ_BACK_DEPLOY, .decl = missing}, .symbol = sym_back_deploy(t->cx, missing)};
    if (!CHECK(refused_as(t, lw_make_back_deploy(t->m, &item), mark, ONE_WHY_UNKNOWN))) say_refusals(t->cx, mark);
    CHECK(strstr(t->cx->refusals.items[t->cx->refusals.count - 1].text, "missing") != NULL);
}

int main(int argc, char **argv) {
    if (!can_run()) {
        puts("SKIP availability: waits for sym_link and the lists of dcl.h");
        return 0;
    }
    OneCx *cx = one_test_cx("M");
    Test t = {.cx = cx, .m = ir_module_new(cx), .out = {.arena = cx->arena}};
    const char *why = NULL, *library = read_whole(cx->module->arena, "tests/one/P43/library.swift");
    if (!CHECK(dcl_add_prelude(cx, library, strlen(library), &why))) {
        fprintf(stderr, "    %s\n", why ? why : "no reason");
        return check_done("availability");
    }
    version_checks(&t);
    other_platform(&t);
    thunks(&t);
    copied_body(&t);
    refusals(&t);
    request(&t);
    if (argc > 1 && !strcmp(argv[1], "--print")) fputs(t.out.items ? t.out.items : "", stdout);
    else CHECK_STR(t.out.items, read_whole(cx->arena, "tests/one/P43/expected.ir"));
    one_test_cx_free(cx);
    return check_done("availability");
}
