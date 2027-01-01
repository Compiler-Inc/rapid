/*
 * test_pattern_norm.c: patterns written in Swift, parsed by the real parser, against the normalized form.
 *
 * Each row has the type of the matched value, a statement (or only the cases of a switch over `v`) and what must come
 * out: one line per clause, then the messages with line and column, then the reason of a refusal.
 *
 *   test_pattern_norm            run the tests
 *   test_pattern_norm --swift    print all rows as one Swift file, to compare the messages with swiftc
 *   test_pattern_norm --print    print what comes out, in the form of the table
 *
 * Build:
 *   clang -std=c11 -g -O1 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined \
 *     -fno-sanitize-recover=all -Icompiler -o /tmp/test_pattern_norm tests/test_pattern_norm.c \
 *     compiler/pattern_norm.c compiler/pattern.c compiler/parser.c compiler/lexer.c compiler/text_literal.c compiler/text_cluster.c compiler/number_literal.c compiler/ast.c compiler/arena.c
 */
#include "../compiler/parser.h"
#include "../compiler/pattern.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static const char prelude[] =
    "enum E { case a, b(Int), c(x: Int, y: String), d((Int, String)), n(q: Int) }\n"
    "enum Q: Equatable { case a, b(Int); static let zero = Q.a; static func make(_ i: Int) -> Q { .b(i) } }\n"
    "enum Tok: Equatable { case none, p, q(Int) }\n"
    "enum W { case w(Tok?), t(Tok, Tok?), u((x: Int, y: Int)), v(Bool?), k((Int)), z(Void), l(x: (Int, Int)) }\n"
    "enum Err: Error { case a, b(Int) }\n"
    "enum Outer { enum In { case a, b(Int) } }\n"
    "enum G<T> { case a(T), z }\n"
    "indirect enum Tree { case leaf(Int), node(Tree, Tree) }\n"
    "struct S: Equatable { static let foo = S(); static func mk(_ i: Int) -> S { S() } }\n"
    "struct Cfg { var a: Tok = .p; var y = 1; static let shared = Cfg() }\n"
    "enum Ov { case a(x: Int), a(y: Int), b }\n"
    "typealias Alias = E\n"
    "typealias GI = G<Int>\n"
    "let num = 1\n"
    "let p = Tok.q(1)\n"
    "let nums = [1]\n"
    "let cfg = Cfg()\n"
    "func fn(_ i: Int) -> Int { i }\n"
    "func thr() throws {}\n"
    "func thrT() throws(Err) {}\n";

typedef struct Row {
    const char *type; /* of the matched value; empty: unknown */
    const char *text;
    const char *expect;
} Row;

static const Row rows[] = {
    {"Int", "case let x: break",
     "0.0 _; x = $: Int\n"},
    {"Int", "case var x: break",
     "0.0 _; var x = $: Int\n"},
    {"Int", "case _: break",
     "0.0 _\n"},
    {"Int", "case let _: break",
     "0.0 _\n"
     "warning 1:6 'let' pattern has no effect; sub-pattern didn't bind any variables\n"},
    {"Int", "case (let x): break",
     "0.0 _; x = $: Int\n"},
    {"Int", "case let ((x)): break",
     "0.0 _; x = $: Int\n"},
    {"Int", "case (x: let y): break",
     "0.0 _; y = $: Int\n"},
    {"Int", "case let self: break",
     "0.0 _; self = $: Int\n"},
    {"Int", "case let x where x > 1, let x where x < 0: break\ndefault: break",
     "0.0 _; x = $: Int where\n"
     "0.1 _; x = $: Int where\n"
     "1.0 _ default\n"},
    {"Int", "case _ where v > 1: break\ndefault: break",
     "0.0 _ where\n"
     "1.0 _ default\n"},
    {"Int", "case 1, -1, 0..<5, 7...: break\ncase num: break\ncase fn(1): break\ncase Int.max: break\ncase cfg.y: break\ncase nums[0]: break\ncase (1): break\ndefault: break",
     "0.0 ~= 1\n"
     "0.1 ~= -1\n"
     "0.2 ~= 0 ..< 5\n"
     "0.3 ~= <postfix>\n"
     "1.0 ~= num\n"
     "2.0 ~= <call>\n"
     "3.0 ~= <member>\n"
     "4.0 ~= <member>\n"
     "5.0 ~= <subscript>\n"
     "6.0 ~= 1\n"
     "7.0 _ default\n"},
    {"Int", "case 1 + 2: break\ncase num > 1 ? 1 : 2: break\ndefault: break",
     "0.0 ~= 1 + 2\n"
     "1.0 ~= <ternary>\n"
     "2.0 _ default\n"},
    {"Int", "case let 1: break\ndefault: break",
     "0.0 ~= 1\n"
     "1.0 _ default\n"
     "warning 1:6 'let' pattern has no effect; sub-pattern didn't bind any variables\n"},
    {"Int", "case let Int.max: break\ndefault: break",
     "0.0 ~= <member>\n"
     "1.0 _ default\n"
     "warning 1:6 'let' pattern has no effect; sub-pattern didn't bind any variables\n"},
    {"Int", "case let cfg.y: break\ndefault: break",
     "0.0 ~= <member>\n"
     "1.0 _ default\n"
     "warning 1:6 'let' pattern has no effect; sub-pattern didn't bind any variables\n"},
    {"Int", "case let nums[0]: break\ndefault: break",
     "0.0 ~= <subscript>\n"
     "1.0 _ default\n"
     "warning 1:6 'let' pattern has no effect; sub-pattern didn't bind any variables\n"},
    {"Int", "case let x + 1: break\ndefault: break",
     "1.0 _ default\n"
     "error 1:10 pattern variable binding cannot appear in an expression\n"},
    {"Int", "case let x...: break\ndefault: break",
     "1.0 _ default\n"
     "error 1:10 pattern variable binding cannot appear in an expression\n"},
    {"Int", "case let fn(x): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:13 pattern variable binding cannot appear in an expression\n"},
    {"Int", "case let (num ... x): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:11 pattern variable binding cannot appear in an expression\n"},
    {"Int", "case let -x: break\ndefault: break",
     "1.0 _ default\n"
     "error 1:11 pattern variable binding cannot appear in an expression\n"},
    {"Int", "case let x?.y: break\ndefault: break",
     "1.0 _ default\n"
     "error 1:10 pattern variable binding cannot appear in an expression\n"},
    {"Int", "case fn(let x): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:9 'let' binding pattern cannot appear in an expression\n"},
    {"Int", "case nil: break\ndefault: break",
     "0.0 ~= nil\n"
     "1.0 _ default\n"},
    {"Int?", "case let x!: break\ndefault: break",
     "1.0 _ default\n"
     "error 1:10 pattern variable binding cannot appear in an expression\n"},
    {"[Int]", "case let [x]: break\ndefault: break",
     "1.0 _ default\n"
     "error 1:11 pattern variable binding cannot appear in an expression\n"},
    {"[Int]", "case []: break\ncase [1, 2]: break\ndefault: break",
     "0.0 ~= <array>\n"
     "1.0 ~= <array>\n"
     "2.0 _ default\n"},
    {"String", "case \"a\", \"b\": break\ndefault: break",
     "0.0 ~= \"a\"\n"
     "0.1 ~= \"b\"\n"
     "1.0 _ default\n"},
    {"Double", "case 1.5: break\ndefault: break",
     "0.0 ~= 1.5\n"
     "1.0 _ default\n"},
    {"Bool", "case true: break\ncase false: break",
     "0.0 true\n"
     "1.0 false\n"},
    {"Bool", "case (true): break\ncase !true: break\ndefault: break",
     "0.0 true\n"
     "1.0 ~= !true\n"
     "2.0 _ default\n"},
    {"Bool?", "case true: break\ncase false?: break\ncase nil: break\ndefault: break",
     "0.0 .some(true)\n"
     "1.0 .some(false)\n"
     "2.0 .none\n"
     "3.0 _ default\n"},
    {"Bool?\?", "case true: break\ncase false: break\ncase nil: break\ncase nil?: break",
     "0.0 .some(.some(true))\n"
     "1.0 .some(.some(false))\n"
     "2.0 .none\n"
     "3.0 .some(.none)\n"},
    {"Int?", "case nil: break\ncase let x?: break",
     "0.0 .none\n"
     "1.0 .some(_); x = $.some(0): Int\n"},
    {"Int?", "case (nil): break\ncase .some(let x): break",
     "0.0 .none\n"
     "1.0 .some(_); x = $.some(0): Int\n"},
    {"Int?", "case let .some(x): break\ncase .none: break",
     "0.0 .some(_); x = $.some(0): Int\n"
     "1.0 .none\n"},
    {"Int?", "case Optional.none: break\ncase Optional.some(let x): break",
     "0.0 .none\n"
     "1.0 .some(_); x = $.some(0): Int\n"},
    {"Int?", "case Optional<Int>.none: break\ncase let Optional<Int>.some(x): break\ncase Swift.Optional.some(1): break\ncase Int?.none: break",
     "0.0 .none\n"
     "1.0 .some(_); x = $.some(0): Int\n"
     "2.0 .some(~= 1)\n"
     "3.0 .none\n"},
    {"Int?", "case .some: break\ncase .none: break",
     "0.0 .some(_)\n"
     "1.0 .none\n"},
    {"Int?", "case 1: break\ncase 1?: break\ncase .some(1): break\ndefault: break",
     "0.0 ~= 1\n"
     "1.0 .some(~= 1)\n"
     "2.0 .some(~= 1)\n"
     "3.0 _ default\n"},
    {"Int?", "case let x: break",
     "0.0 _; x = $: Int?\n"},
    {"Int?", "case let self?: break\ndefault: break",
     "0.0 .some(_); self = $.some(0): Int\n"
     "1.0 _ default\n"},
    {"Int?", "case .none(let x): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:7 pattern with associated values does not match enum case 'none'\n"},
    {"Int?", "case Optional.none(): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:15 pattern with associated values does not match enum case 'none'\n"},
    {"Int?", "case .Nope(let x): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:7 type 'Int?' has no member 'Nope'\n"},
    {"Int?\?", "case nil: break\ncase nil?: break\ncase let x?\?: break",
     "0.0 .none\n"
     "1.0 .some(.none)\n"
     "2.0 .some(.some(_)); x = $.some(0).some(0): Int\n"},
    {"Int?\?", "case .some(nil): break\ncase .some(.some(let x)): break\ncase let x?: break\ndefault: break",
     "0.0 .some(.none)\n"
     "1.0 .some(.some(_)); x = $.some(0).some(0): Int\n"
     "2.0 .some(_); x = $.some(0): Int?\n"
     "3.0 _ default\n"},
    {"Int?\?", "case Optional.some(let x): break\ncase .none: break",
     "0.0 .some(_); x = $.some(0): Int?\n"
     "1.0 .none\n"},
    {"Int", "case let x?: break\ndefault: break",
     "1.0 _ default\n"
     "error 1:11 optional pattern '?' cannot match value of non-optional type 'Int'\n"},
    {"Int", "case .some(let x): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:12 'let' binding pattern cannot appear in an expression\n"},
    {"(Int, String)", "case (1, _): break\ncase (let a, let b): break",
     "0.0 (~= 1, _)\n"
     "1.0 (_, _); a = $.0: Int; b = $.1: String\n"},
    {"(Int, String)", "case let (a, a): break",
     "error 1:14 invalid redeclaration of 'a'\n"},
    {"(Int, String)", "case (let a, var a): break",
     "error 1:18 invalid redeclaration of 'a'\n"
     "error 1:18 'var' pattern binding must match previous 'let' pattern binding\n"},
    {"(Int, String)", "case let (a, _, _): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:10 tuple pattern has the wrong length for tuple type '(Int, String)'\n"},
    {"(Int, String)", "case let (x: a, y: b): break",
     "error 1:14 tuple pattern element label 'x' must be '_'\n"},
    {"(Int, String)", "case (_: 1, _): break\ndefault: break",
     "0.0 (~= 1, _)\n"
     "1.0 _ default\n"},
    {"(Int, String)", "case let t: break",
     "0.0 _; t = $: (Int, String)\n"},
    {"(Int, String)", "case ((let a, let b)): break",
     "0.0 (_, _); a = $.0: Int; b = $.1: String\n"},
    {"(x: Int, y: String)", "case let (x: a, y: b): break",
     "0.0 (_, _); a = $.0: Int; b = $.1: String\n"},
    {"(x: Int, y: String)", "case let (a, b): break",
     "0.0 (_, _); a = $.0: Int; b = $.1: String\n"},
    {"(x: Int, y: String)", "case let (y: b, x: a): break",
     "error 1:14 tuple pattern element label 'y' must be 'x'\n"},
    {"(x: Int, y: String)", "case (x: 1, let b): break\ndefault: break",
     "0.0 (~= 1, _); b = $.1: String\n"
     "1.0 _ default\n"},
    {"(Int, String)?", "case (1, _): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:6 tuple pattern cannot match values of the non-tuple type '(Int, String)?'\n"},
    {"(Int, String)?", "case let (a, b)?: break\ndefault: break",
     "0.0 .some((_, _)); a = $.some(0).0: Int; b = $.some(0).1: String\n"
     "1.0 _ default\n"},
    {"((Int, Int), Int)", "case ((let a, 1), let b): break\ncase let ((a, _), b): break",
     "0.0 ((_, ~= 1), _); a = $.0.0: Int; b = $.1: Int\n"
     "1.0 ((_, _), _); a = $.0.0: Int; b = $.1: Int\n"},
    {"(Int, Int, Int)", "case let (x, x, x): break",
     "error 1:14 invalid redeclaration of 'x'\n"
     "error 1:17 invalid redeclaration of 'x'\n"},
    {"(Int, Int, Int)", "case (let a, _, var b): break",
     "0.0 (_, _, _); a = $.0: Int; var b = $.2: Int\n"},
    {"Int", "case let (a, b): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:10 tuple pattern cannot match values of the non-tuple type 'Int'\n"},
    {"Void", "case (): break",
     "0.0 ()\n"},
    {"(Tok?, Bool?)", "case (.p, true): break\ncase let (.q(a), b): break\ncase (nil, let n?): break\ndefault: break",
     "0.0 (.some(.p), .some(true))\n"
     "1.0 (.some(.q(_)), _); a = $.0.some(0).q(0): Int; b = $.1: Bool?\n"
     "2.0 (.none, .some(_)); n = $.1.some(0): Bool\n"
     "3.0 _ default\n"},
    {"(E, E)", "case (.a, .b(let x)), (.b(let x), _): break\ndefault: break",
     "0.0 (.a, .b(_)); x = $.1.b(0): Int\n"
     "0.1 (.b(_), _); x = $.0.b(0): Int\n"
     "1.0 _ default\n"},
    {"E", "case .a: break\ncase E.a: break\ncase Alias.a: break\ncase (.a): break\ncase (E.a): break\ndefault: break",
     "0.0 .a\n"
     "1.0 .a\n"
     "2.0 .a\n"
     "3.0 .a\n"
     "4.0 .a\n"
     "5.0 _ default\n"},
    {"E", "case .b(let x): break\ncase let .b(x): break\ncase E.b(let x): break\ncase let E.b(x): break\ncase (.b(let x)): break\ncase let (.b(x)): break\ncase let Alias.b(x): break\ndefault: break",
     "0.0 .b(_); x = $.b(0): Int\n"
     "1.0 .b(_); x = $.b(0): Int\n"
     "2.0 .b(_); x = $.b(0): Int\n"
     "3.0 .b(_); x = $.b(0): Int\n"
     "4.0 .b(_); x = $.b(0): Int\n"
     "5.0 .b(_); x = $.b(0): Int\n"
     "6.0 .b(_); x = $.b(0): Int\n"
     "7.0 _ default\n"},
    {"E", "case .b: break\ncase .b(_): break\ncase .b(1): break\ncase E.b(1): break\ncase E.b: break\ncase .b(num): break\ncase .b((let x)): break\ncase E.b(cfg.y): break\ncase .b(var x): break\ndefault: break",
     "0.0 .b(_)\n"
     "1.0 .b(_)\n"
     "2.0 .b(~= 1)\n"
     "3.0 .b(~= 1)\n"
     "4.0 .b(_)\n"
     "5.0 .b(~= num)\n"
     "6.0 .b(_); x = $.b(0): Int\n"
     "7.0 .b(~= <member>)\n"
     "8.0 .b(_); var x = $.b(0): Int\n"
     "9.0 _ default\n"},
    {"E", "case .c: break\ncase .c(let x, _): break\ncase .c(x: let a, y: let b): break\ncase .c(x: let a, let b): break\ncase let .c(a, y: b): break\ncase E.c(x: 1, y: \"\"): break\ndefault: break",
     "0.0 .c(_, _)\n"
     "1.0 .c(_, _); x = $.c(0): Int\n"
     "2.0 .c(_, _); a = $.c(0): Int; b = $.c(1): String\n"
     "3.0 .c(_, _); a = $.c(0): Int; b = $.c(1): String\n"
     "4.0 .c(_, _); a = $.c(0): Int; b = $.c(1): String\n"
     "5.0 .c(~= 1, ~= \"\")\n"
     "6.0 _ default\n"},
    {"E", "case .c(let t): break\ndefault: break",
     "0.0 .c(_, _); t = $.c(all): (x: Int, y: String)\n"
     "1.0 _ default\n"
     "warning 1:9 enum case 'c' has 2 associated values; matching them as a tuple is deprecated\n"},
    {"E", "case .c((let t)): break\ndefault: break",
     "0.0 .c(_, _); t = $.c(all): (x: Int, y: String)\n"
     "1.0 _ default\n"
     "warning 1:10 enum case 'c' has 2 associated values; matching them as a tuple is deprecated\n"},
    {"E", "case .c(x: let t): break\ndefault: break",
     "0.0 .c(_, _); t = $.c(all): (x: Int, y: String)\n"
     "1.0 _ default\n"},
    {"E", "case let E.c(t): break\ndefault: break",
     "0.0 .c(_, _); t = $.c(all): (x: Int, y: String)\n"
     "1.0 _ default\n"
     "warning 1:14 enum case 'c' has 2 associated values; matching them as a tuple is deprecated\n"},
    {"E", "case .c(_): break\ndefault: break",
     "0.0 .c(_, _)\n"
     "1.0 _ default\n"
     "warning 1:9 enum case 'c' has 2 associated values; matching them as a tuple is deprecated\n"},
    {"E", "case .c(let _): break\ndefault: break",
     "0.0 .c(_, _)\n"
     "1.0 _ default\n"
     "warning 1:9 enum case 'c' has 2 associated values; matching them as a tuple is deprecated\n"
     "warning 1:9 'let' pattern has no effect; sub-pattern didn't bind any variables\n"},
    {"E", "case .c((let t, let u)): break\ndefault: break",
     "0.0 .c(_, _); t = $.c(0): Int; u = $.c(1): String\n"
     "1.0 _ default\n"
     "warning 1:9 enum case 'c' has 2 associated values\n"},
    {"E", "case .c(let (t, u)): break\ndefault: break",
     "0.0 .c(_, _); t = $.c(0): Int; u = $.c(1): String\n"
     "1.0 _ default\n"
     "warning 1:13 enum case 'c' has 2 associated values\n"},
    {"E", "case .c(((let t, \"\"))): break\ndefault: break",
     "0.0 .c(_, ~= \"\"); t = $.c(0): Int\n"
     "1.0 _ default\n"
     "warning 1:10 enum case 'c' has 2 associated values\n"},
    {"E", "case let .c((a, b)): break\ndefault: break",
     "0.0 .c(_, _); a = $.c(0): Int; b = $.c(1): String\n"
     "1.0 _ default\n"
     "warning 1:13 enum case 'c' has 2 associated values\n"},
    {"E", "case .c(x: (let t, _)): break\ndefault: break",
     "0.0 .c(_, _); t = $.c(0): Int\n"
     "1.0 _ default\n"},
    {"E", "case E.c((1, \"\")): break\ndefault: break",
     "0.0 .c(~= 1, ~= \"\")\n"
     "1.0 _ default\n"
     "warning 1:10 enum case 'c' has 2 associated values\n"},
    {"E", "case .d(let t, let u): break\ndefault: break",
     "0.0 .d((_, _)); t = $.d(0).0: Int; u = $.d(0).1: String\n"
     "1.0 _ default\n"
     "warning 1:8 enum case 'd' has one associated value that is a tuple of 2 elements\n"},
    {"E", "case .d((let t, let u)): break\ndefault: break",
     "0.0 .d((_, _)); t = $.d(0).0: Int; u = $.d(0).1: String\n"
     "1.0 _ default\n"},
    {"E", "case .d(let t): break\ndefault: break",
     "0.0 .d(_); t = $.d(0): (Int, String)\n"
     "1.0 _ default\n"},
    {"E", "case .d(let (a, b)): break\ndefault: break",
     "0.0 .d((_, _)); a = $.d(0).0: Int; b = $.d(0).1: String\n"
     "1.0 _ default\n"},
    {"E", "case .d(z: let t): break\ndefault: break",
     "0.0 .d(_); t = $.d(0): (Int, String)\n"
     "1.0 _ default\n"
     "warning 1:8 enum case 'd' has one associated value that is a tuple of 2 elements\n"},
    {"E", "case .n(let t): break\ncase .n(q: let t): break\ncase .n((let t)): break\ncase .n(q: 1): break\ndefault: break",
     "0.0 .n(_); t = $.n(0): Int\n"
     "1.0 .n(_); t = $.n(0): Int\n"
     "2.0 .n(_); t = $.n(0): Int\n"
     "3.0 .n(~= 1)\n"
     "4.0 _ default\n"},
    {"E", "case .b(z: let t): break\ndefault: break",
     "0.0 .b(_); t = $.b(0): Int\n"
     "1.0 _ default\n"},
    {"E", "case .c(y: let t, x: let u): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:12 tuple pattern element label 'y' must be 'x'\n"},
    {"E", "case .c(let t, z: let u): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:19 tuple pattern element label 'z' must be 'y'\n"},
    {"E", "case .n(z: let t): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:12 tuple pattern element label 'z' must be 'q'\n"},
    {"E", "case .n(z: 1): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:12 tuple pattern element label 'z' must be 'q'\n"},
    {"E", "case E.n(z: 1): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:10 tuple pattern element label 'z' must be 'q'\n"},
    {"E", "case .c(1, _, _): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:8 tuple pattern has the wrong length for tuple type '(x: Int, y: String)'\n"},
    {"E", "case .c(): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:8 tuple pattern has the wrong length for tuple type '(x: Int, y: String)'\n"},
    {"E", "case .b(): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:8 tuple pattern cannot match values of the non-tuple type 'Int'\n"},
    {"E", "case .a(): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:7 pattern with associated values does not match enum case 'a'\n"},
    {"E", "case .a(_): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:7 pattern with associated values does not match enum case 'a'\n"},
    {"E", "case E.a(): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:8 pattern with associated values does not match enum case 'a'\n"},
    {"E", "case .c(let x?): break\ndefault: break",
     "1.0 _ default\n"
     "warning 1:9 enum case 'c' has 2 associated values; matching them as a tuple is deprecated\n"
     "error 1:14 optional pattern '?' cannot match value of non-optional type '(x: Int, y: String)'\n"},
    {"E", "case .c(is Int): break\ndefault: break",
     "warning 1:9 enum case 'c' has 2 associated values; matching them as a tuple is deprecated\n"
     "refused: a test of several associated values at once is not supported\n"},
    {"E", "case .c(let t as (Int, String)): break\ndefault: break",
     "warning 1:9 enum case 'c' has 2 associated values; matching them as a tuple is deprecated\n"
     "refused: a test of several associated values at once is not supported\n"},
    {"E", "case .a?: break\ndefault: break",
     "1.0 _ default\n"
     "error 1:6 optional pattern '?' cannot match value of non-optional type 'E'\n"},
    {"E", "case .zz(let x): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:7 type 'E' has no member 'zz'\n"},
    {"E", "case E.zz(let x): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:8 type 'E' has no member 'zz'\n"},
    {"E", "case let .b(cfg.y): break\ndefault: break",
     "0.0 .b(~= <member>)\n"
     "1.0 _ default\n"
     "warning 1:6 'let' pattern has no effect; sub-pattern didn't bind any variables\n"},
    {"Q", "case .zero: break\ncase Q.zero: break\ncase .make(1): break\ncase Q.make(1): break\ncase .b(1): break\ndefault: break",
     "0.0 ~= .zero\n"
     "1.0 ~= <member>\n"
     "2.0 ~= <call>\n"
     "3.0 ~= <call>\n"
     "4.0 .b(~= 1)\n"
     "5.0 _ default\n"},
    {"Q", "case .make(let x): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:7 type 'Q' has no member 'make'\n"},
    {"Q?", "case .zero: break\ncase .zero?: break\ncase .a: break\ncase .b(let x)?: break\ncase .make(1): break\ndefault: break",
     "0.0 ~= .zero\n"
     "1.0 .some(~= .zero)\n"
     "2.0 .some(.a)\n"
     "3.0 .some(.b(_)); x = $.some(0).b(0): Int\n"
     "4.0 ~= <call>\n"
     "5.0 _ default\n"},
    {"Tok", "case .none: break\ndefault: break",
     "0.0 .none\n"
     "1.0 _ default\n"},
    {"Tok?", "case .p: break\ncase .q(let x): break\ncase .q: break\ncase .p?: break\ncase let .q(x)?: break\ncase let (.q(x))?: break\ncase .some(.p): break\ncase .some(.none): break\ncase Tok.p?: break\ncase Optional.some(Tok.q(let x)): break\ncase let Optional.some(.q(x)): break\ndefault: break",
     "0.0 .some(.p)\n"
     "1.0 .some(.q(_)); x = $.some(0).q(0): Int\n"
     "2.0 .some(.q(_))\n"
     "3.0 .some(.p)\n"
     "4.0 .some(.q(_)); x = $.some(0).q(0): Int\n"
     "5.0 .some(.q(_)); x = $.some(0).q(0): Int\n"
     "6.0 .some(.p)\n"
     "7.0 .some(.none)\n"
     "8.0 .some(.p)\n"
     "9.0 .some(.q(_)); x = $.some(0).q(0): Int\n"
     "10.0 .some(.q(_)); x = $.some(0).q(0): Int\n"
     "11.0 _ default\n"},
    {"Tok?", "case .none: break\ndefault: break",
     "0.0 .none\n"
     "1.0 _ default\n"
     "warning 1:7 assuming you mean 'Optional<Tok>.none'; did you mean 'Tok.none' instead?\n"},
    {"Tok?", "case Tok.p: break\ndefault: break",
     "1.0 _ default\n"
     "error 1:10 pattern of type 'Tok' cannot match 'Tok?'\n"},
    {"Tok?", "case Tok.q(let x): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:10 pattern of type 'Tok' cannot match 'Tok?'\n"},
    {"Tok?\?", "case .p: break\ncase .q(let x): break\ncase let .q(x)?\?: break\ncase .q(1)?: break\ndefault: break",
     "0.0 .some(.some(.p))\n"
     "1.0 .some(.some(.q(_))); x = $.some(0).some(0).q(0): Int\n"
     "2.0 .some(.some(.q(_))); x = $.some(0).some(0).q(0): Int\n"
     "3.0 .some(.some(.q(~= 1)))\n"
     "4.0 _ default\n"},
    {"Tok?\?", "case .none: break\ndefault: break",
     "0.0 .none\n"
     "1.0 _ default\n"
     "warning 1:7 assuming you mean 'Optional<Optional<Tok>>.none'; did you mean 'Tok.none' instead?\n"},
    {"Tok?\?", "case .some(.none): break\ndefault: break",
     "0.0 .some(.none)\n"
     "1.0 _ default\n"
     "warning 1:13 assuming you mean 'Optional<Tok>.none'; did you mean 'Tok.none' instead?\n"},
    {"Tok?\?", "case Tok.p: break\ndefault: break",
     "1.0 _ default\n"
     "error 1:10 pattern of type 'Tok' cannot match 'Tok?\?'\n"},
    {"W", "case .w(.p): break\ncase .w(nil): break\ncase .w(let x?): break\ncase .t(.q(let a), .q(let b)): break\ncase .v(true): break\ncase .v(nil): break\ncase .k(let x): break\ncase .z: break\ncase .z(()): break\ncase .z(): break\ncase .z(let x): break\ndefault: break",
     "0.0 .w(.some(.p))\n"
     "1.0 .w(.none)\n"
     "2.0 .w(.some(_)); x = $.w(0).some(0): Tok\n"
     "3.0 .t(.q(_), .some(.q(_))); a = $.t(0).q(0): Int; b = $.t(1).some(0).q(0): Int\n"
     "4.0 .v(.some(true))\n"
     "5.0 .v(.none)\n"
     "6.0 .k(_); x = $.k(0): Int\n"
     "7.0 .z(_)\n"
     "8.0 .z(())\n"
     "9.0 .z(())\n"
     "10.0 .z(_); x = $.z(0): ()\n"
     "11.0 _ default\n"},
    {"W", "case .u(let a, let b): break\ndefault: break",
     "0.0 .u((_, _)); a = $.u(0).0: Int; b = $.u(0).1: Int\n"
     "1.0 _ default\n"
     "warning 1:8 enum case 'u' has one associated value that is a tuple of 2 elements\n"},
    {"W", "case .u(y: let a, x: let b): break\ndefault: break",
     "1.0 _ default\n"
     "warning 1:8 enum case 'u' has one associated value that is a tuple of 2 elements\n"
     "error 1:12 tuple pattern element label 'y' must be 'x'\n"},
    {"W", "case .u(1, 2, 3): break\ndefault: break",
     "1.0 _ default\n"
     "warning 1:8 enum case 'u' has one associated value that is a tuple of 2 elements\n"
     "error 1:8 tuple pattern has the wrong length for tuple type '(x: Int, y: Int)'\n"},
    {"W", "case .l(let t): break\ncase .l(x: (let a, _)): break\ncase .l(x: let (a, b)): break\ndefault: break",
     "0.0 .l(_); t = $.l(0): (Int, Int)\n"
     "1.0 .l((_, _)); a = $.l(0).0: Int\n"
     "2.0 .l((_, _)); a = $.l(0).0: Int; b = $.l(0).1: Int\n"
     "3.0 _ default\n"},
    {"W", "case .l(let a, let b): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:8 tuple pattern has the wrong length for tuple type '(x: (Int, Int))'\n"},
    {"W", "case .l((let a, _)): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:9 tuple pattern has the wrong length for tuple type '(x: (Int, Int))'\n"},
    {"W", "case .l(let (a, b)): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:13 tuple pattern has the wrong length for tuple type '(x: (Int, Int))'\n"},
    {"Tree", "case .node(.leaf(let a), .node(_, let b)): break\ncase .leaf(3): break\ndefault: break",
     "0.0 .node(.leaf(_), .node(_, _)); a = $.node(0).leaf(0): Int; b = $.node(1).node(1): Tree\n"
     "1.0 .leaf(~= 3)\n"
     "2.0 _ default\n"},
    {"Outer.In", "case Outer.In.a: break\ncase Outer.In.b(let x): break\ncase Outer.In.b(1): break\ndefault: break",
     "0.0 .a\n"
     "1.0 .b(_); x = $.b(0): Int\n"
     "2.0 .b(~= 1)\n"
     "3.0 _ default\n"},
    {"Outer.In", "case Err.a: break\ndefault: break",
     "1.0 _ default\n"
     "error 1:10 pattern of type 'Err' cannot match 'Outer.In'\n"},
    {"Outer.In", "case Err.b(let x): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:10 pattern of type 'Err' cannot match 'Outer.In'\n"},
    {"Outer.In?", "case .some(Outer.In.b(let x)): break\ndefault: break",
     "0.0 .some(.b(_)); x = $.some(0).b(0): Int\n"
     "1.0 _ default\n"},
    {"G<Int>", "case G.a(let x): break\ncase G.z: break\ncase G<Int>.a(1): break\ncase GI.z: break\ncase .a(let x): break\ndefault: break",
     "0.0 .a(_); x = $.a(0): Int\n"
     "1.0 .z\n"
     "2.0 .a(~= 1)\n"
     "3.0 .z\n"
     "4.0 .a(_); x = $.a(0): Int\n"
     "5.0 _ default\n"},
    {"G<Int>", "case G<String>.a(let x): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:16 pattern of type 'G<String>' cannot match 'G<Int>'\n"},
    {"Bool", "case Err.a: break\ndefault: break",
     "1.0 _ default\n"
     "error 1:10 pattern of type 'Err' cannot match 'Bool'\n"},
    {"S", "case .foo: break\ncase S.foo: break\ncase .mk(1): break\ncase S.mk(1): break\ncase (.foo): break\ncase .init(): break\ndefault: break",
     "0.0 ~= .foo\n"
     "1.0 ~= <member>\n"
     "2.0 ~= <call>\n"
     "3.0 ~= <call>\n"
     "4.0 ~= .foo\n"
     "5.0 ~= <call>\n"
     "6.0 _ default\n"},
    {"S", "case .mk(let x): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:10 'let' binding pattern cannot appear in an expression\n"},
    {"S", "case .mk((let x)): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:11 'let' binding pattern cannot appear in an expression\n"},
    {"S", "case .mk(_): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:10 '_' can only appear in a pattern or on the left side of an assignment\n"},
    {"S", "case let .mk(x): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:14 pattern variable binding cannot appear in an expression\n"},
    {"S?", "case .foo: break\ncase .foo?: break\ncase .mk(1): break\ndefault: break",
     "0.0 ~= .foo\n"
     "1.0 .some(~= .foo)\n"
     "2.0 ~= <call>\n"
     "3.0 _ default\n"},
    {"Tok", "case Cfg.shared.a: break\ncase cfg.a: break\ncase Cfg().a: break\ndefault: break",
     "0.0 ~= <member>\n"
     "1.0 ~= <member>\n"
     "2.0 ~= <member>\n"
     "3.0 _ default\n"},
    {"Any", "case is Int: break\ncase let x as String: break\ncase is (Int): break\ncase is [Int]: break\ncase is Outer.In: break\ncase is Int?: break\ncase is (Int, Int): break\ndefault: break",
     "0.0 is Int\n"
     "1.0 is String; x = $.as#1: String\n"
     "2.0 is Int\n"
     "3.0 is [Int]\n"
     "4.0 is Outer.In\n"
     "5.0 is Int?\n"
     "6.0 is (Int, Int)\n"
     "7.0 _ default\n"},
    {"Any", "case 1 as Int: break\ncase nil as Int?: break\ncase true as Bool: break\ncase -1 as Int: break\ncase fn(1) as Int: break\ncase [1] as [Int]: break\ndefault: break",
     "0.0 (~= 1 as Int)\n"
     "1.0 (.none as Int?)\n"
     "2.0 (true as Bool)\n"
     "3.0 (~= -1 as Int)\n"
     "4.0 (~= <call> as Int)\n"
     "5.0 (~= <array> as [Int])\n"
     "6.0 _ default\n"},
    {"Any", "case let x? as Int?: break\ncase let x as Tok?: break\ncase var x as Int where x > 1: break\ndefault: break",
     "0.0 (.some(_) as Int?); x = $.as#0.some(0): Int\n"
     "1.0 is Tok?; x = $.as#1: Tok?\n"
     "2.0 is Int; var x = $.as#2: Int where\n"
     "3.0 _ default\n"},
    {"Any", "case Err.a: break\ncase Err.b(let x): break\ncase Err.b(1): break\ncase let Err.b(x): break\ncase (Err.a): break\ncase Err.b: break\ndefault: break",
     "0.0 (.a as Err)\n"
     "1.0 (.b(_) as Err); x = $.as#1.b(0): Int\n"
     "2.0 (.b(~= 1) as Err)\n"
     "3.0 (.b(_) as Err); x = $.as#4.b(0): Int\n"
     "4.0 (.a as Err)\n"
     "5.0 (.b(_) as Err)\n"
     "6.0 _ default\n"},
    /* swiftc points at the `as`, whose place the tree does not have */
    {"Any", "case (let x as Int) as Any: break\ndefault: break",
     "0.0 is Int; x = $.as#0: Int\n"
     "1.0 _ default\n"
     "warning 1:6 'as' test is always true\n"},
    {"Any", "case let x as Int as Any: break\ndefault: break",
     "1.0 _ default\n"
     "error 1:10 pattern variable binding cannot appear in an expression\n"},
    {"Any", "case let x as? Int: break\ndefault: break",
     "1.0 _ default\n"
     "error 1:12 cannot conditionally downcast in a type-casting pattern\n"},
    {"Any", "case (let a, let b) as (Int, String): break\ndefault: break",
     "0.0 ((_, _) as (Int, String)); a = $.as#0.0: Int; b = $.as#0.1: String\n"
     "1.0 _ default\n"},
    {"Any", "case .b(let x) as Err: break\ndefault: break",
     "0.0 (.b(_) as Err); x = $.as#0.b(0): Int\n"
     "1.0 _ default\n"},
    {"Any", "case _ as Int: break\ndefault: break",
     "0.0 is Int\n"
     "1.0 _ default\n"},
    {"Any", "case is  String: break\ndefault: break",
     "0.0 is String\n"
     "1.0 _ default\n"},
    {"Any", "case .some(let x) as Int?: break\ndefault: break",
     "0.0 (.some(_) as Int?); x = $.as#0.some(0): Int\n"
     "1.0 _ default\n"},
    {"Int", "case let x as Int: break",
     "0.0 _; x = $: Int\n"
     "warning 1:12 'as' test is always true\n"},
    {"Int", "case is Int: break",
     "0.0 _\n"
     "warning 1:6 'is' test is always true\n"},
    {"Int", "case is (Int): break",
     "0.0 _\n"
     "warning 1:6 'is' test is always true\n"},
    {"(Any, Int)", "case (let x as Int, 1): break\ncase (is String, let y): break\ndefault: break",
     "0.0 (is Int, ~= 1); x = $.0.as#0: Int\n"
     "1.0 (is String, _); y = $.1: Int\n"
     "2.0 _ default\n"},
    {"(Any, Int)", "case let (x as Int, y): break\ndefault: break",
     "0.0 (is Int, _); x = $.0.as#0: Int; y = $.1: Int\n"
     "1.0 _ default\n"},
    {"(any Error)?", "case Err.a?: break\ncase let e?: break\ncase nil: break",
     "0.0 .some((.a as Err))\n"
     "1.0 .some(_); e = $.some(0): any Error\n"
     "2.0 .none\n"},
    {"(any Error)?", "case Err.a: break\ndefault: break",
     "1.0 _ default\n"
     "error 1:10 pattern of type 'Err' cannot match '(any Error)?'\n"},
    {"AnyObject", "case Err.a: break\ndefault: break",
     "0.0 (.a as Err)\n"
     "1.0 _ default\n"},
    {"E", "case .b(let x), .n(let x): break\ndefault: break",
     "0.0 .b(_); x = $.b(0): Int\n"
     "0.1 .n(_); x = $.n(0): Int\n"
     "1.0 _ default\n"},
    {"E", "case .b(let x), .n(let y): break\ndefault: break",
     "0.0 .b(_); x = $.b(0): Int\n"
     "1.0 _ default\n"
     "error 1:24 'y' must be bound in every pattern\n"
     "error 1:13 'x' must be bound in every pattern\n"},
    {"E", "case .b(let x), .c(_, let x): break\ndefault: break",
     "0.0 .b(_); x = $.b(0): Int\n"
     "1.0 _ default\n"
     "error 1:27 pattern variable bound to type 'String', expected type 'Int'\n"},
    {"E", "case .b(let x), .n(var x): break\ndefault: break",
     "0.0 .b(_); x = $.b(0): Int\n"
     "1.0 _ default\n"
     "error 1:24 'var' pattern binding must match previous 'let' pattern binding\n"},
    {"E", "case .b(let x), .a: break\ndefault: break",
     "0.0 .b(_); x = $.b(0): Int\n"
     "1.0 _ default\n"
     "error 1:13 'x' must be bound in every pattern\n"},
    {"E", "case .a, .b(let x): break\ndefault: break",
     "0.0 .a\n"
     "1.0 _ default\n"
     "error 1:17 'x' must be bound in every pattern\n"},
    {"E", "case .c(let x, let y), .c(let y, let x): break\ndefault: break",
     "0.0 .c(_, _); x = $.c(0): Int; y = $.c(1): String\n"
     "1.0 _ default\n"
     "error 1:31 pattern variable bound to type 'Int', expected type 'String'\n"
     "error 1:38 pattern variable bound to type 'String', expected type 'Int'\n"},
    {"E", "case .b(let x), .n(let y), .b(let z): break\ndefault: break",
     "0.0 .b(_); x = $.b(0): Int\n"
     "1.0 _ default\n"
     "error 1:24 'y' must be bound in every pattern\n"
     "error 1:13 'x' must be bound in every pattern\n"
     "error 1:35 'z' must be bound in every pattern\n"
     "error 1:13 'x' must be bound in every pattern\n"},
    {"E", "case .a, .n(let y), .b(let y): break\ndefault: break",
     "0.0 .a\n"
     "1.0 _ default\n"
     "error 1:17 'y' must be bound in every pattern\n"
     "error 1:28 'y' must be bound in every pattern\n"},
    {"E", "case .b(let x), .c(_, var x): break\ndefault: break",
     "0.0 .b(_); x = $.b(0): Int\n"
     "1.0 _ default\n"
     "error 1:27 'var' pattern binding must match previous 'let' pattern binding\n"},
    {"E", "case .b(1) where true, .a: break\ndefault: break",
     "0.0 .b(~= 1) where\n"
     "0.1 .a\n"
     "1.0 _ default\n"},
    {"(Int, Int)", "case let (x, y) where x == y, let (y, x): break\ndefault: break",
     "0.0 (_, _); x = $.0: Int; y = $.1: Int where\n"
     "0.1 (_, _); y = $.0: Int; x = $.1: Int\n"
     "1.0 _ default\n"},
    {"E", "case .a: break\n@unknown default: break",
     "0.0 .a\n"
     "1.0 _ default unknown\n"},
    {"E", "case .a: break\n@unknown case _: break",
     "0.0 .a\n"
     "1.0 _ default unknown\n"},
    {"E", "case .a: break\n@unknown case (_): break",
     "0.0 .a\n"
     "1.0 _ default unknown\n"},
    {"E", "case .a: break\n@unknown case .b: break",
     "0.0 .a\n"
     "1.0 .b(_)\n"
     "error 2:15 '@unknown' is only supported for catch-all cases (\"case _\")\n"},
    {"E", "case .a: break\n@unknown case _ where true: break",
     "0.0 .a\n"
     "error 2:15 'where' cannot be used with '@unknown'\n"},
    {"E", "case .a: break\n@unknown case let x: break",
     "0.0 .a\n"
     "1.0 _; x = $: E\n"
     "error 2:15 '@unknown' is only supported for catch-all cases (\"case _\")\n"},
    {"E", "@unknown case _, _: break",
     "error 1:10 '@unknown' cannot be applied to multiple patterns\n"},
    {"E", "case .a: break\n#if DEBUG\ncase .b: break\n#endif\ndefault: break",
     "0.0 .a\n"
     "refused: '#if' around the cases of a switch has to be resolved first\n"},
    {"E", "case .a: break\n#warning(\"w\")\ncase .b: break\ndefault: break",
     "0.0 .a\n"
     "1.0 .b(_)\n"
     "2.0 _ default\n"},
    {"E", "case .a:\n#if DEBUG\nbreak\n#endif\nbreak\ndefault: break",
     "0.0 .a\n"
     "1.0 _ default\n"},
    {"E", "outer: switch v { case .a: break outer\ndefault: break }",
     "0.0 .a\n"
     "1.0 _ default\n"},
    {"Int?", "if case nil = v {}",
     "0.0 .none\n"},
    {"Int?", "if case let x? = v {}",
     "0.0 .some(_); x = $.some(0): Int\n"},
    {"Int?", "if case let x? = v, x > 1 {}",
     "0.0 .some(_); x = $.some(0): Int\n"},
    {"Int?", "if case 1 = v {}",
     "0.0 ~= 1\n"},
    {"Int?", "if case let x: Int? = v {}",
     "0.0 _; x = $: Int?\n"},
    {"Int?", "if let x = v {}",
     "0.0 .some(_); x = $.some(0): Int\n"},
    {"Int?", "if var x = v {}",
     "0.0 .some(_); var x = $.some(0): Int\n"},
    {"Int?", "if let v {}",
     "0.0 .some(_); v = $.some(0): Int\n"},
    {"Int?", "if let _ = v {}",
     "0.0 .some(_)\n"},
    {"Int?", "if let x: Int = v {}",
     "0.0 .some(_); x = $.some(0): Int\n"},
    {"Int?", "if let x? = v {}",
     "error 1:8 pattern matching in a condition implicitly unwraps optionals\n"},
    {"Int?", "guard case .some(let x) = v else { return }",
     "0.0 .some(_); x = $.some(0): Int\n"},
    {"Int?", "guard let x = v else { return }",
     "0.0 .some(_); x = $.some(0): Int\n"},
    {"Int?", "while case let x? = v {}",
     "0.0 .some(_); x = $.some(0): Int\n"},
    {"Int?", "while let x = v {}",
     "0.0 .some(_); x = $.some(0): Int\n"},
    {"Int?", "if case let _ = v {}",
     "0.0 _\n"
     "warning 1:9 'let' pattern has no effect; sub-pattern didn't bind any variables\n"},
    {"Int?", "if case var _ = v {}",
     "0.0 _\n"
     "warning 1:9 'var' pattern has no effect; sub-pattern didn't bind any variables\n"},
    {"(Int, Int)?", "if let (a, b) = v {}",
     "0.0 .some((_, _)); a = $.some(0).0: Int; b = $.some(0).1: Int\n"},
    {"(Int, Int)?", "if let (a, a) = v {}",
     "error 1:12 invalid redeclaration of 'a'\n"},
    {"(Int, Int)?", "if let (a, _): (Int, Int) = v {}",
     "0.0 .some((_, _)); a = $.some(0).0: Int\n"},
    {"(Int, Int)?", "if case (let a, let b)? = v, a > b {}",
     "0.0 .some((_, _)); a = $.some(0).0: Int; b = $.some(0).1: Int\n"},
    {"Int?\?", "if let x: Int? = v {}",
     "0.0 .some(_); x = $.some(0): Int?\n"},
    {"Int", "if let x = v {}",
     "error 1:4 initializer for conditional binding must have Optional type, not 'Int'\n"},
    {"Int", "if case let x: Int = v {}",
     "0.0 _; x = $: Int\n"},
    {"Tok?", "if case .q(1) = v {}",
     "0.0 .some(.q(~= 1))\n"},
    {"Tok?", "if case .q? = v {}",
     "0.0 .some(.q(_))\n"},
    {"E", "guard case let .b(x) = v else { return }",
     "0.0 .b(_); x = $.b(0): Int\n"},
    {"Int?", "for case let x? in [v] {}",
     "0.0 .some(_); x = $.some(0): Int\n"},
    {"Int?", "for case let x? in [v] where x > 1 {}",
     "0.0 .some(_); x = $.some(0): Int where\n"},
    {"Int?", "for case let x: Int? in [v] {}",
     "0.0 _; x = $: Int?\n"},
    {"Int?", "for x: Int? in [v] {}",
     "0.0 _; x = $: Int?\n"},
    {"Int?", "for case nil in [v] {}",
     "0.0 .none\n"},
    {"Int?", "for x in [v] {}",
     "0.0 _; x = $: Int?\n"},
    {"(Int, Int)", "for (a, b) in [v] {}",
     "0.0 (_, _); a = $.0: Int; b = $.1: Int\n"},
    {"(Int, Int)", "for (a, _) in [v] {}",
     "0.0 (_, _); a = $.0: Int\n"},
    {"(Int, Int)", "for case (let a, 1) in [v] {}",
     "0.0 (_, ~= 1); a = $.0: Int\n"},
    {"(Int, Int)", "for (x, x) in [v] {}",
     "error 1:9 invalid redeclaration of 'x'\n"},
    {"(Int, Int)", "for case let (x, x) in [v] {}",
     "error 1:18 invalid redeclaration of 'x'\n"},
    {"(Int, Int)", "for var p in [v] {}",
     "0.0 _; var p = $: (Int, Int)\n"},
    {"(Int, Int)", "for _ in [v] {}",
     "0.0 _\n"},
    {"(Int, Int)", "for t in [v] where t.0 > 1 {}",
     "0.0 _; t = $: (Int, Int) where\n"},
    {"(a: Int, Int)", "for (a: b, _) in [v] {}",
     "0.0 (_, _); b = $.0: Int\n"},
    {"any Error", "do { try thr() } catch { _ = error }",
     "0.0 _; error = $: any Error default\n"},
    {"any Error", "do { try thr() } catch where true { _ = error } catch {}",
     "0.0 _; error = $: any Error where\n"
     "1.0 _; error = $: any Error default\n"},
    {"any Error", "do { try thr() } catch let e where true { } catch {}",
     "0.0 _; e = $: any Error where\n"
     "1.0 _; error = $: any Error default\n"},
    {"any Error", "do { try thr() } catch is Err { } catch let e as Err { } catch let error { }",
     "0.0 is Err\n"
     "1.0 is Err; e = $.as#1: Err\n"
     "2.0 _; error = $: any Error\n"},
    {"any Error", "do { try thr() } catch Err.a { } catch Err.b(let x) { } catch let Err.b(x) { } catch Err.b(1) { } catch { }",
     "0.0 (.a as Err)\n"
     "1.0 (.b(_) as Err); x = $.as#1.b(0): Int\n"
     "2.0 (.b(_) as Err); x = $.as#2.b(0): Int\n"
     "3.0 (.b(~= 1) as Err)\n"
     "4.0 _; error = $: any Error default\n"},
    {"any Error", "do { try thr() } catch Err.a, Err.b { } catch Err.b(let x), Err.b(let x) where x > 1 { } catch _ { }",
     "0.0 (.a as Err)\n"
     "0.1 (.b(_) as Err)\n"
     "1.0 (.b(_) as Err); x = $.as#2.b(0): Int\n"
     "1.1 (.b(_) as Err); x = $.as#3.b(0): Int where\n"
     "2.0 _\n"},
    {"any Error", "do { try thr() } catch Err.a, where true { } catch { }",
     "0.0 (.a as Err)\n"
     "1.0 _; error = $: any Error default\n"
     "error 1:18 'error' must be bound in every pattern\n"},
    {"any Error", "do { try thr() } catch let error where true, where false { } catch { }",
     "0.0 _; error = $: any Error where\n"
     "0.1 _; error = $: any Error where\n"
     "1.0 _; error = $: any Error default\n"},
    {"any Error", "do { try thr() } catch (let x as Err) { } catch (Err.b(let x)) { } catch { }",
     "0.0 is Err; x = $.as#0: Err\n"
     "1.0 (.b(_) as Err); x = $.as#1.b(0): Int\n"
     "2.0 _; error = $: any Error default\n"},
    {"any Error", "do { try thr() } catch let (e) { }",
     "0.0 _; e = $: any Error\n"},
    {"any Error", "do { try thr() } catch .b(let x) { } catch { }",
     "1.0 _; error = $: any Error default\n"
     "error 1:27 'let' binding pattern cannot appear in an expression\n"},
    {"Err", "do { try thrT() } catch .a { } catch let .b(x) { }",
     "0.0 .a\n"
     "1.0 .b(_); x = $.b(0): Int\n"},
    {"Err", "do { try thrT() } catch let e as Err { }",
     "0.0 _; e = $: Err\n"
     "warning 1:31 'as' test is always true\n"},
    {"Err", "do { try thrT() } catch is Err { }",
     "0.0 _\n"
     "warning 1:25 'is' test is always true\n"},
    {"Err", "do { try thrT() } catch Err.a { } catch Err.b(1) { } catch { }",
     "0.0 .a\n"
     "1.0 .b(~= 1)\n"
     "2.0 _; error = $: Err default\n"},
    {"", "do { try thr() } catch let e as Err { } catch Err.a { } catch Err.b(let x) { } catch let e { }",
     "0.0 is Err; e = $.as#0: Err\n"
     "1.0 (.a as Err)\n"
     "2.0 (.b(_) as Err); x = $.as#2.b(0): Int\n"
     "3.0 _; e = $: unknown\n"},
    {"", "do { try thr() } catch .a { } catch { }",
     "refused: a member pattern needs the type of the matched value\n"},
    {"", "do { try thr() } catch let x? { } catch { }",
     "refused: an optional pattern needs the type of the matched value\n"},
    {"", "do { try thr() } catch { }",
     "0.0 _; error = $: unknown default\n"},
    {"E", "case .c(x: _): break\ndefault: break",
     "0.0 .c(_, _)\n"
     "1.0 _ default\n"},
    {"E", "case .n((q: let t)): break\ndefault: break",
     "0.0 .n(_); t = $.n(0): Int\n"
     "1.0 _ default\n"},
    {"E", "case let .c((a, b)) where a > 1: break\ndefault: break",
     "0.0 .c(_, _); a = $.c(0): Int; b = $.c(1): String where\n"
     "1.0 _ default\n"
     "warning 1:13 enum case 'c' has 2 associated values\n"},
    {"Tok", "case p: break\ndefault: break",
     "refused: cannot tell whether a name in a pattern is a case of the enum or a variable\n"},
    {"Tok", "case .q(1), .q(num): break\ndefault: break",
     "0.0 .q(~= 1)\n"
     "0.1 .q(~= num)\n"
     "1.0 _ default\n"},
    {"Ov", "case .a(y: let v): break\ndefault: break",
     "refused: the enum has several cases named 'a'\n"},
    {"Ov", "case .b: break\ndefault: break",
     "0.0 .b\n"
     "1.0 _ default\n"},
    {"Any", "case Missing.a: break\ndefault: break",
     "refused: the type 'Missing' in a pattern is not known\n"},
    {"Any", "case Optional<Int>.some(let x): break\ndefault: break",
     "0.0 (.some(_) as Int?); x = $.as#0.some(0): Int\n"
     "1.0 _ default\n"},
    {"Any", "case let (x, y) as (Int, Int): break\ndefault: break",
     "0.0 ((_, _) as (Int, Int)); x = $.as#0.0: Int; y = $.as#0.1: Int\n"
     "1.0 _ default\n"},
    {"Any", "case (1 as Int) as Int: break\ndefault: break",
     "0.0 (~= 1 as Int)\n"
     "1.0 _ default\n"
     "warning 1:9 'as' test is always true\n"},
    {"Any", "case is any Error: break\ndefault: break",
     "0.0 is any Error\n"
     "1.0 _ default\n"},
    {"Int", "case is Any: break",
     "0.0 is Any\n"
     "warning 1:6 'is' test is always true\n"},
    {"Int", "case ((1, 2)): break\ndefault: break",
     "1.0 _ default\n"
     "error 1:7 tuple pattern cannot match values of the non-tuple type 'Int'\n"},
    {"Int", "case let \"\\(x)\": break\ndefault: break",
     "1.0 _ default\n"
     "error 1:13 pattern variable binding cannot appear in an expression\n"},
    {"Int", "case let (1): break\ndefault: break",
     "0.0 ~= 1\n"
     "1.0 _ default\n"
     "warning 1:6 'let' pattern has no effect; sub-pattern didn't bind any variables\n"},
    {"G<Int>?", "case .a(let x): break\ncase G.z?: break\ncase G<Int>.a(let x)?: break\ncase let G.a(x)?: break\ndefault: break",
     "0.0 .some(.a(_)); x = $.some(0).a(0): Int\n"
     "1.0 .some(.z)\n"
     "2.0 .some(.a(_)); x = $.some(0).a(0): Int\n"
     "3.0 .some(.a(_)); x = $.some(0).a(0): Int\n"
     "4.0 _ default\n"},
    {"G<Int>?", "case G<Int>.z: break\ndefault: break",
     "1.0 _ default\n"
     "error 1:13 pattern of type 'G<Int>' cannot match 'G<Int>?'\n"},
    {"(E, Tok?)?", "case let (.b(x), .q(y))?: break\ncase (_, .p)?: break\ncase (.a, nil)?: break\ndefault: break",
     "0.0 .some((.b(_), .some(.q(_)))); x = $.some(0).0.b(0): Int; y = $.some(0).1.some(0).q(0): Int\n"
     "1.0 .some((_, .some(.p)))\n"
     "2.0 .some((.a, .none))\n"
     "3.0 _ default\n"},
    {"Cfg", "case let c: break",
     "0.0 _; c = $: Cfg\n"},
    {"Tok", "case Tok.q(let x) where x > 1, Tok.q(let x): break\ndefault: break",
     "0.0 .q(_); x = $.q(0): Int where\n"
     "0.1 .q(_); x = $.q(0): Int\n"
     "1.0 _ default\n"},
    {"Err?", "case .a: break\ncase .b(let n) where n > 1: break\ncase let e?: break\ncase nil: break",
     "0.0 .some(.a)\n"
     "1.0 .some(.b(_)); n = $.some(0).b(0): Int where\n"
     "2.0 .some(_); e = $.some(0): Err\n"
     "3.0 .none\n"},
};

/* ---- A small type table ---- */

typedef struct TestType TestType;
struct TestType {
    const char *name;
    PmTypeInfo info;
    TestType **payload_tuples; /* ENUM: by case */
    TestType *next;
};

typedef struct World {
    Arena *arena;
    const SourceFile *file;
    TestType *types; /* one per name, so that equal types are the same pointer */
} World;

static const char *text(Arena *arena, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static const char *text(Arena *arena, const char *fmt, ...) {
    va_list args, again;
    va_start(args, fmt);
    va_copy(again, args);
    size_t len = (size_t)vsnprintf(NULL, 0, fmt, args) + 1;
    char *out = (char *)arena_alloc(arena, len, 1);
    vsnprintf(out, len, fmt, again);
    va_end(again);
    va_end(args);
    return out;
}

/* The type with this name; `is_new` if its description is still to be filled in. */
static TestType *intern(World *w, const char *name, bool *is_new) {
    for (TestType *t = w->types; t; t = t->next) {
        if (strcmp(t->name, name) == 0) {
            *is_new = false;
            return t;
        }
    }
    TestType *t = ARENA_ALLOC(w->arena, TestType);
    t->name = name;
    t->next = w->types;
    w->types = t;
    *is_new = true;
    return t;
}

typedef struct Generic { /* what the `T` of G<T> stands for */
    StrView name;
    TestType *type;
} Generic;

static TestType *resolve(World *w, const AstType *type, Generic g);

static TestType *optional_of(World *w, TestType *wrapped) {
    bool is_new;
    bool is_any = strncmp(wrapped->name, "any ", 4) == 0;
    TestType *t = intern(w, text(w->arena, is_any ? "(%s)?" : "%s?", wrapped->name), &is_new);
    if (is_new) t->info = (PmTypeInfo){.shape = PM_SHAPE_OPTIONAL, .wrapped = wrapped};
    return t;
}

static TestType *tuple_of(World *w, const PmElem *elems, uint32_t count) {
    const char *name = "(";
    for (uint32_t i = 0; i < count; i++) {
        const TestType *elem = (const TestType *)elems[i].type;
        name = text(w->arena, "%s%s%.*s%s%s", name, i ? ", " : "", (int)elems[i].label.len, elems[i].label.ptr,
                    elems[i].label.len ? ": " : "", elem->name);
    }
    bool is_new;
    TestType *t = intern(w, text(w->arena, "%s)", name), &is_new);
    if (is_new) t->info = (PmTypeInfo){.shape = PM_SHAPE_TUPLE, .elems = elems, .elem_count = count};
    return t;
}

static TestType *resolve_tuple(World *w, const AstType *type, Generic g) {
    uint32_t count = type->as.tuple.elem_count;
    PmElem *elems = ARENA_ALLOC_N(w->arena, PmElem, count + 1);
    for (uint32_t i = 0; i < count; i++) {
        elems[i].label = type->as.tuple.elems[i].label;
        elems[i].type = resolve(w, type->as.tuple.elems[i].type, g);
        if (!elems[i].type) return NULL;
    }
    return tuple_of(w, elems, count);
}

static void fill_enum(World *w, TestType *t, const AstDecl *decl, Generic g) {
    PmCase *cases = NULL;
    uint32_t count = 0;
    for (int pass = 0; pass < 2; pass++) {
        if (pass) cases = ARENA_ALLOC_N(w->arena, PmCase, count + 1);
        count = 0;
        for (uint32_t m = 0; m < decl->as.type_decl.member_count; m++) {
            const AstDecl *member = decl->as.type_decl.members[m];
            if (member->kind != DECL_ENUM_CASE) continue;
            for (uint32_t i = 0; i < member->as.enum_case.elem_count; i++, count++) {
                const AstEnumCaseElem *elem = &member->as.enum_case.elems[i];
                if (!pass) continue;
                PmElem *payload = ARENA_ALLOC_N(w->arena, PmElem, elem->assoc_count + 1);
                for (uint32_t k = 0; k < elem->assoc_count; k++) {
                    payload[k].label = elem->assoc_params[k].label;
                    payload[k].type = resolve(w, elem->assoc_params[k].type, g);
                }
                cases[count].name = elem->name.name;
                cases[count].payload = payload;
                cases[count].payload_count = elem->assoc_count;
            }
        }
    }
    t->info.cases = cases;
    t->info.case_count = count;
    t->payload_tuples = ARENA_ALLOC_N(w->arena, TestType *, count + 1);
}

static const AstDecl *find_decl(AstDecl **decls, uint32_t count, StrView name) {
    for (uint32_t i = 0; i < count; i++) {
        AstDeclKind kind = decls[i]->kind;
        bool is_type = kind == DECL_ENUM || kind == DECL_STRUCT;
        if (is_type && sv_eq(decls[i]->as.type_decl.name.name, name)) return decls[i];
        if (kind == DECL_TYPEALIAS && sv_eq(decls[i]->as.alias_decl.name.name, name)) return decls[i];
    }
    return NULL;
}

static TestType *resolve_decl(World *w, const AstType *type, const AstDecl *decl, const char *outer, Generic g) {
    if (decl->kind == DECL_TYPEALIAS) return resolve(w, decl->as.alias_decl.aliased_type, (Generic){0});
    StrView name = type->as.named.name.name;
    bool is_generic = decl->as.type_decl.generics.param_count > 0;
    TestType *arg = NULL;
    if (is_generic != (type->as.named.generic_arg_count > 0)) return NULL;
    if (is_generic) arg = resolve(w, type->as.named.generic_args[0], g);
    if (is_generic && !arg) return NULL;
    const char *full = text(w->arena, "%s%.*s", outer, (int)name.len, name.ptr);
    if (arg) full = text(w->arena, "%s<%s>", full, arg->name);
    bool is_new;
    TestType *t = intern(w, full, &is_new);
    if (!is_new || decl->kind != DECL_ENUM) return t;
    t->info.shape = PM_SHAPE_ENUM;
    fill_enum(w, t, decl, is_generic ? (Generic){decl->as.type_decl.generics.params[0].name.name, arg} : g);
    return t;
}

static TestType *resolve_name(World *w, const AstType *type, Generic g) {
    StrView name = type->as.named.name.name;
    const AstType *base = type->as.named.base;
    bool in_swift = base && base->kind == TYPE_NAMED && sv_eq_cstr(base->as.named.name.name, "Swift");
    if (base && !in_swift) {
        const AstDecl *outer = find_decl(w->file->decls, w->file->decl_count, base->as.named.name.name);
        if (!outer || outer->kind == DECL_TYPEALIAS) return NULL;
        const AstDecl *decl = find_decl(outer->as.type_decl.members, outer->as.type_decl.member_count, name);
        const char *prefix = text(w->arena, "%.*s.", (int)base->as.named.name.name.len, base->as.named.name.name.ptr);
        return decl ? resolve_decl(w, type, decl, prefix, g) : NULL;
    }
    if (g.type && sv_eq(name, g.name)) return g.type;
    if (sv_eq_cstr(name, "Void")) return tuple_of(w, NULL, 0);
    if (sv_eq_cstr(name, "Optional") && type->as.named.generic_arg_count == 1) {
        TestType *wrapped = resolve(w, type->as.named.generic_args[0], g);
        return wrapped ? optional_of(w, wrapped) : NULL;
    }
    const AstDecl *decl = find_decl(w->file->decls, w->file->decl_count, name);
    if (decl) return resolve_decl(w, type, decl, "", g);
    static const char *const known[] = {"Int", "String", "Double", "Bool", "Error", "AnyObject"};
    for (size_t i = 0; i < COUNT(known); i++) {
        if (!sv_eq_cstr(name, known[i])) continue;
        bool is_new;
        TestType *t = intern(w, strcmp(known[i], "Error") == 0 ? "any Error" : known[i], &is_new);
        if (strcmp(known[i], "Bool") == 0) t->info.shape = PM_SHAPE_BOOL;
        return t;
    }
    return NULL;
}

static TestType *resolve(World *w, const AstType *type, Generic g) {
    bool is_new;
    TestType *inner;
    switch (type->kind) {
        case TYPE_NAMED: return resolve_name(w, type, g);
        case TYPE_ANY: return intern(w, "Any", &is_new);
        case TYPE_EXISTENTIAL: return resolve(w, type->as.unary.inner, g);
        case TYPE_TUPLE: return resolve_tuple(w, type, g);
        case TYPE_OPTIONAL:
            inner = resolve(w, type->as.unary.inner, g);
            return inner ? optional_of(w, inner) : NULL;
        case TYPE_ARRAY:
            inner = resolve(w, type->as.unary.inner, g);
            return inner ? intern(w, text(w->arena, "[%s]", inner->name), &is_new) : NULL;
        default: return NULL;
    }
}

static bool type_info(void *user, PmType type, PmTypeInfo *out) {
    (void)user;
    *out = ((const TestType *)type)->info;
    return true;
}

static PmType type_written(void *user, const AstType *type) {
    return resolve((World *)user, type, (Generic){0});
}

static bool type_same(void *user, PmType a, PmType b) {
    (void)user;
    return a == b;
}

static const char *type_text(void *user, PmType type) {
    (void)user;
    return ((const TestType *)type)->name;
}

static PmType type_payload_tuple(void *user, PmType enum_type, uint32_t case_index) {
    const TestType *t = (const TestType *)enum_type;
    const PmCase *c = &t->info.cases[case_index];
    return tuple_of((World *)user, c->payload, c->payload_count);
}

/* Only casts to Any; the table has no classes. */
static bool type_always_casts(void *user, PmType from, PmType to) {
    (void)user;
    return from == to || strcmp(((const TestType *)to)->name, "Any") == 0;
}

static PmTypes world_types(World *w) {
    return (PmTypes){.user = w,
                     .info = type_info,
                     .written = type_written,
                     .same = type_same,
                     .name = type_text,
                     .payload_tuple = type_payload_tuple,
                     .always_casts = type_always_casts};
}

/* ---- From a row to text ---- */

static bool holds_only_cases(const char *t) {
    return strncmp(t, "case ", 5) == 0 || t[0] == '@' || t[0] == '#' || strncmp(t, "default", 7) == 0;
}

static const char *row_source(Arena *arena, const char *name, const Row *row) {
    bool only_cases = holds_only_cases(row->text);
    return text(arena, "func %s(v: %s) {\n%s%s%s\n}\n", name, row->type[0] ? row->type : "Any",
                only_cases ? "switch v {\n" : "", row->text, only_cases ? "\n}" : "");
}

static bool add_statement(PmJob *job, const AstStmt *stmt) {
    switch (stmt->kind) {
        case STMT_SWITCH: return pm_add_switch(job, stmt);
        case STMT_IF:
        case STMT_GUARD: return pm_add_condition(job, &stmt->as.if_stmt.conds[0]);
        case STMT_WHILE: return pm_add_condition(job, &stmt->as.while_stmt.conds[0]);
        case STMT_FOR_IN: return pm_add_for_in(job, stmt);
        case STMT_DO: return pm_add_catches(job, stmt);
        case STMT_LABELED: return add_statement(job, stmt->as.labeled.stmt);
        default: return pm_refuse(job, "the test has no pattern");
    }
}

static const char *place_text(Arena *arena, const PmPlace *place) {
    if (place->kind == PM_PLACE_SUBJECT) return "$";
    const char *base = place_text(arena, place->base);
    const PmTypeInfo *info = place->base->type ? &((const TestType *)place->base->type)->info : NULL;
    if (place->kind == PM_PLACE_ELEM) return text(arena, "%s.%u", base, place->index);
    if (place->kind == PM_PLACE_CAST) return text(arena, "%s.as#%u", base, place->test_id);
    StrView name = sv_from_cstr(place->case_index ? "some" : "none");
    if (info && info->shape == PM_SHAPE_ENUM) name = info->cases[place->case_index].name;
    if (place->index == PM_ALL_PAYLOAD) return text(arena, "%s.%.*s(all)", base, (int)name.len, name.ptr);
    return text(arena, "%s.%.*s(%u)", base, (int)name.len, name.ptr, place->index);
}

static const char *clause_text(Arena *arena, const PmTypes *types, const PmClause *clause) {
    const char *pattern = pm_dump_pattern(arena, types, clause->pat);
    const char *out = text(arena, "%u.%u %s", clause->body, clause->pattern, pattern);
    for (uint32_t i = 0; i < clause->bind_count; i++) {
        const PmBind *bind = &clause->binds[i];
        const char *type = bind->type ? ((const TestType *)bind->type)->name : "unknown";
        out = text(arena, "%s; %s%.*s = %s: %s", out, bind->is_inout ? "inout " : bind->is_var ? "var " : "",
                   (int)bind->name.name.len, bind->name.name.ptr, place_text(arena, bind->place), type);
    }
    return text(arena, "%s%s%s%s\n", out, clause->where ? " where" : "", clause->is_default ? " default" : "",
                clause->is_unknown ? " unknown" : "");
}

/* Every pattern must know its place and type, and each test its own number. */
static bool well_formed(const PmPat *pat, const PmJob *job, bool *seen) {
    if (!pat || !pat->place || pat->type != pat->place->type) return false;
    if (pat->kind == PM_PAT_EXPR || pat->kind == PM_PAT_IS) {
        if (pat->test_id >= job->next_test || seen[pat->test_id]) return false;
        seen[pat->test_id] = true;
    }
    if (pat->kind == PM_PAT_EXPR && !pat->expr) return false;
    for (uint32_t i = 0; i < pat->sub_count; i++) {
        if (!well_formed(pat->subs[i], job, seen) || pat->subs[i]->place->base != pat->place) return false;
    }
    return true;
}

static const char *result_text(Arena *arena, const PmTypes *types, const PmJob *job, bool ok, uint32_t first_line) {
    const char *out = "";
    bool *seen = ARENA_ALLOC_N(arena, bool, job->next_test + 1);
    for (size_t i = 0; i < job->clause_count; i++) {
        if (!well_formed(job->clauses[i].pat, job, seen)) return "malformed pattern";
        out = text(arena, "%s%s", out, clause_text(arena, types, &job->clauses[i]));
    }
    bool has_error = job->error != NULL;
    for (size_t i = 0; i < job->diag_count; i++) {
        const PmDiag *diag = &job->diags[i];
        has_error = has_error || diag->is_error;
        out = text(arena, "%s%s %u:%u %s\n", out, diag->is_error ? "error" : "warning", diag->loc.line - first_line + 1,
                   diag->loc.col, diag->message);
    }
    if (job->error) out = text(arena, "%srefused: %s\n", out, job->error);
    return ok == !has_error ? out : "the result does not fit the messages";
}

static const char *run_row(Arena *arena, const Row *row) {
    const char *source = text(arena, "%s%s", prelude, row_source(arena, "test", row));
    uint32_t first_line = holds_only_cases(row->text) ? 3 : 2;
    for (const char *c = prelude; *c; c++) first_line += *c == '\n';
    ParseResult parsed;
    const SourceFile *file = parse_source_file(arena, source, (uint32_t)strlen(source), &parsed);
    if (!parsed.ok) return text(arena, "syntax error: %s", parsed.first_error.msg);
    World world = {.arena = arena, .file = file};
    PmTypes types = world_types(&world);
    const AstDecl *func = file->decl_count ? file->decls[file->decl_count - 1] : NULL;
    if (!func || func->kind != DECL_FUNC || !func->as.func_decl.param_count || !func->as.func_decl.body_count) {
        return "no statement";
    }
    PmType subject = row->type[0] ? type_written(&world, func->as.func_decl.params[0].type) : NULL;
    if (row->type[0] && !subject) return "unknown subject type";
    PmJob job;
    pm_job_init(&job, arena, &types, PM_FORM_SWITCH, subject);
    bool ok = add_statement(&job, func->as.func_decl.body[0]);
    return result_text(arena, &types, &job, ok, first_line);
}

static void print_quoted(const char *s) {
    char last = 0; /* the second `?` is escaped: `??'` would be a trigraph */
    putchar('"');
    for (; *s; s++) {
        if (*s == '\n') fputs("\\n", stdout);
        else if (*s == '"' || *s == '\\' || (*s == '?' && last == '?')) printf("\\%c", *s);
        else putchar(*s);
        last = *s;
    }
    putchar('"');
}

/* One string literal per line of `s` */
static void print_lines(const char *s) {
    if (!*s) fputs("\"\"", stdout);
    while (*s) {
        const char *end = strchr(s, '\n');
        size_t len = end ? (size_t)(end - s) + 1 : strlen(s);
        char *line = (char *)calloc(len + 1, 1);
        if (!line) abort();
        memcpy(line, s, len);
        fputs("\n     ", stdout);
        print_quoted(line);
        free(line);
        s += len;
    }
}

static int check_rows(bool print) {
    int failures = 0;
    for (size_t i = 0; i < COUNT(rows); i++) {
        Arena arena;
        arena_init(&arena, 1 << 16);
        const char *got = run_row(&arena, &rows[i]);
        if (print) {
            printf("    {\"%s\", ", rows[i].type);
            print_quoted(rows[i].text);
            putchar(',');
            print_lines(got);
            puts("},");
        } else if (strcmp(got, rows[i].expect) != 0) {
            printf("row %zu, %s: %s\n--- expected\n%s", i, rows[i].type, rows[i].text, rows[i].expect);
            printf("--- got\n%s\n", got);
            failures++;
        }
        arena_free(&arena);
    }
    return failures;
}

static void print_swift(void) {
    Arena arena;
    arena_init(&arena, 1 << 16);
    fputs(prelude, stdout);
    for (size_t i = 0; i < COUNT(rows); i++) fputs(row_source(&arena, text(&arena, "t%zu", i), &rows[i]), stdout);
    arena_free(&arena);
}

/* Damaged source: every row again without one of its punctuation characters. What still parses must give a
   well-formed result. */
static int check_damaged_rows(void) {
    int failures = 0;
    size_t runs = 0;
    for (size_t i = 0; i < COUNT(rows); i++) {
        for (size_t at = 0; rows[i].text[at]; at++) {
            if (!strchr("(),.:?_ \"", rows[i].text[at])) continue;
            Arena arena;
            arena_init(&arena, 1 << 16);
            Row row = rows[i];
            row.text = text(&arena, "%.*s%s", (int)at, row.text, row.text + at + 1);
            const char *got = run_row(&arena, &row);
            if (strcmp(got, "malformed pattern") == 0 || strstr(got, "does not fit")) {
                printf("damaged row %zu: %s\n%s\n", i, row.text, got);
                failures++;
            }
            arena_free(&arena);
            runs++;
        }
    }
    printf("pattern_norm: %zu damaged sources\n", runs);
    return failures;
}

/* ---- Sizes, and callers that know little ---- */

static int expect(bool ok, const char *what) {
    if (!ok) printf("failed: %s\n", what);
    return ok ? 0 : 1;
}

typedef struct Fixture {
    Arena arena;
    World world;
    PmTypes types;
    PmJob job;
} Fixture;

static AstExpr *int_expr(Arena *arena) {
    AstExpr *e = ARENA_ALLOC(arena, AstExpr);
    e->kind = EXPR_INT;
    e->as.lit = sv_from_cstr("1");
    return e;
}

static void start(Fixture *f, const char *type_source) {
    arena_init(&f->arena, 1 << 16);
    ParseResult parsed;
    const char *source = text(&f->arena, "%stypealias Subject = %s\n", prelude, type_source);
    const SourceFile *file = parse_source_file(&f->arena, source, (uint32_t)strlen(source), &parsed);
    f->world = (World){.arena = &f->arena, .file = file};
    f->types = world_types(&f->world);
    const AstDecl *alias = f->world.file->decls[f->world.file->decl_count - 1];
    PmType subject = type_written(&f->world, alias->as.alias_decl.aliased_type);
    pm_job_init(&f->job, &f->arena, &f->types, PM_FORM_SWITCH, subject);
}

/* `depth` parentheses around `1` */
static AstPattern *nested(Arena *arena, uint32_t depth, bool as_expr) {
    AstExpr *e = int_expr(arena);
    for (uint32_t i = 0; as_expr && i < depth; i++) {
        AstExpr *outer = ARENA_ALLOC(arena, AstExpr);
        outer->kind = EXPR_TUPLE;
        outer->as.tuple.elems = ARENA_ALLOC(arena, AstCallArg);
        outer->as.tuple.elems->value = e;
        outer->as.tuple.elem_count = 1;
        e = outer;
    }
    AstPattern *pat = ARENA_ALLOC(arena, AstPattern);
    pat->kind = PAT_EXPR;
    pat->as.expr_pat.expr = e;
    for (uint32_t i = 0; !as_expr && i < depth; i++) {
        AstPattern *outer = ARENA_ALLOC(arena, AstPattern);
        outer->kind = PAT_TUPLE;
        outer->as.tuple.elems = ARENA_ALLOC(arena, AstTuplePatElem);
        outer->as.tuple.elems->pat = pat;
        outer->as.tuple.elem_count = 1;
        pat = outer;
    }
    return pat;
}

static int check_nesting(void) {
    int failures = 0;
    for (int as_expr = 0; as_expr < 2; as_expr++) {
        Fixture f;
        start(&f, "Int");
        failures += expect(pm_add_pattern(&f.job, nested(&f.arena, 900, as_expr), NULL, 0, 0), "900 parentheses");
        const AstPattern *deep = nested(&f.arena, 100000, as_expr);
        failures += expect(!pm_add_pattern(&f.job, deep, NULL, 1, 0), "too deep is refused");
        failures += expect(f.job.error && strstr(f.job.error, "too deeply"), "reason for too deep nesting");
        arena_free(&f.arena);
    }
    return failures;
}

/* `let 1 + 1 + ... + 1`: a long chain after `let` is searched for names. */
static int check_long_chain(void) {
    Fixture f;
    start(&f, "Int");
    AstExpr *e = int_expr(&f.arena);
    for (uint32_t i = 0; i < 100000; i++) {
        AstExpr *sum = ARENA_ALLOC(&f.arena, AstExpr);
        sum->kind = EXPR_BINARY;
        sum->as.op_expr.op = sv_from_cstr("+");
        sum->as.op_expr.lhs = e;
        sum->as.op_expr.rhs = int_expr(&f.arena);
        e = sum;
    }
    AstPattern *pat = nested(&f.arena, 0, true);
    pat->as.expr_pat.expr = e;
    int failures = expect(pm_add_pattern(&f.job, pat, NULL, 0, 0), "a long expression");
    AstPattern *let = ARENA_ALLOC(&f.arena, AstPattern);
    let->kind = PAT_VALUE_BINDING;
    let->as.binding.inner = pat;
    failures += expect(!pm_add_pattern(&f.job, let, NULL, 1, 0) && f.job.error, "a long expression after let");
    arena_free(&f.arena);
    return failures;
}

/* A tuple of many elements, each with a name. */
static int check_many_names(void) {
    enum { MANY = 3000 };
    Fixture f;
    start(&f, "Int");
    PmElem *elems = ARENA_ALLOC_N(&f.arena, PmElem, MANY);
    AstTuplePatElem *pats = ARENA_ALLOC_N(&f.arena, AstTuplePatElem, MANY);
    for (uint32_t i = 0; i < MANY; i++) {
        elems[i].type = f.job.subject_type;
        pats[i].pat = ARENA_ALLOC(&f.arena, AstPattern);
        pats[i].pat->kind = PAT_IDENT;
        pats[i].pat->as.ident.name = sv_from_cstr(text(&f.arena, "n%u", i));
    }
    bool is_new;
    TestType *type = intern(&f.world, "many", &is_new);
    type->info = (PmTypeInfo){.shape = PM_SHAPE_TUPLE, .elems = elems, .elem_count = MANY};
    pm_job_init(&f.job, &f.arena, &f.types, PM_FORM_SWITCH, type);
    AstPattern tuple = {.kind = PAT_TUPLE, .as.tuple = {pats, MANY}};
    int failures = expect(pm_add_pattern(&f.job, &tuple, NULL, 0, 0), "many names");
    const PmClause *clause = &f.job.clauses[0];
    failures += expect(f.job.clause_count == 1 && clause->bind_count == MANY, "all names are there");
    for (uint32_t i = 0; i < clause->bind_count; i++) {
        if (clause->binds[i].place->index != i) return failures + expect(false, "names in source order");
    }
    arena_free(&f.arena);
    return failures;
}

static bool knows_nothing(void *user, PmType type, PmTypeInfo *out) {
    (void)user;
    (void)type;
    (void)out;
    return false;
}

static int check_poor_callers(void) {
    Fixture f;
    start(&f, "Int");
    AstIdent name = {.name = sv_from_cstr("x")};
    AstPattern any = {.kind = PAT_IDENT, .as.ident = name};
    AstPattern some = {.kind = PAT_OPTIONAL, .as.optional.inner = &any};
    f.types.info = knows_nothing;
    int failures = expect(pm_add_pattern(&f.job, &any, NULL, 0, 0), "a name needs no description of the type");
    failures += expect(!pm_add_pattern(&f.job, &some, NULL, 1, 0) && f.job.error, "x? needs one");
    arena_free(&f.arena);

    start(&f, "E");
    const char *source = "func f() { switch v { case .c(let all): break } }";
    ParseResult parsed;
    const SourceFile *file = parse_source_file(&f.arena, source, (uint32_t)strlen(source), &parsed);
    f.types.payload_tuple = NULL;
    failures += expect(!pm_add_switch(&f.job, file->decls[0]->as.func_decl.body[0]) && f.job.error,
                       "one name for a payload without payload_tuple");
    arena_free(&f.arena);
    return failures;
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "--swift") == 0) {
        print_swift();
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "--print") == 0) return check_rows(true);
    int failures = check_rows(false);
    failures += check_damaged_rows() + check_nesting() + check_long_chain() + check_many_names() + check_poor_callers();
    printf("pattern_norm: %zu rows, %d failures\n", COUNT(rows), failures);
    return failures ? 1 : 0;
}
