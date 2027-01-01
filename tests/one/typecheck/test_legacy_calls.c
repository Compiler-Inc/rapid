#include "check.h"
#include "parser.h"
#include "typecheck.h"

static void check_call(unsigned mode, const char *source, unsigned warnings, bool valid) {
    Arena arena;
    arena_init(&arena, 0);
    ParseResult parsed;
    const SourceFile *file = parse_source_file(&arena, source, (uint32_t)strlen(source), &parsed);
    const TcOptions options = {.module_name = "M", .language_mode = mode};
    TcContext *tc = tc_create(&options);
    if (CHECK(tc && !parsed.error_count)) {
        TcResult result;
        tc_check_files(tc, &file, 1, &result);
        CHECK((result.error_count == 0) == valid);
        CHECK(result.warning_count == warnings);
    }
    tc_destroy(tc);
    arena_free(&arena);
}

int main(void) {
    const char *call = "func f<T>(_ x: T) -> T { x }\nfunc use(_ x: Int) -> Int { f<Double>(x) }";
    check_call(5, call, 1, true);
    check_call(6, call, 0, false);
    check_call(5, "func f(_ x: Int) -> Int { x }\nfunc use() -> Int { f<Double>(2) }", 1, true);
    check_call(5, "func f<T>(_ x: T) -> T { x }\nfunc use() -> Int { f<Missing>(2) }", 1, false);
    check_call(5, "func f(_ x: Int) -> Int { x }\nfunc f(_ x: Int) -> String { \"a\" }\n"
                  "func use() { _ = f<Int>(2) }", 0, false);
    check_call(5, "struct Box<T> { let x: T }\nfunc use() -> Box<Double> { Box<Double>(x: 2) }", 0, true);
    const char *ambiguous = "func f<T>(_ x: T) -> T { x }\nfunc f<U>(_ x: U) -> Int { 0 }\n"
                            "func use() -> (Int) -> Int { f }";
    check_call(5, ambiguous, 0, false);
    check_call(6, ambiguous, 0, false);
    check_call(6, "func f<T>(_ x: T) -> T { x }\nfunc f(_ x: Int) -> Int { x + 1 }\n"
                  "func use() -> (Int) -> Int { f }", 0, true);
    const char *shadow = "typealias Items<T> = Array<T>\n"
                         "func use() { let Items = Array<Int>.self; _ = Items<Double>() }";
    check_call(5, shadow, 0, false);
    check_call(6, shadow, 0, false);
    check_call(6, "let Items = Array<Int>.self\n"
                  "func use() { typealias Items<T> = Array<T>; _ = Items<Double>() }", 0, true);
    const char *reference = "func f<T>(_ x: T) -> T { x }\nfunc use() -> (Int) -> Int { f<Double> }";
    check_call(5, reference, 1, true);
    check_call(6, reference, 0, false);
    check_call(5, "func f<T>(_ x: T) -> T { x }\nfunc use() -> (Int) -> Int { f<Missing> }", 1, false);
    const char *initializer = "struct Item { init<T>(_ x: T) {} }\nfunc use() -> Item { Item.init<Double>(2) }";
    check_call(5, initializer, 1, true);
    check_call(6, initializer, 0, false);
    return check_done("type arguments on calls");
}
