/*
 * test_errors.c: literals that do not fit the type they are for, and raw values that are not unique. Each error, its place
 * and its words are those of the stock compiler 6.4.4 (the first one, where stock says several).
 */
#include "../P01/check.h"
#include "parser.h"
#include "sdk_image.h"
#include "typecheck.h"

#include <stdlib.h>

static const struct { const char *source, *error; } programs[] = {
    {"let c: Character = \"a\"\nlet s: Unicode.Scalar = \"a\"\nlet t: String = \"ab\"\n", NULL},
    {"let c: Character = \"\\u{1F1E9}\\u{1F1EA}\"\nlet d: Character = \"e\\u{301}\"\nlet e: Character = \"\\r\\n\"\n", NULL},
    {"let c: Character = \"\"\n", "1:20: cannot convert value of type 'String' to specified type 'Character'"},
    {"let c: Character = \"ab\"\n", "1:20: cannot convert value of type 'String' to specified type 'Character'"},
    {"let c: Character = #\"ab\"#\n", "1:20: cannot convert value of type 'String' to specified type 'Character'"},
    {"let c: Character = \"\\u{e9}\\u{41}\"\n", "1:20: cannot convert value of type 'String' to specified type 'Character'"},
    {"func f(_ c: Character) -> Int { switch c { case \"ab\": 1; default: 0 } }\n",
     "1:49: expression pattern of type 'String' cannot match values of type 'Character'"},
    {"enum E: Character { case a = \"ab\" }\n", "1:30: cannot convert value of type 'String' to raw type 'Character'"},
    {"enum E: Character { case a = \"a\", b = \"b\" }\n", NULL},
    {"enum E: String { case a = \"A\", b = \"\\u{41}\" }\n", "1:36: raw value for enum case is not unique"},
    {"enum E: String { case a = \"\\u{e9}\", b = \"e\\u{301}\" }\n", NULL},
    {"struct I: StringInterpolationProtocol { init(literalCapacity: Int, interpolationCount: Int) {}\n"
     "    mutating func appendLiteral(_ s: String) {} }\n",
     "1:8: type conforming to 'StringInterpolationProtocol' does not implement a valid 'appendInterpolation' method"},
    {"struct I: StringInterpolationProtocol { init(literalCapacity: Int, interpolationCount: Int) {}\n"
     "    mutating func appendLiteral(_ s: String) {}\n    mutating func appendInterpolation(_ i: Int) {} }\n", NULL},
    {"struct I: StringInterpolationProtocol { init(literalCapacity: Int, interpolationCount: Int) {} ; func appendLiteral(_ s: String) {}\n"
     " static func appendInterpolation(_ x: Int) {} }\n",
     "1:8: type conforming to 'StringInterpolationProtocol' does not implement a valid 'appendInterpolation' method"},
    {"struct I: StringInterpolationProtocol { init(literalCapacity: Int, interpolationCount: Int) {} ; func appendLiteral(_ s: String) {}\n"
     " func appendInterpolation(_ x: Int) -> Int { 1 } }\n",
     "1:8: type conforming to 'StringInterpolationProtocol' does not implement a valid 'appendInterpolation' method"},
    {"struct I: StringInterpolationProtocol { init(literalCapacity: Int, interpolationCount: Int) {} ; func appendLiteral(_ s: String) {}\n"
     " @discardableResult func appendInterpolation(_ x: Int) -> Int { 1 } }\n",
     NULL},
    {"struct I: StringInterpolationProtocol { init(literalCapacity: Int, interpolationCount: Int) {} ; func appendLiteral(_ s: String) {}\n"
     " private func appendInterpolation(_ x: Int) { } }\n",
     "1:8: type conforming to 'StringInterpolationProtocol' does not implement a valid 'appendInterpolation' method"},
    {"struct I: StringInterpolationProtocol { init(literalCapacity: Int, interpolationCount: Int) {} ; func appendLiteral(_ s: String) {} }\n"
     "extension I { func appendInterpolation(_ x: Int) {} }\n",
     NULL},
    {"struct I: StringInterpolationProtocol { init(literalCapacity: Int, interpolationCount: Int) {} ; func appendLiteral(_ s: String) {}\n"
     " var appendInterpolation: Int { 1 } }\n",
     "1:8: type conforming to 'StringInterpolationProtocol' does not implement a valid 'appendInterpolation' method"},
    {"struct I: StringInterpolationProtocol { init(literalCapacity: Int, interpolationCount: Int) {} ; func appendLiteral(_ s: String) {} }\n"
     "extension I { private func appendInterpolation(_ x: Int) {} }\n",
     "1:8: type conforming to 'StringInterpolationProtocol' does not implement a valid 'appendInterpolation' method"},
    {"protocol Q: StringInterpolationProtocol {}\n"
     "extension Q { mutating func appendInterpolation(_ x: Int) {} }\n"
     "struct I: Q { init(literalCapacity: Int, interpolationCount: Int) {} ; func appendLiteral(_ s: String) {} }\n",
     NULL},
    {"class B { func appendInterpolation(_ x: Int) {} }\n"
     "final class I: B, StringInterpolationProtocol { init(literalCapacity: Int, interpolationCount: Int) {} ; func appendLiteral(_ s: String) {} }\n",
     NULL},
    {"struct I: StringInterpolationProtocol { init(literalCapacity: Int, interpolationCount: Int) {} ; func appendLiteral(_ s: String) {}\n"
     " func appendInterpolation(_ x: Int) -> Int { 1 }\n"
     " func appendInterpolation(_ x: String) { } }\n",
     NULL},
    {"public struct I: StringInterpolationProtocol { public init(literalCapacity: Int, interpolationCount: Int) {} ; public func appendLiteral(_ s: String) {}\n"
     " func appendInterpolation(_ x: Int) { } }\n",
     "1:15: type conforming to 'StringInterpolationProtocol' does not implement a valid 'appendInterpolation' method"},
    {"struct I {}\n"
     "extension I: StringInterpolationProtocol { init(literalCapacity: Int, interpolationCount: Int) {} ; func appendLiteral(_ s: String) {} }\n",
     "1:8: type conforming to 'StringInterpolationProtocol' does not implement a valid 'appendInterpolation' method"},
    {"enum E: Int { case a = -1, b = -1, c = 3, d = 3 }\n",
     "1:32: raw value for enum case is not unique"},
    {"enum E: Int { case a = 1, b, c = 2, d }\n",
     "1:34: raw value for enum case is not unique"},
    {"enum E: Double { case a = 2.0, b = 2, c = 2.5, d }\n",
     "1:36: raw value for enum case is not unique"},
    {"enum E: Double { case a = 2.0, b, c = 3 }\n",
     "1:32: enum case must declare a raw value when the preceding raw value is not an integer"},
    {"enum E: Character { case a = \"a\", b = \"\\u{61}\" }\n",
     "1:39: raw value for enum case is not unique"},
    {"enum E: String { case a, b = \"a\", `self`, c = \"self\" }\n",
     "1:30: raw value for enum case is not unique"},
    {"enum E: Character { case a, b }\n",
     "1:26: enum cases require explicit raw values when the raw type is not expressible by integer or string literal"},
    {"enum E: UInt8 { case a = 255, b }\n",
     "1:31: integer literal '256' overflows when stored into 'UInt8'"},
    {"enum E: Int8 { case a = -129 }\n",
     "1:26: integer literal '-129' overflows when stored into 'Int8'"},
    {"enum E: Int { case a = -3, b, c = -2, d = 0x10, e = 16, f = 1_6 }\n",
     "1:35: raw value for enum case is not unique"},
    {"enum F: Int { case a = \"x\" }\n",
     "1:24: cannot convert value of type 'String' to raw type 'Int'"},
    {"enum G: String { case a = 1 }\n",
     "1:27: cannot convert value of type 'Int' to raw type 'String'"},
    {"func f(_ c: Character, _ p: String) -> Int { switch c { case p: 1; default: 0 } }\n",
     "1:62: expression pattern of type 'String' cannot match values of type 'Character'"},
    {"func f(_ c: Character) -> Int { switch c { case 5: 1; default: 0 } }\n",
     "1:49: expression pattern of type 'Int' cannot match values of type 'Character'"},
    {"func f(_ c: Int) -> Int { switch c { case \"ab\": 1; default: 0 } }\n",
     "1:43: expression pattern of type 'String' cannot match values of type 'Int'"},
    {"func f(_ c: Int) -> Int { switch c { case 1...3, 7: 1; case ..<0: 2; default: 0 } }\n",
     NULL},
    {"func f(_ c: Character?) -> Int { switch c { case \"a\": 1; case nil: 2; default: 0 } }\n",
     NULL},
    {"func f(_ c: String.SubSequence) -> Int { switch c { case \"ab\": 1; default: 0 } }\n",
     NULL},
    /* Where regex literals end. */
    {"func f() { let r = #/a\tb/#\n}\n",
     "1:20: unprintable ASCII character found in source file"},
    {"func f() { let r = #/\n\ta\n/#\n}\n",
     NULL},
    {"func f() { let r = #/\n  a\n\t/#\n}\n",
     NULL},
    {"func f() { let r = #/a\\\tb/#\n}\n",
     "1:20: unprintable ASCII character found in source file"},
    {"func f() { let r = #/a\x01""b/#\n}\n",
     "1:20: unprintable ASCII character found in source file"},
    {"func f() { let r = #/abc\nlet x = 1\n}\n",
     "1:20: unterminated regex literal"},
    {"func f() { let r = #/\nabc\n}\n",
     "1:20: unterminated regex literal"},
    {"func f() { let r = #/\na/#\n}\n",
     "1:20: closing delimiter must appear on new line"},
    {"func f() { let r = #/\n a\n  b\n  /#\n}\n",
     NULL},
    {"func f() { let r = #/a/\n}\n",
     "1:20: unterminated regex literal"},
    {"func f() { let r = #/a/b/#\n}\n",
     NULL},
    {"func f() { let r = ##/a/#b/##\n}\n",
     NULL},
    {"func f() { let r = ##/a/#\n}\n",
     "1:20: unterminated regex literal"},
    {"func f() { let r = #/a\\/#b/#\n}\n",
     NULL},
    {"func f() { let r = #/a#/\n}\n",
     "1:20: unterminated regex literal"},
    {"func f() { let r = #//#\n}\n",
     NULL},
    {"func f() { let r = #/ a /#\n}\n",
     NULL},
    {"func f() { let r = #/\n/#\n}\n",
     NULL},
    {"func f() { let r = #/ \na\n/#\n}\n",
     NULL},
    {"func f() { let r = #/  /#\n}\n",
     NULL},
    {"func f() { let r = #/a\\\n}\n",
     "1:20: unterminated regex literal"},
    {"func f() { let r = / a/\n}\n",
     "1:21: regex literal may not start with space; add backslash to escape"},
    {"func f() { let r = /a\\ /\n}\n",
     NULL},
    {"func f() { let r = /\\ a/\n}\n",
     NULL},
    {"func f() { let r = /(a/\n}\n",
     "1:23: cannot parse regular expression: expected ')'"},
    {"func f() { let r = /[a]\\//\n}\n",
     NULL},
    {"func f() { let r = /a/.self\n}\n",
     NULL},
    {"func f() { let r = /a(/\n}\n",
     "1:23: cannot parse regular expression: expected ')'"},
    {"func f() { let r = /\\(/\n}\n",
     NULL},
    {"func f() { let r = /,/\n}\n",
     NULL},
    {"func f() { let r = /]/\n}\n",
     NULL},
    {"func f() { let r = (/a/)\n}\n",
     NULL},
    {"func f() { let r = #/a/#.self\n}\n",
     NULL},
    {"func f() { let r = #/\\Q/#\n}\n",
     NULL},
    {"func f() { let r = #/\n a # c /# d\n/#\n}\n",
     "1:20: closing delimiter must appear on new line"},
    {"func f() { let r = #/\n a \\/# b\n/#\n}\n",
     NULL},
    {"func f() { let r = #/\r\na\r\n/#\n}\n",
     NULL},
    {"func f() { let r = ##/\n/#\n/##\n}\n",
     NULL},
    {"func f() { let r = #/\n a\n b/#\n}\n",
     "1:20: closing delimiter must appear on new line"},
    {"func f() { let r = /é/\n}\n",
     NULL},
    {"func f() { let r = #/é\n/#\n}\n",
     "1:20: unterminated regex literal"},
};

static void check(SdkImage *image, const char *source, const char *error) {
    Arena arena;
    arena_init(&arena, 0);
    ParseResult parsed;
    const SourceFile *file = parse_source_file(&arena, source, (uint32_t)strlen(source), &parsed);
    const TcOptions options = {.image = image, .check_missing_return = true, .language_mode = 6, .module_name = "M"};
    TcContext *tc = tc_create(&options);
    if (CHECK(tc != NULL)) {
        TcResult result;
        char got[512];
        const char *first = NULL;
        if (parsed.error_count) {
            const ParseError *e = &parsed.first_error;
            snprintf(got, sizeof got, "%u:%u: %s", e->loc.line, e->loc.col, e->msg);
            first = got;
        }
        tc_check_files(tc, &file, 1, &result);
        for (uint32_t i = 0; !first && i < tc_diag_count(tc); i++) {
            const TcDiag *d = tc_diag_at(tc, i);
            if (d->severity != TC_DIAG_ERROR) continue;
            snprintf(got, sizeof got, "%u:%u: %s", d->line, d->col, d->msg);
            first = got;
        }
        if (!CHECK_STR(first, error)) fprintf(stderr, "    in   %s", source);
    }
    tc_destroy(tc);
    arena_free(&arena);
}

int main(void) {
    const char *path = getenv("RAPIDC_SDK_IMAGE");
    if (!path) {
        CHECK(true);
        puts("no RAPIDC_SDK_IMAGE: nothing is checked");
        return check_done("errors of literals");
    }
    char why[256];
    SdkImage *image = sdk_image_open(path, why, sizeof why);
    if (CHECK(image != NULL))
        for (size_t i = 0; i < sizeof programs / sizeof *programs; i++) check(image, programs[i].source, programs[i].error);
    sdk_image_close(image);
    return check_done("errors of literals");
}
