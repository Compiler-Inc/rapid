/* Interpolated strings, from the source to the typed tree, against what the stock compiler does with the same programs.
 * RAPIDC_SDK_IMAGE names the image; without one only that nothing is made up is tested. */
#include "check.h"
#include "pipe.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Program {
    const char *source;
    const char *has[3];         /* in the tree, or in the reasons if `refused` */
    const char *hasnt;          /* not in the tree */
    bool refused;
} Program;

#define OWN(params) "ref=@\"M.(Swift.DefaultStringInterpolation).appendInterpolation(" params
#define LIBRARY "ref=@\"Swift.DefaultStringInterpolation.appendInterpolation(_:)\"#"
#define EXTEND "extension DefaultStringInterpolation { mutating func appendInterpolation"
#define KIND "struct L: ExpressibleByStringInterpolation {\n  struct StringInterpolation: StringInterpolationProtocol {\n" \
    "    var n = 0\n    init(literalCapacity: Int, interpolationCount: Int) {}\n" \
    "    mutating func appendLiteral(_ s: String) {}\n" \
    "    mutating func appendInterpolation(l: L) { n += l.n + 1 }\n" \
    "    mutating func appendInterpolation(l: Int) { n += l }\n  }\n" \
    "  let n: Int\n  init(stringLiteral: String) { n = 0 }\n" \
    "  init(stringInterpolation: StringInterpolation) { n = stringInterpolation.n }\n}\n"

static const Program programs[] = {
    /* The usual type of a literal outside is taken first, as everywhere in the language. */
    {"print([1, 2].map { \"\\($0)\" })\n", {LIBRARY, "subs=\"<Swift.Int>\"", "ref=@\"Swift.String.init(stringInterpolation:)"}, NULL, false},
    {"print([\"a\", \"b\"].reduce(\"\") { \"\\($0)\\($1)\" })\n", {LIBRARY, "subs=\"<Swift.String>\""}, NULL, false},
    {"func f(_ x: Double) -> String { \"d\" }\nfunc f<T>(_ x: T) -> String { \"g\" }\nprint([1, 2].map { \"\\(f($0))\" })\n",
     {"ref=@\"M.f(_:)\"#\"($0_0) -> Swift.String\""}, "ref=@\"M.f(_:)\"#\"(Swift.Double) -> Swift.String\"", false},
    {"func pair<T>(_ a: (T) -> String, _ b: T) -> String { a(b) }\nprint(pair({ \"\\($0)\" }, 2.5))\n",
     {LIBRARY, "subs=\"<Swift.Double>\""}, "ref=@\"Swift.DefaultStringInterpolation.appendInterpolation(_:)\"#\"($0_0) -> ()\" subs=\"<Swift.Int>\"", false},

    /* A choice that rests on a type that is still open, or that decides about it, is none. */
    {"func f(_ x: Double) -> String { \"d\" }\nfunc f<T>(_ x: T) -> String { \"g\" }\n"
     "func two<T>(_ a: (T) -> String, _ b: () -> T) -> String { a(b()) }\nprint(two({ \"\\(f($0))\" }, { 7 }))\n",
     {"still open"}, NULL, true},
    {EXTEND "(_ v: Double, digits n: Int) { appendLiteral(\"own\") } }\nprint([1, 2].map { \"\\($0, digits: 1)\" })\n",
     {"another type for a literal around it"}, NULL, true},
    {"func g<T>(_ x: T, _ y: T) -> T { x }\nprint([1, 2].map { \"\\(g($0, 2.5))\" })\n", {"interpolated string"}, NULL, true},

    /* The better function counts; that of the module only if both take the same. */
    {EXTEND "<T>(_ v: T) { appendLiteral(\"own\") } }\nprint(\"\\(1)\")\n", {LIBRARY}, OWN("_:)"), false},
    {EXTEND "<T>(_ v: T) { appendLiteral(\"own\") } }\nstruct Q {}\nprint(\"\\(Q())\")\n", {OWN("_:)")}, LIBRARY, false},
    {EXTEND "<T: CustomStringConvertible>(_ v: T) { appendLiteral(\"own\") } }\nprint(\"\\(1)\")\n", {OWN("_:)")}, LIBRARY, false},
    {EXTEND "(_ v: Int) { appendLiteral(\"own\") } }\nprint(\"\\(1)\", \"\\(1.5)\")\n", {OWN("_:)"), LIBRARY}, NULL, false},
    {EXTEND "<T: Hashable>(_ v: T) { appendLiteral(\"own\") } }\nprint(\"\\(1)\")\n", {"which function"}, NULL, true},

    /* A value that needs a context gets it from the parameters. */
    {"enum Color { case red, blue }\n" EXTEND "(_ c: Color) { appendLiteral(\"color\") } }\nprint(\"\\(.red)\")\n",
     {OWN("_:)"), "ref=@\"M.Color.red\""}, LIBRARY, false},
    {"enum Color { case red, blue }\nprint(\"\\(.red)\")\n", {"which function"}, NULL, true},

    /* Other types than String. */
    {"func f(_ s: Substring) -> Int { s.count }\nprint(f(\"\\(12)\"))\n",
     {"subs=\"<Swift.Substring>\"", "init(stringInterpolation:)"}, "ref=@\"Swift.String.init(stringInterpolation:)", false},
    {KIND "func g(_ l: L) -> Int { l.n }\nprint(g(\"a\\(l: \"b\\(l: 2)\")\"))\n",
     {"ref=@\"M.L.init(stringInterpolation:)\"", "ref=@\"M.L.StringInterpolation.appendInterpolation(l:)\"#\"(M.L) -> ()\"",
      "ref=@\"M.L.StringInterpolation.appendInterpolation(l:)\"#\"(Swift.Int) -> ()\""}, NULL, false},

    /* The names by which a module chooses its literal types count at the top of a file, and for plain literals too. */
    {"typealias IntegerLiteralType = Double\nfunc f() -> Double { 1 }\n", {"its own type for literals"}, NULL, true},
    {"typealias StringLiteralType = Substring\nfunc f() -> String { \"\\(1)\" }\n", {"its own type for literals"}, NULL, true},
    {"struct S { typealias IntegerLiteralType = Double }\nprint(\"\\(1)\")\n", {"subs=\"<Swift.Int>\""}, NULL, false},
};

/* The tree as text, and the reasons as comments after it. The module keeps the options, so they have to outlive it. */
static char *dump(Arena *arena, const char *source, const char *image) {
    static const char *all[ONE_CAP_COUNT];
    uint32_t count = 0;
    for (int c = 0; c < ONE_CAP_COUNT; ++c) all[count++] = one_cap_name((OneCap)c);
    OneOptions options = {.module_name = "M", .target = "arm64-apple-ios26.0-simulator", .platform = 7, .min_os = 0x1A0000,
                          .sdk_version = 0x1A0000, .sdk_image_path = image, .language_mode = 6,
                          .open_caps = all, .open_cap_count = count};
    OneInput file = {"main.swift", source, strlen(source)};
    const char *why = NULL;
    OneModule *m = pipe_open(&options, &file, 1, &why);
    if (!m) {
        if (image) fprintf(stderr, "no module: %s\n", why ? why : "");
        return NULL;
    }
    OneText out = {arena, NULL, 0, 0};
    (void)pipe_dump(m, 0, "tt", &out);
    char *text = one_printf(arena, "%.*s", (int)out.count, out.items);
    pipe_close(m);
    return text;
}

/* The reasons follow the tree as comments. */
static bool has_reason(const char *text) {
    for (const char *line = strstr(text, "// tree, "); line; line = strstr(line + 1, "// tree, "))
        if (strncmp(line, "// tree, closed", 15)) return true;
    return false;
}

static void test_programs(const char *image) {
    for (size_t i = 0; i < sizeof(programs) / sizeof(*programs); ++i) {
        const Program *p = &programs[i];
        Arena arena;
        arena_init(&arena, 65536);
        const char *text = dump(&arena, p->source, image);
        bool ok = CHECK(text) && CHECK(has_reason(text) == p->refused);
        for (size_t k = 0; text && k < 3 && p->has[k]; ++k) ok = CHECK(strstr(text, p->has[k])) && ok;
        if (text && p->hasnt) ok = CHECK(!strstr(text, p->hasnt)) && ok;
        if (text && !ok) fprintf(stderr, "---- %s---- %s\n", p->source, text);
        arena_free(&arena);
    }
}

/* Custom strings in each other: no string is tried again for every try of the one around it. */
static void test_nesting(const char *image) {
    enum { DEPTH = 24 };
    char source[4096] = KIND "func g(_ l: L) -> Int { l.n }\nfunc g(_ l: Int) -> Int { l }\nprint(g(";
    for (int i = 0; i < DEPTH; ++i) strcat(source, "\"\\(l: ");
    strcat(source, "\"x\"");
    for (int i = 0; i < DEPTH; ++i) strcat(source, ")\"");
    strcat(source, "))\n");
    Arena arena;
    arena_init(&arena, 65536);
    const char *text = dump(&arena, source, image);
    CHECK(text && !has_reason(text));
    arena_free(&arena);
}

/* Without the declarations of the library no call can be chosen, and none may be made up. */
static void test_no_image(void) {
    Arena arena;
    arena_init(&arena, 65536);
    const char *text = dump(&arena, "print(\"\\(1)\")\n", NULL);
    CHECK(!text || !strstr(text, "stringInterpolation"));
    arena_free(&arena);
}

int main(void) {
    const char *image = getenv("RAPIDC_SDK_IMAGE");
    test_no_image();
    if (image) {
        test_programs(image);
        test_nesting(image);
    } else puts("no RAPIDC_SDK_IMAGE: only that nothing is made up is tested");
    return check_done("strings");
}
