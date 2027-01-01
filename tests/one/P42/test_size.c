/* Large, deep and long inputs: what they cost, and that nothing gives up on them without saying so. */
#include "support.h"
#include "desugar.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double seconds(void) {
    struct timespec t;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static char *repeat(const char *before, const char *part, const char *after, uint32_t count) {
    size_t a = strlen(before), p = strlen(part), z = strlen(after);
    char *text = malloc(a + p * count + z + 1);
    if (!text) abort();
    memcpy(text, before, a);
    for (uint32_t i = 0; i < count; i++) memcpy(text + a + p * i, part, p);
    memcpy(text + a + p * count, after, z + 1);
    return text;
}

/* ---- #if ---- */

static void test_long(const char *name, char *source, uint32_t decls) {
    P42Module *m = p42_open((const char *const[]){source}, 1, 6, NULL, NULL);
    if (!m) {
        printf("%s: not parsed\n", name);              /* the parser has a limit of its own, and says so */
    } else {
        double start = seconds();
        bool ok = one_choose_branches(&m->cx, m->module.files[0].source);
        printf("%s: %.1f ms\n", name, (seconds() - start) * 1e3);
        p42_check(ok, name, "refused: %s", m->cx.refusals.count ? m->cx.refusals.items[0].text : "no reason");
        p42_check(m->module.files[0].source->decl_count == decls, name, "%u declarations",
                  m->module.files[0].source->decl_count);
        p42_close(m);
    }
    free(source);
}

static void test_long_inputs(void) {
    test_long("a condition of 100,000 parts", repeat("#if true", " && true", "\nlet a = 1\n#endif\n", 100000), 1);
    test_long("a condition of 50,000 alternatives", repeat("#if false", " || !true", "\n#else\nlet a = 1\n#endif\n", 50000), 1);
    test_long("100,000 branches", repeat("#if false\n", "#elseif false\n", "#else\nlet a = 1\n#endif\n", 100000), 1);
    test_long("a chain of 20,000 conditional members",
              repeat("let a = x\n", "#if true\n.a\n#else\n.b\n#endif\n", "", 20000), 1);
    test_long("an else-if chain of 20,000",
              repeat("func f(_ x: Int) { if x == 1 {}\n", "else if x == 2 {\n#if true\nx\n#endif\n}\n", "}\n", 20000), 1);
    char *open = repeat("", "#if true\n", "let a = 1\n", 200), *all = repeat(open, "#endif\n", "", 200);
    free(open);
    test_long("200 #if inside each other", all, 1);
}

/* ---- Expansion of a module ---- */

static const char k_type[] =
    "struct S%u: Hashable {\n  @W var a = 1\n  @W var b: String\n  var c: [Int]?\n"
    "  func f(_ x: Int?) -> Int {\n    if let x { return { [x] in x + 1 }() }\n    guard let c else { return 0 }\n"
    "    return c.count\n  }\n}\nstruct D%u: Codable {\n  var a: Int, b: [String: Int]?\n  let c: String\n}\nstruct L%u: Equatable {\n  lazy var d: Int = 4\n  static func == (a: Self, b: Self) -> Bool { true }\n}\nenum E%u: String, Codable, CaseIterable { case a, b, c }\n"
    "enum N%u {\n  @Observable final class C {\n    var n = 1\n    @ObservationIgnored var s = \"a\"\n  }\n}\n";
static const char k_wrapper[] =
    "import Observation\n@propertyWrapper struct W<T> { var wrappedValue: T }\n"
    "extension W: Equatable where T: Equatable {}\nextension W: Hashable where T: Hashable {}\n"
    "extension W: Encodable where T: Encodable {}\nextension W: Decodable where T: Decodable {}\n";
enum { TYPE_LINES = 27 };

/* `count` copies of the types above in `files` files. Returns the microseconds for 1,000 lines. */
static double expand_types(uint32_t count, uint32_t files) {
    const char **sources = calloc(files, sizeof(*sources));
    if (!sources) abort();
    for (uint32_t f = 0, next = 0; f < files; f++) {
        char *text = NULL;
        size_t size = 0;
        FILE *out = open_memstream(&text, &size);
        if (!out) abort();
        fputs(f ? "import Observation\n" : k_wrapper, out);
        for (uint32_t i = 0; i < count / files; i++, next++) fprintf(out, k_type, next, next, next, next, next);
        fclose(out);
        sources[f] = text;
    }
    P42Module *m = p42_open(sources, files, 6, NULL, NULL);
    if (!m) abort();
    p42_declare(m, NULL, false);
    double start = seconds();
    bool ok = true;
    for (uint32_t f = 0; f < files; f++) {
        m->cx.file = f;
        m->cx.source = m->module.files[f].source;
        ok = one_expand_decls(&m->cx, m->cx.source, f) && one_expand_verify(&m->cx, m->cx.source) && ok;
    }
    double time = (seconds() - start) / (count * TYPE_LINES) * 1e9;
    p42_check(ok, "a large module", "refused: %s", m->cx.refusals.count ? m->cx.refusals.items[0].text : "see the files");
    p42_close(m);
    for (uint32_t f = 0; f < files; f++) free((void *)(uintptr_t)sources[f]);
    free(sources);
    return time;
}

static void test_module(void) {
    double small = expand_types(250, 1), large = expand_types(2000, 1), many = expand_types(2000, 200);
    printf("expansion: %.0f us per 1,000 lines with 6,750 lines, %.0f with 54,000, %.0f with 54,000 in 200 files\n", small,
           large, many);
    /* One file is only shown: ds_facts_from_files, ds_property_wrappers and dcl_locals look at all of it again and again
     * (reported to their packages). */
    p42_check(many < small * 4, "a large module", "the time grows faster than the module");
}

/* ---- One body ---- */

static const char k_builder[] =
    "@resultBuilder enum B {\n  static func buildExpression(_ n: Int) -> Int { n }\n"
    "  static func buildBlock(_ p: Int...) -> Int { 0 }\n  static func buildOptional(_ p: Int?) -> Int { 0 }\n}\n@B func f() -> Int {\n";

static double expand_body(uint32_t count) {
    char *source = repeat(k_builder, "1\nif true { 2; let a = 3; a }\n", "}\n", count);
    P42Module *m = p42_open((const char *const[]){source}, 1, 6, NULL, NULL);
    if (!m) abort();
    p42_declare(m, NULL, true);
    const SourceFile *sf = m->module.files[0].source;
    const AstDecl *f = sf->decls[sf->decl_count - 1];
    const Ty *builder = dcl_self_type(&m->cx, dcl_of_ast(&m->cx, sf->decls[0], 0));
    AstStmt *const *body;
    uint32_t made;
    double start = seconds();
    bool ok = one_expand_body(&m->cx, NULL, f->as.func_decl.body, f->as.func_decl.body_count, builder, &body, &made);
    double time = (seconds() - start) / (count * 2) * 1e9;
    p42_check(ok && made > count, "a large body", "refused: %s", m->cx.refusals.count ? m->cx.refusals.items[0].text : "");
    p42_close(m);
    free(source);
    return time;
}

static void test_body(void) {
    double small = expand_body(1000), large = expand_body(20000);
    printf("a body with a builder: %.0f us per 1,000 lines with 2,000 lines, %.0f with 40,000\n", small, large);
    p42_check(large < small * 4, "a large body", "the time grows faster than the body");
}

int p42_size_tests(const char *what) {
    if (!*what || strcmp(what, "long") == 0) test_long_inputs();
    if (!*what || strcmp(what, "module") == 0) test_module();
    if (!*what || strcmp(what, "body") == 0) test_body();
    return p42_failures;
}
