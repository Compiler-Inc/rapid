/*
 * Back-deployed functions as the request queue makes them: bodies that call each other, themselves, closures and members,
 * one that fails among others, and many.
 *
 *     test_queue --speed 20000        makes a chain of that many functions and says how long that takes
 */
#include "check.h"

#include "standins.h"

#include <time.h>

static const char library_start[] =
    "// module: Swift\n"
    "@frozen public enum Never {}\n"
    "@frozen public struct Int { @usableFromInline var _value: Builtin.Int64 }\n"
    "@frozen public struct Bool { @usableFromInline var _value: Builtin.Int1 }\n"
    "@_marker public protocol Copyable {}\n@_marker public protocol Escapable {}\n@_marker public protocol BitwiseCopyable {}\n"
    "public protocol Error {}\n"
    "@_transparent public func _stdlib_isOSVersionAtLeast(_ major: Builtin.Word, _ minor: Builtin.Word, _ patch: Builtin.Word) -> Builtin.Int1\n"
    "// module: Lib\nimport Swift\n";

typedef struct Case {
    const char *name, *library, *trees;
    bool works;
    uint32_t made;                       /* functions with a body, that of the module included */
} Case;

#define SINCE "@backDeployed(before: iOS 99.0) public "
#define INT_FUNC "#\"(Swift.Int) -> Swift.Int\""
#define CALL(f, arg) "(call ty=\"Swift.Int\" ref=@\"" f "\"" INT_FUNC " func=\"(Swift.Int) -> Swift.Int\" " arg ")"
#define N "(var ty=\"Swift.Int\" ref=@\"n\")"
#define START "decls { func start(_ n: Int) -> Int }\n"

static const Case cases[] = {
    {"two that call each other, and one that calls itself",
     SINCE "func a(_ n: Int) -> Int { b(n) }\n" SINCE "func b(_ n: Int) -> Int { a(c(n)) }\n" SINCE "func c(_ n: Int) -> Int { c(n) }\n",
     START
     "body @\"M.start(_:)\"" INT_FUNC " { (return " CALL("Lib.a(_:)", CALL("Lib.a(_:)", N)) ") }\n"
     "body @\"Lib.a(_:)\"" INT_FUNC " { (return " CALL("Lib.b(_:)", N) ") }\n"
     "body @\"Lib.b(_:)\"" INT_FUNC " { (return " CALL("Lib.a(_:)", CALL("Lib.c(_:)", N)) ") }\n"
     "body @\"Lib.c(_:)\"" INT_FUNC " { (return " CALL("Lib.c(_:)", N) ") }\n", true, 7},
    {"closures inside a copied body",
     "public func now(_ f: () -> Int) -> Int\n" SINCE "func a(_ n: Int) -> Int { now { now { n } } }\n",
     START
     "body @\"M.start(_:)\"" INT_FUNC " { (return " CALL("Lib.a(_:)", N) ") }\n"
     "body @\"Lib.a(_:)\"" INT_FUNC " { (return (call ty=\"Swift.Int\" ref=@\"Lib.now(_:)\" func=\"(@noescape () -> Swift.Int) -> Swift.Int\"\n"
     "  (closure ty=\"@noescape () -> Swift.Int\" number=0 params={} captures={(value var=@\"n\" ty=\"Swift.Int\")} {\n"
     "    (return (call ty=\"Swift.Int\" ref=@\"Lib.now(_:)\" func=\"(@noescape () -> Swift.Int) -> Swift.Int\"\n"
     "      (closure ty=\"@noescape () -> Swift.Int\" number=0 params={} captures={(value var=@\"n\" ty=\"Swift.Int\")} { (return " N ") }))) }))) }\n",
     true, 5},
    {"a version check inside a copied body",
     SINCE "func a(_ n: Int) -> Int { if #available(iOS 27, *) { return n } else { return a(n) } }\n",
     START
     "body @\"M.start(_:)\"" INT_FUNC " { (return " CALL("Lib.a(_:)", N) ") }\n"
     "body @\"Lib.a(_:)\"" INT_FUNC " { (if cond=(available ty=\"Swift.Bool\" version=\"27.0.0\") then={(return " N ")} "
     "else={(return " CALL("Lib.a(_:)", N) ")}) }\n", true, 3},
    {"a body that is missing, below one that is there",
     SINCE "func a(_ n: Int) -> Int { b(n) }\n" SINCE "func b(_ n: Int) -> Int\n",
     START
     "body @\"M.start(_:)\"" INT_FUNC " { (return " CALL("Lib.a(_:)", N) ") }\n"
     "body @\"Lib.a(_:)\"" INT_FUNC " { (return " CALL("Lib.b(_:)", N) ") }\n", false, 0},
};

static uint32_t count_made(IrModule *m) {
    uint32_t made = 0;
    for (uint32_t i = 0; i < m->funcs.count; i++) {
        IrFunc *f = m->funcs.items[i];
        if (f->is_declaration) continue;
        made++;
        CHECK(!f->refused && ir_verify_func(m, f) && ir_init_pass(m, f) && ir_verify_func(m, f));
        CHECK(!strstr(f->symbol, "Tw") || f->linkage == IR_SHARED);
    }
    return made;
}

typedef struct Made { bool ok; uint32_t functions; double seconds; } Made;

static Made make_all(OneCx *cx, const char *library, const char *trees, bool counted) {
    const char *why = NULL;
    Made made = {0};
    if (!CHECK(dcl_add_prelude(cx, library, strlen(library), &why))) { fprintf(stderr, "    %s\n", why ? why : "?"); return made; }
    TtFile *file = tt_parse(cx, trees, &why);
    if (!CHECK(file && file->bodies.count)) { fprintf(stderr, "    %s\n", why ? why : "?"); return made; }
    set_interface(cx, file);
    IrModule *m = ir_module_new(cx);
    const TtBody *start = file->bodies.items[0];
    if (!CHECK(lw_body(m, start, (TlFuncRef){.decl = start->decl}))) return made;
    const clock_t from = clock();
    made.ok = rq_run_ir(m);
    made.seconds = (double)(clock() - from) / CLOCKS_PER_SEC;
    made.functions = counted ? count_made(m) : m->funcs.count;
    return made;
}

static void run_case(const Case *c) {
    OneCx *cx = one_test_cx("M");
    const Made made = make_all(cx, one_printf(cx->arena, "%s%s", library_start, c->library), c->trees, c->works);
    const bool right = CHECK(made.ok == c->works) && (!c->works || CHECK(made.functions == c->made));
    if (!right) {
        fprintf(stderr, "    %s: %u functions\n", c->name, made.functions);
        say_refusals(cx, 0);
    }
    if (!c->works) {
        CHECK(!one_clean_since(cx, 0));
        const OneRefusal *last = &cx->refusals.items[cx->refusals.count - 1];
        CHECK(last->why == ONE_WHY_UNKNOWN && last->cap == ONE_CAP_AVAILABILITY && strstr(last->text, "Lib.b") != NULL);
    }
    one_test_cx_free(cx);
}

/* The copy is a body from the interface, so it needs that capability as well as the one for availability. */
static void needs_client_bodies(void) {
    const Case *c = &cases[0];
    OneCx *cx = one_test_cx("M");
    cx->cap_open[ONE_CAP_CLIENT_BODIES] = false;
    CHECK(!make_all(cx, one_printf(cx->arena, "%s%s", library_start, c->library), c->trees, false).ok);
    CHECK(cx->refusals.count && cx->refusals.items[0].why == ONE_WHY_CLOSED && cx->refusals.items[0].cap == ONE_CAP_CLIENT_BODIES);
    one_test_cx_free(cx);
}

/* Hundreds of arguments and results, and a symbol that was declared as always there before. */
static void wide_thunk(void) {
    enum { PARAMS = 300 };
    OneCx *cx = one_test_cx("M");
    OneText text = {.arena = cx->arena};
    one_text(&text, "%s" SINCE "func wide<T>(", library_start);
    for (uint32_t i = 0; i < PARAMS; i++) one_text(&text, "%s_ a%u: %s", i ? ", " : "", i, i % 3 ? "Int" : "T");
    one_text(&text, ") throws -> (Int, T");
    for (uint32_t i = 0; i < PARAMS; i++) one_text(&text, ", (Int, ())");
    one_text(&text, ")\n");
    const char *why = NULL;
    if (!CHECK(dcl_add_prelude(cx, text.items, text.count, &why))) { fprintf(stderr, "    %s\n", why ? why : "?"); return; }
    OneText name = {.arena = cx->arena};
    one_text(&name, "wide(");
    for (uint32_t i = 0; i < PARAMS; i++) one_text(&name, "_:");
    one_text(&name, ")");
    IrModule *m = ir_module_new(cx);
    const Dcl *wide = dcl_find(cx, "Lib", "", name.items, NULL);
    const char *thunk = wide ? sym_back_deploy(cx, wide) : NULL;
    if (CHECK(thunk != NULL)) {
        const IrFunc *there = ir_func(m, sym_func(cx, entry_of(wide)), IR_EXTERNAL, tl_sig_of(cx, entry_of(wide)), wide);
        if (!CHECK(lw_back_deploy_thunk(m, wide, thunk, one_no_loc()))) say_refusals(cx, 0);
        CHECK(count_made(m) == 1 && there && there->linkage == IR_EXTERNAL_WEAK);
        CHECK(there && there->sig->param_count == PARAMS && there->sig->result_count == PARAMS + 2);
    }
    one_test_cx_free(cx);
}

/* f0 calls f1 calls f2 ... */
static double chain(uint32_t length) {
    OneCx *cx = one_test_cx("M");
    OneText library = {.arena = cx->arena}, trees = {.arena = cx->arena};
    one_text(&library, "%s", library_start);
    one_text(&trees, "%s", START "body @\"M.start(_:)\"" INT_FUNC " { (return " CALL("Lib.f0(_:)", N) ") }\n");
    for (uint32_t i = 0; i < length; i++) {
        const char *next = i + 1 < length ? one_printf(cx->arena, CALL("Lib.f%u(_:)", N), i + 1) : N;
        one_text(&library, SINCE "func f%u(_ n: Int) -> Int { n }\n", i);
        one_text(&trees, "body @\"Lib.f%u(_:)\"" INT_FUNC " { (return %s) }\n", i, next);
    }
    const Made made = make_all(cx, library.items, trees.items, false);
    CHECK(made.ok && interface.trees_built == length);
    one_test_cx_free(cx);
    return made.seconds;
}

static void speed(uint32_t length) {
    for (uint32_t part = 4; part; part /= 2) {
        const double seconds = chain(length / part);
        printf("%8u functions: %7.1f ms, %.2f us each\n", length / part, seconds * 1e3, seconds * 1e6 * part / length);
    }
}

int main(int argc, char **argv) {
    if (!can_run()) {
        puts("SKIP queue: waits for sym_link and the lists of dcl.h");
        return 0;
    }
    if (argc > 2 && !strcmp(argv[1], "--speed")) {
        speed((uint32_t)strtoul(argv[2], NULL, 10));
        return check_done("speed");
    }
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) run_case(&cases[i]);
    needs_client_bodies();
    wide_thunk();
    chain(500);
    return check_done("queue");
}
