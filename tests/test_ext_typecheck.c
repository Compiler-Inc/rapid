/*
 * Exercise the public type-checker API on parsed Swift expressions.
 * Build with compiler/{arena,ast,lexer,parser,typecheck}.c and
 * sdk/{rapidmod,sdk_swift,sdk_swift_v2}.c.
 */
#include "../compiler/parser.h"
#include "../compiler/typecheck.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    Arena arena;
    SourceFile *file;
    TcContext *ctx;
    TcResult result;
} Fixture;

static unsigned checks, failures;
static const char *test_name;

#define CHECK(condition) do { \
    ++checks; \
    if (!(condition)) { \
        fprintf(stderr, "%s, line %d: %s\n", test_name, __LINE__, #condition); \
        ++failures; \
    } \
} while (0)

static void finish(Fixture *f) {
    if (f->ctx) tc_destroy(f->ctx);
    arena_free(&f->arena);
}

static bool check_source(Fixture *f, const char *name, const char *source, bool valid) {
    test_name = name;
    memset(f, 0, sizeof(*f));
    arena_init(&f->arena, 65536);
    ParseResult pr = {0};
    f->file = parse_source_file(&f->arena, source, (uint32_t)strlen(source), &pr);
    if (!f->file || !pr.ok) {
        fprintf(stderr, "%s: parser failed at %u:%u: %s\n", name,
                pr.first_error.loc.line, pr.first_error.loc.col,
                pr.first_error.msg ? pr.first_error.msg : "unknown error");
        ++failures;
        finish(f);
        return false;
    }
    f->ctx = tc_create(NULL);
    bool ok = tc_check_file(f->ctx, f->file, &f->result);
    CHECK(ok == valid && f->result.ok == valid && (f->result.error_count == 0) == valid);
    if (ok != valid) {
        tc_print_diags(f->ctx, stderr);
        finish(f);
        return false;
    }
    return true;
}

static const AstExpr *binding(const Fixture *f, const char *name) {
    for (uint32_t i = 0; i < f->file->decl_count; ++i) {
        const AstDecl *d = f->file->decls[i];
        if (d->kind != DECL_LET && d->kind != DECL_VAR) continue;
        for (uint32_t j = 0; j < d->as.var_decl.binding_count; ++j) {
            const AstPatternBinding *b = &d->as.var_decl.bindings[j];
            if (b->pattern && b->pattern->kind == PAT_IDENT &&
                sv_eq_cstr(b->pattern->as.ident.name, name)) return b->init;
        }
    }
    fprintf(stderr, "%s: missing initializer for %s\n", test_name, name);
    ++failures;
    return NULL;
}

static void type_is(const Fixture *f, const TcType *type, const char *expected) {
    char actual[128] = "<absent>";
    if (type) tc_format_type(f->ctx, type, actual, sizeof(actual));
    ++checks;
    if (strcmp(actual, expected) != 0) {
        fprintf(stderr, "%s: expected '%s', got '%s'\n", test_name, expected, actual);
        ++failures;
    }
}

static const AstExpr *typed(const Fixture *f, const char *name, const char *expected) {
    const AstExpr *e = binding(f, name);
    type_is(f, tc_expr_type(f->ctx, e), expected);
    type_is(f, tc_lookup_global_type(f->ctx, name), expected);
    return e;
}

static const TcCallResolution *call_is(const Fixture *f, const AstExpr *e,
                                       const AstDecl *decl, const char *result) {
    const TcCallResolution *call = tc_resolved_call(f->ctx, e);
    CHECK(call && call->declaration == decl);
    CHECK(decl && tc_resolved_overload(f->ctx, e) == decl);
    if (call) type_is(f, call->result_type, result);
    return call;
}

static void binding_is(const Fixture *f, const AstExpr *e, uint32_t index,
                       const char *name, const char *type) {
    uint32_t count = 0;
    const TcGenericBinding *bindings = tc_generic_substitutions(f->ctx, e, &count);
    const TcCallResolution *call = tc_resolved_call(f->ctx, e);
    CHECK(call && call->substitutions == bindings && call->substitution_count == count);
    CHECK(bindings && index < count);
    if (bindings && index < count) {
        CHECK(sv_eq_cstr(bindings[index].name, name));
        type_is(f, bindings[index].type, type);
    }
}

static const AstExpr *trailing(const Fixture *f, const AstExpr *call, const char *signature) {
    CHECK(call && call->kind == EXPR_CALL && call->as.call.trailer_count == 1);
    if (!call || call->kind != EXPR_CALL || call->as.call.trailer_count != 1) return NULL;
    const AstExpr *e = call->as.call.trailers[0].closure;
    TcType *ty = tc_inferred_closure(f->ctx, e);
    CHECK(ty && ty->kind == TC_TY_FUNC);
    type_is(f, ty, signature);
    return e;
}

static void test_overloads(void) {
    Fixture f;
    if (!check_source(&f, "result, label and default argument constraints",
        "func read(_ n: Int) -> String { return \"text\" }\n"
        "func read(_ n: Int) -> Int { return n }\n"
        "func render(_ n: Int, digits: Int = 2, title: String) -> String { return title }\n"
        "func render(_ n: Int, unit: String) -> Int { return n }\n"
        "func render(_ n: Int) -> Bool { return true }\n"
        "let a: Int = read(7)\n"
        "let b: String = read(8)\n"
        "let c = render(9, title: b)\n"
        "let d = render(1, unit: b)\n"
        "let e = render(2)\n", true)) return;
    const AstExpr *a = typed(&f, "a", "Int");
    call_is(&f, a, f.file->decls[1], "Int");
    call_is(&f, typed(&f, "b", "String"), f.file->decls[0], "String");
    const TcCallResolution *c = call_is(&f, typed(&f, "c", "String"), f.file->decls[2], "String");
    CHECK(c && c->parameter_count == 3 && c->argument_count == 2 &&
          c->argument_to_parameter && c->argument_to_parameter[0] == 0 &&
          c->argument_to_parameter[1] == 2);
    call_is(&f, typed(&f, "d", "Int"), f.file->decls[3], "Int");
    call_is(&f, typed(&f, "e", "Bool"), f.file->decls[4], "Bool");
    CHECK(!tc_inferred_closure(f.ctx, a));
    CHECK(f.result.overload_resolutions >= 5);
    finish(&f);
}

static void test_chain(void) {
    Fixture f;
    if (!check_source(&f, "higher-order chain",
        "let raw: [String] = [\"3\", \"7\"]\n"
        "let result = raw.compactMap { Int($0) }.filter { n in n > 0 }"
        ".flatMap { [$0, $0] }.sorted { $0 < $1 }.map { String($0) }"
        ".reduce(0) { total, text in total + text.count }\n", true)) return;
    /* Walk backwards through the chain and inspect every intermediate type. */
    static const struct { const char *name, *signature, *result; } steps[] = {
        {"reduce",     "(Int, String) -> Int", "Int"},
        {"map",        "(Int) -> String",      "[String]"},
        {"sorted",     "(Int, Int) -> Bool",   "[Int]"},
        {"flatMap",    "(Int) -> [Int]",       "[Int]"},
        {"filter",     "(Int) -> Bool",        "[Int]"},
        {"compactMap", "(String) -> Int?",     "[Int]"}
    };
    const AstExpr *e = typed(&f, "result", "Int");
    for (unsigned i = 0; i < sizeof(steps) / sizeof(steps[0]); ++i) {
        if (!trailing(&f, e, steps[i].signature)) break;
        type_is(&f, tc_expr_type(f.ctx, e), steps[i].result);
        const TcCallResolution *call = tc_resolved_call(f.ctx, e);
        CHECK(call && call->argument_count == (i == 0 ? 2u : 1u));
        const AstExpr *member = e->as.call.callee;
        CHECK(member && member->kind == EXPR_MEMBER);
        if (!member || member->kind != EXPR_MEMBER) break;
        CHECK(sv_eq_cstr(member->as.member.member.name, steps[i].name));
        e = member->as.member.base;
    }
    type_is(&f, tc_expr_type(f.ctx, e), "[String]");
    finish(&f);
}

static void test_closures(void) {
    Fixture f;
    if (!check_source(&f, "closure-directed overloads",
        "func choose(_ f: (String) -> Int) -> Bool { return true }\n"
        "func choose(_ f: (Int) -> Int) -> Bool { return false }\n"
        "func apply<T, U>(_ x: T, times: Int = 1, using f: (T) -> U) -> U { return f(x) }\n"
        "enum Event { case idle, count(Int) }\n"
        "let chosen = choose { $0.count }\n"
        "let event: Event = apply(7) { .count($0) }\n"
        "let listener: (Int) -> Event = { n in .count(n) }\n", true)) return;
    const AstExpr *choice = typed(&f, "chosen", "Bool");
    call_is(&f, choice, f.file->decls[0], "Bool");
    trailing(&f, choice, "(String) -> Int");
    const AstExpr *e = typed(&f, "event", "Event");
    const TcCallResolution *call = call_is(&f, e, f.file->decls[2], "Event");
    CHECK(call && call->substitution_count == 2 && call->argument_count == 2 &&
          call->argument_to_parameter && call->argument_to_parameter[1] == 2);
    binding_is(&f, e, 0, "T", "Int");
    binding_is(&f, e, 1, "U", "Event");
    trailing(&f, e, "(Int) -> Event");
    const AstExpr *listener = typed(&f, "listener", "(Int) -> Event");
    type_is(&f, tc_inferred_closure(f.ctx, listener), "(Int) -> Event");
    CHECK(!tc_resolved_call(f.ctx, listener));
    finish(&f);
}

static void test_nested(void) {
    Fixture f;
    if (!check_source(&f, "nested closures and propagation through a chain",
        "enum Hue { case red, blue }\n"
        "let picks: [Hue] = [1, 2].map { _ in .red }.filter { _ in true }.sorted { _, _ in false }\n"
        "let joined = [1, 2].map { a in [a].map { $0 + 1 }.first! }\n"
        "let sum = [1, 2].reduce(into: 0) { $0 += $1 }\n", true)) return;
    trailing(&f, typed(&f, "picks", "[Hue]"), "(Hue, Hue) -> Bool");
    trailing(&f, typed(&f, "joined", "[Int]"), "(Int) -> Int");
    trailing(&f, typed(&f, "sum", "Int"), "(inout Int, Int) -> Void");
    finish(&f);
}

static void test_members(void) {
    Fixture f;
    if (!check_source(&f, "contextual members and static factories",
        "enum Mode { case empty, item(Int) }\n"
        "struct Count {\n"
        "  let n: Int\n"
        "  static let zero = Count(n: 0)\n"
        "  static func amount(_ n: Int) -> Count { return Count(n: n) }\n"
        "}\n"
        "func pass(_ value: Mode) -> Mode { return value }\n"
        "let empty: Mode = .empty\n"
        "let full = pass(.item(2))\n"
        "let zero: Count = .zero\n"
        "let many: Count = .amount(7)\n", true)) return;
    typed(&f, "empty", "Mode");
    typed(&f, "full", "Mode");
    typed(&f, "zero", "Count");
    const AstExpr *many = typed(&f, "many", "Count");
    const AstDecl *count = f.file->decls[1];
    CHECK(count->kind == DECL_STRUCT && count->as.type_decl.member_count == 3);
    if (count->kind == DECL_STRUCT && count->as.type_decl.member_count == 3)
        call_is(&f, many, count->as.type_decl.members[2], "Count");
    CHECK(f.result.dot_resolutions >= 4);
    finish(&f);

    if (!check_source(&f, "contextual protocol member",
        "protocol Style {}\n"
        "struct Solid: Style { let n: Int }\n"
        "extension Style where Self == Solid {\n"
        "  static func solid(_ n: Int) -> Solid { return Solid(n: n) }\n"
        "}\n"
        "func select<S: Style>(_ style: S) -> S { return style }\n"
        "let selected = select(.solid(4))\n", true)) return;
    const AstExpr *selected = typed(&f, "selected", "Solid");
    binding_is(&f, selected, 0, "S", "Solid");
    finish(&f);
}

static void test_generics(void) {
    Fixture f;
    if (!check_source(&f, "receiver and method substitutions",
        "struct Holder<T> {\n"
        "  let value: T\n"
        "  func pair<U>(_ other: U) -> (T, U) { return (value, other) }\n"
        "}\n"
        "let holder = Holder(value: 42)\n"
        "let first = holder.pair(\"text\")\n"
        "let second = holder.pair(false)\n", true)) return;
    const AstExpr *a = typed(&f, "first", "(Int, String)");
    const AstExpr *b = typed(&f, "second", "(Int, Bool)");
    binding_is(&f, a, 0, "T", "Int");
    binding_is(&f, a, 1, "U", "String");
    binding_is(&f, b, 0, "T", "Int");
    binding_is(&f, b, 1, "U", "Bool");
    CHECK(tc_resolved_overload(f.ctx, a) &&
          tc_resolved_overload(f.ctx, a) == tc_resolved_overload(f.ctx, b));
    finish(&f);
}

#define SOURCE_TYPES \
    "protocol Source { associatedtype Item }\n" \
    "struct Numbers: Source { typealias Item = Int }\n" \
    "struct Words: Source { typealias Item = String }\n"
#define ONLY_NUMBERS \
    "func accept<S: Source>(_ source: S) -> Bool where S.Item == Int { return true }\n"

static void test_requirements(void) {
    Fixture f;
    if (!check_source(&f, "associated type projection and same type requirement",
        SOURCE_TYPES ONLY_NUMBERS
        "func element<S: Source>(_ source: S) -> S.Item { fatalError() }\n"
        "let number = element(Numbers())\n"
        "let word = element(Words())\n"
        "let accepted = accept(Numbers())\n", true)) return;
    binding_is(&f, typed(&f, "number", "Int"), 0, "S", "Numbers");
    binding_is(&f, typed(&f, "word", "String"), 0, "S", "Words");
    binding_is(&f, typed(&f, "accepted", "Bool"), 0, "S", "Numbers");
    finish(&f);
}

static void test_constrained_overloads(void) {
    Fixture f;
    if (!check_source(&f, "specialization and member requirements",
        "func rank<T>(_ x: T) -> String { \"fallback\" }\n"
        "func rank<T: Comparable>(_ x: T) -> String { \"comparable\" }\n"
        "protocol Feed { associatedtype Item; var item: Item { get } }\n"
        "struct Bag<T>: Feed { let item: T }\n"
        "func extract<F>(_ f: F) -> F.Item where F: Feed { f.item }\n"
        "func get<S: Sequence>(_ s: S, _ x: S.Element) -> S.Element where S.Element: Equatable { x }\n"
        "let preferred = rank(1)\n"
        "let fallback = rank(true)\n"
        "let item = extract(Bag(item: 3))\n"
        "let element = get([1, 2], 3)\n", true)) return;
    call_is(&f, typed(&f, "preferred", "String"), f.file->decls[1], "String");
    call_is(&f, typed(&f, "fallback", "String"), f.file->decls[0], "String");
    typed(&f, "item", "Int");
    typed(&f, "element", "Int");
    finish(&f);

    if (check_source(&f, "forwarding requires a bound",
        "func needs<T: Hashable>(_ x: T) -> T { x }\n"
        "func forward<U>(_ x: U) -> U { needs(x) }\n", false)) finish(&f);
}

static void test_rejections(void) {
    /* Require a diagnostic at the use site for every invalid expression. */
    static const struct { const char *name, *text; } cases[] = {
        {"missing label", "func f(x: Int) -> Int { return x }\nlet bad = f(1)\n"},
        {"wrong arity", "func f(_ x: Int) -> Int { return x }\nlet bad = f(1, 2)\n"},
        {"missing required argument",
         "func f(x: Int = 0, y: Int) -> Int { return x }\nlet bad = f(x: 3)\n"},
        {"ambiguous call",
         "func f() -> Int { return 1 }\nfunc f() -> String { return \"\" }\nlet bad = f()\n"},
        {"incompatible arguments",
         "func same<T>(_ x: T, _ y: T) -> T { return x }\nlet bad = same(true, \"text\")\n"},
        {"generic constraint",
         "protocol Marker {}\nstruct Plain {}\n"
         "func f<T: Marker>(_ x: T) -> T { return x }\nlet bad = f(Plain())\n"},
        {"where conformance",
         "protocol Marker {}\nstruct Plain {}\n"
         "func f<T>(_ x: T) -> T where T: Marker { return x }\nlet bad = f(Plain())\n"},
        {"where same type", SOURCE_TYPES ONLY_NUMBERS "let bad = accept(Words())\n"},
        {"associated element mismatch",
         "func echo<S: Sequence>(_ s: S, _ x: S.Element) -> S.Element { x }\n"
         "let values = [1, 2]\nlet bad = echo(values, \"oops\")\n"},
        {"constrained property",
         "struct Hold<T> { let item: T }\n"
         "extension Hold where T == Int { var doubled: Int { 1 } }\n"
         "let bad = Hold(item: \"bad\").doubled\n"},
        {"missing member", "enum Event { case idle }\nlet bad: Event = .absent\n"},
        {"wrong payload", "enum Event { case count(Int) }\nlet bad: Event = .count(false)\n"},
        {"unbound member", "let bad = .unknown\n"},
        {"closure arity", "let bad = [1, 2].map { $0 + $1 }\n"},
        {"closure parameter", "let bad = [1, 2].map { (x: String) in x }\n"},
        {"closure result", "let bad = [1, 2].filter { $0 + 1 }\n"},
        {"sort comparator", "let bad = [1, 2].sorted { $0 + $1 }\n"}
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        Fixture f;
        if (!check_source(&f, cases[i].name, cases[i].text, false)) continue;
        const AstExpr *bad = binding(&f, "bad");
        bool found = false;
        for (uint32_t j = 0; j < tc_diag_count(f.ctx); ++j) {
            const TcDiag *d = tc_diag_at(f.ctx, j);
            if (d && d->severity == TC_DIAG_ERROR && bad && d->line == bad->loc.line) found = true;
        }
        CHECK(found);
        CHECK(!tc_resolved_call(f.ctx, bad));
        finish(&f);
    }
}

/* A deinit is no member that anybody can name, and yet its body is checked like one. */
static void test_deinit(void) {
    Fixture f;
    if (check_source(&f, "deinit", "class Tag<T> { let n: T\n    init(_ n: T) { self.n = n }\n    deinit { let kept: T = n; _ = kept } }\n", true)) finish(&f);
    if (!check_source(&f, "mistake in a deinit", "final class Tag { let n = 1\n    deinit { let bad: String = n } }\n", false)) return;
    const TcDiag *d = tc_diag_count(f.ctx) ? tc_diag_at(f.ctx, 0) : NULL;
    CHECK(d && d->severity == TC_DIAG_ERROR && d->line == 2);
    finish(&f);
}

static void test_struct_inits(void) {
    Fixture f;
    static const char *const good =
        "struct Board { var cells = 1; private var last = 3\n"
        "    static func all() -> Board { Board(cells: 1, last: 2) } }\n"
        "struct Half { var n: Int; private var last = 3 }\n"
        "struct Closed { var n = 1; fileprivate var m: Int }\n"
        "let a = Board(), b = Board(cells: 2), c = Half(n: 1), d = Closed(m: 1), e = Closed(n: 1, m: 2)\n";
    if (check_source(&f, "inits that nobody wrote", good, true)) finish(&f);
    if (check_source(&f, "a property that has to be given", "struct Half { var n: Int; private var last = 3 }\nlet h = Half()\n", false))
        finish(&f);
}

static void test_builder_requirements(void) {
    Fixture f;
#define BUILT_NUMBER \
    "@resultBuilder enum collect { static func buildBlock(_ n: Int) -> String { \"done\" } }\n" \
    "protocol Render { @collect func text(x: Int) -> String }\n"
    if (check_source(&f, "builder follows the conformance through protocol refinements",
        BUILT_NUMBER
        "protocol P1: Render {}\nprotocol P2: P1 {}\nprotocol P3: P2 {}\nprotocol P4: P3 {}\n"
        "protocol P5: P4 {}\nprotocol P6: P5 {}\nprotocol P7: P6 {}\nprotocol P8: P7 {}\n"
        "struct Row {}\nextension Row: P8 { func text(x: Int) -> String { x } }\n", true)) finish(&f);
    if (check_source(&f, "unrelated overload has no builder",
        BUILT_NUMBER
        "struct Row: Render { func text(x: Int) -> String { x }\n"
        "    func text(y: Int) -> String { y } }\n", false)) finish(&f);
    if (check_source(&f, "a conformance in another declaration supplies no builder",
        BUILT_NUMBER
        "struct Row: Render {}\nextension Row { func text(x: Int) -> String { x } }\n", false)) finish(&f);
    if (check_source(&f, "a nested declaration cannot hide the protocol in the inheritance clause",
        BUILT_NUMBER
        "struct Row: Render { enum Render {}\nfunc text(x: Int) -> String { x } }\n"
        "struct More { enum Render {} }\nextension More: Render { func text(x: Int) -> String { x } }\n", true)) finish(&f);
    if (check_source(&f, "a missing library declaration cannot hide an unrelated type error",
        "struct Row: Identifiable { var id: Int { 1 }\nfunc bad() -> Int { false } }\n", false)) finish(&f);
    if (check_source(&f, "two different builders on the same requirement are ambiguous",
        "@resultBuilder enum A { static func buildBlock(_ n: Int) -> Int { n + 1 } }\n"
        "@resultBuilder enum B { static func buildBlock(_ n: Int) -> Int { n + 2 } }\n"
        "protocol P { @A func number() -> Int }\nprotocol Q { @B func number() -> Int }\n"
        "struct Row: P, Q { func number() -> Int { 1 } }\n", false)) finish(&f);
#undef BUILT_NUMBER
}

static void test_query_cache(void) {
    /* Grow the expression index repeatedly, then revisit early and late calls. */
    enum { COUNT = 192 };
    char source[COUNT * 48 + 128] = "func echo<T>(_ x: T) -> T { return x }\n";
    size_t len = strlen(source);
    for (unsigned i = 0; i < COUNT; ++i) {
        int n = snprintf(source + len, sizeof(source) - len, "let value%u = echo(%s)\n",
                         i, i % 2 ? "true" : "\"ok\"");
        if (n < 0 || (size_t)n >= sizeof(source) - len) abort();
        len += (size_t)n;
    }
    Fixture f;
    if (!check_source(&f, "query cache growth", source, true)) return;
    const AstExpr *a = typed(&f, "value0", "String");
    const AstExpr *b = typed(&f, "value191", "Bool");
    const TcCallResolution *first = call_is(&f, a, f.file->decls[0], "String");
    const TcCallResolution *last = call_is(&f, b, f.file->decls[0], "Bool");
    CHECK(first != last);
    binding_is(&f, a, 0, "T", "String");
    binding_is(&f, b, 0, "T", "Bool");
    uint32_t before = tc_diag_count(f.ctx);
    bool stable = f.file->decl_count == COUNT + 1;
    for (unsigned i = 0; stable && i < COUNT; ++i) {
        const AstDecl *d = f.file->decls[i + 1];
        if (d->kind != DECL_LET || d->as.var_decl.binding_count != 1) {
            stable = false;
            break;
        }
        const AstExpr *e = d->as.var_decl.bindings[0].init;
        const TcCallResolution *call = tc_resolved_call(f.ctx, e);
        const TcType *result = call ? tc_resolve(f.ctx, call->result_type) : NULL;
        stable = result && result->kind == TC_TY_PRIM &&
                 result->as.prim == (i % 2 ? TC_PRIM_BOOL : TC_PRIM_STRING) &&
                 call->declaration == f.file->decls[0] && call == tc_resolved_call(f.ctx, e);
    }
    CHECK(stable);
    AstExpr other = {0};
    uint32_t count = 99;
    CHECK(!tc_generic_substitutions(f.ctx, &other, &count) && count == 0);
    CHECK(!tc_resolved_overload(f.ctx, &other) && !tc_inferred_closure(f.ctx, &other));
    CHECK(!tc_resolved_call(f.ctx, NULL) && !tc_resolved_call(NULL, a));
    CHECK(tc_diag_count(f.ctx) == before);
    finish(&f);
}

int main(void) {
    test_overloads();
    test_chain();
    test_closures();
    test_nested();
    test_members();
    test_generics();
    test_requirements();
    test_constrained_overloads();
    test_rejections();
    test_query_cache();
    test_deinit();
    test_struct_inits();
    test_builder_requirements();
    printf("type inference: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
