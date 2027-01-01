/* Writes a program that makes every cast between two lists of types, directly and through type parameters.
 *
 * build: clang -std=c11 -O2 -Wall -Wextra -Werror tests/cast_table.c -o cast_table
 * usage: cast_table DIR [FIRST COUNT]; link_diff --rapidc PATH ... DIR
 *
 * FIRST and COUNT choose the source types, counted from 0: the stock compiler needs too long for all of them in one program.
 *
 * For each value of each source type and each target type the program prints what `is`, `as?`, `as!` and the two patterns
 * give: with both types written, with the target as a type parameter, with the source as one, and with both. `as!` is
 * only made where `as?` gives a value, because it would stop the program. main.swift makes the values and is always built
 * by the stock compiler, so the subjects hold the casts and nothing else.
 */
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

typedef struct { const char *type, *values; } Row;

static const char kTypes[] =
    "import Foundation\n"
    "protocol P { var id: Int { get } }\n"
    "protocol Q: AnyObject {}\n"
    "protocol U {}\n"
    "protocol W { func w() -> String }\n"
    "extension Optional: U {}\n"
    "extension Optional: W where Wrapped: W { func w() -> String { \"W?\" } }\n"
    "struct S: P, Hashable { var id = 1 }\n"
    "struct NE { var a = 2 }\n"
    "struct Wa: W { func w() -> String { \"Wa\" } }\n"
    "class C { var c = 3 }\n"
    "final class D: C, P, Q { var id = 4 }\n"
    "enum E: Error { case bad(Int) }\n"
    "struct Box<T> { var item: T }\n"
    "extension Box: P where T: P { var id: Int { item.id } }\n";

/* A type with the values that go into the casts. */
static const Row kRows[] = {
    {"Int", "7"},
    {"Int?", "nil, 8"},
    {"Int??", "nil, .some(nil), 9"},
    {"Int???", "nil, .some(nil), .some(.some(nil)), 10"},
    {"String", "\"s\""},
    {"String?", "nil, \"t\""},
    {"String??", "nil, .some(nil), \"u\""},
    {"Double", "1.5"},
    {"Any", "11, \"v\", Optional<Int>.none as Any, Optional<Int>.some(12) as Any, S(), D(), Wa()"},
    {"Any?", "nil, 13, Optional<Int>.none as Any, Optional<Int>.some(14) as Any, D()"},
    {"Any??", "nil, .some(nil), 15, Optional<Int>.none as Any"},
    {"AnyObject", "C(), D(), NSString(string: \"w\"), NSNumber(value: 16)"},
    {"AnyObject?", "nil, C(), D(), NSString(string: \"x\")"},
    {"AnyHashable", "17, \"y\", S(), AnyHashable(Optional<Int>.none)"},
    {"AnyHashable?", "nil, 18, AnyHashable(Optional<Int>.none)"},
    {"any Equatable", "19, Optional<Int>.none, S()"},
    {"(any Equatable)?", "nil, 20"},
    {"any CustomDebugStringConvertible", "\"z\", Optional<Int>.none, Optional<NE>.none"},
    {"any P", "S(), D(), Box(item: S())"},
    {"(any P)?", "nil, S(), D()"},
    {"any U", "Optional<Int>.none, Optional<S>.some(S())"},
    {"any W", "Wa(), Optional<Wa>.none"},
    {"any Error", "E.bad(21), NSError(domain: \"d\", code: 22)"},
    {"(any Error)?", "nil, E.bad(23)"},
    {"S", "S(id: 24)"},
    {"S?", "nil, S(id: 25)"},
    {"NE?", "nil, NE()"},
    {"Wa?", "nil, Wa()"},
    {"C", "C(), D()"},
    {"C?", "nil, C(), D()"},
    {"C??", "nil, .some(nil), D()"},
    {"D?", "nil, D()"},
    {"E", "E.bad(26)"},
    {"[Int]", "[], [27, 28]"},
    {"[Int]?", "nil, [29]"},
    {"[Any]", "[], [30], [\"a\", 31]"},
    {"[Int?]", "[], [nil, 32], [33]"},
    {"[String: Any]?", "nil, [:], [\"k\": 34], [\"k\": \"b\"]"},
    {"Set<Int>", "[], [35]"},
    {"(Int, String)", "(36, \"c\")"},
    {"(Int, String)?", "nil, (37, \"e\")"},
    {"Any.Type", "Int.self, D.self, Optional<Int>.self"},
    {"C.Type?", "nil, C.self, D.self"},
    {"NSString", "NSString(string: \"f\")"},
    {"NSString?", "nil, NSString(string: \"g\")"},
    {"NSNumber", "NSNumber(value: 38), NSNumber(value: true)"},
    {"Box<Int>?", "nil, Box(item: 39)"},
    {"Box<S>", "Box(item: S())"},
};
enum { ROWS = sizeof kRows / sizeof *kRows };

static FILE *open_file(const char *dir, const char *name) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "w");
    if (!f) { fprintf(stderr, "cast_table: %s: %s\n", path, strerror(errno)); exit(1); }
    return f;
}

/* The five casts of `x` to `to`, as one line of text in `out`. */
static void put_casts(FILE *f, const char *to) {
    fprintf(f,
            "    var out = \"\"\n"
            "    out += x is %1$s ? \"is\" : \"no\"\n"
            "    let soft = x as? %1$s\n"
            "    out += \" as? \" + String(reflecting: soft)\n"
            "    if case .some = soft { out += \" as! \" + String(reflecting: x as! %1$s) }\n"
            "    if case let y as %1$s = x { out += \" let \" + String(reflecting: y) }\n"
            "    if case is %1$s = x { out += \" case\" }\n"
            "    return out\n",
            to);
}

int main(int argc, char **argv) {
    const int first = argc == 4 ? atoi(argv[2]) : 0, count = argc == 4 ? atoi(argv[3]) : ROWS;
    if ((argc != 2 && argc != 4) || first < 0 || first >= ROWS || count < 1) {
        fprintf(stderr, "usage: cast_table DIR [FIRST COUNT], with FIRST below %d\n", ROWS);
        return 1;
    }
    const int end = count < ROWS - first ? first + count : ROWS;
    const char *dir = argv[1];
    if (mkdir(dir, 0755) != 0 && errno != EEXIST) { perror(dir); return 1; }
    FILE *f = open_file(dir, "Types.swift");
    fputs(kTypes, f);
    fclose(f);

    for (int s = first; s < end; s++) {
        char name[32];
        snprintf(name, sizeof name, "Direct%02d.swift", s);
        f = open_file(dir, name);
        fputs("import Foundation\n", f);
        for (int t = 0; t < ROWS; t++) {
            fprintf(f, "func direct_%d_%d(_ x: %s) -> String {\n", s, t, kRows[s].type);
            put_casts(f, kRows[t].type);
            fputs("}\n", f);
        }
        fclose(f);
    }
    f = open_file(dir, "ToParameter.swift");
    fputs("import Foundation\n", f);
    for (int s = first; s < end; s++) {
        fprintf(f, "func to_%d<T>(_ x: %s, _: T.Type) -> String {\n", s, kRows[s].type);
        put_casts(f, "T");
        fprintf(f, "}\nfunc toOptional_%d<T>(_ x: %s, _: T.Type) -> String {\n", s, kRows[s].type);
        put_casts(f, "T?");
        fputs("}\n", f);
    }
    fclose(f);
    f = open_file(dir, "FromParameter.swift");
    fputs("import Foundation\n", f);
    for (int t = 0; t < ROWS; t++) {
        fprintf(f, "func from_%d<S0>(_ x: S0) -> String {\n", t);
        put_casts(f, kRows[t].type);
        fprintf(f, "}\nfunc fromOptional_%d<S0>(_ x: S0?) -> String {\n", t);
        put_casts(f, kRows[t].type);
        fputs("}\n", f);
    }
    fclose(f);
    f = open_file(dir, "Both.swift");
    fputs("func both<S0, T>(_ x: S0, _: T.Type) -> String {\n", f);
    put_casts(f, "T");
    fputs("}\nfunc bothOptional<S0, T>(_ x: S0?, _: T.Type) -> String {\n", f);
    put_casts(f, "T");
    fputs("}\n", f);
    fclose(f);

    f = open_file(dir, "main.swift");
    fputs("import Foundation\n"
          "// What an object prints of its address is another one in each run.\n"
          "func put(_ parts: String...) {\n"
          "    let text = parts.joined(separator: \" \")\n"
          "    print(text.replacingOccurrences(of: \"0x[0-9a-f]+\", with: \"0x\", options: .regularExpression))\n}\n", f);
    for (int s = first; s < end; s++) {
        fprintf(f, "@_optimize(none) func run_%d() {\n    let values: [%s] = [%s]\n    for (i, x) in values.enumerated() {\n", s, kRows[s].type,
                kRows[s].values);
        fprintf(f, "        let from = \"%s #\\(i) to \"\n", kRows[s].type);
        for (int t = 0; t < ROWS; t++) {
            const char *to = kRows[t].type;
            fprintf(f, "        put(from + \"%s: direct\", direct_%d_%d(x))\n", to, s, t);
            fprintf(f, "        put(from + \"%s: to T\", to_%d(x, (%s).self))\n", to, s, to);
            fprintf(f, "        put(from + \"%s: to T?\", toOptional_%d(x, (%s).self))\n", to, s, to);
            fprintf(f, "        put(from + \"%s: from S\", from_%d(x))\n", to, t);
            fprintf(f, "        put(from + \"%s: from S?\", fromOptional_%d(x))\n", to, t);
            fprintf(f, "        put(from + \"%s: both\", both(x, (%s).self), \"|\", bothOptional(x, (%s).self))\n", to, to, to);
        }
        fputs("    }\n}\n", f);
    }
    for (int s = first; s < end; s++) fprintf(f, "run_%d()\n", s);
    fclose(f);
    return 0;
}
