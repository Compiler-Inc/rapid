/*
 * random_flow.c: random functions for test_flow.c. They fit the types always; whether a variable is set before it is used,
 * and whether two accesses overlap, is left to chance. The same seed gives the same text.
 *
 * Nothing here says what is right: the stock compiler does (test_flow stock).
 */
#include <stdarg.h>
#include <stdlib.h>

typedef struct Rf {
    FILE *out;
    uint64_t state;
    unsigned vars, names, depth, loops;
    unsigned lets;                  /* a bit for each variable that is a `let` */
    unsigned kinds[8];
    bool accesses;
} Rf;

static unsigned pick(Rf *r, unsigned n) {
    r->state ^= r->state << 13;
    r->state ^= r->state >> 7;
    r->state ^= r->state << 17;
    return (unsigned)((r->state >> 11) % n);
}

static void line(Rf *r, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void line(Rf *r, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    fprintf(r->out, "%*s", (int)(r->depth * 2), "");
    vfprintf(r->out, fmt, args);
    fputc('\n', r->out);
    va_end(args);
}

static void body(Rf *r, unsigned count);
static void overlapping(Rf *r);

static void inside(Rf *r, unsigned most) {
    r->depth++;
    body(r, 1 + pick(r, most));
    r->depth--;
}

/* ---- Is it set? ---- */

static const char *const rf_types[] = {"Int", "String", "(Int, String)", "C", "[Int]"};
static const char *const rf_values[] = {"1", "\"s\"", "(1, \"s\")", "C()", "[1]"};

static void set_or_use(Rf *r) {
    const unsigned v = pick(r, r->vars), kind = r->kinds[v];
    switch (pick(r, 9)) {
    case 0: case 1: case 2: case 3: line(r, "v%u = %s", v, rf_values[kind]); break;
    case 4: case 5: line(r, "use(v%u)", v); break;
    case 6:
        if (kind == 2) line(r, pick(r, 2) ? "v%u.0 = 2" : "v%u.1 = \"t\"", v);
        else line(r, "use(v%u, %u)", v, pick(r, 9));
        break;
    case 7: line(r, kind == 2 ? "use(v%u.%u)" : "let c%u = v%u; use(c%u)", kind == 2 ? v : r->names, kind == 2 ? pick(r, 2) : v, r->names); r->names++; break;
    default:
        if (pick(r, 2) || (r->lets >> v & 1)) line(r, "now { use(v%u) }", v);
        else line(r, "now { v%u = %s }", v, rf_values[kind]);
        break;
    }
}

static void leave(Rf *r) {
    const unsigned how = pick(r, 6);
    if (how == 0 && r->loops) line(r, "break");
    else if (how == 1 && r->loops) line(r, "if b%u { continue }", pick(r, 3));
    else if (how == 2) line(r, "if b%u { return }", pick(r, 3));
    else if (how == 3) line(r, "if b%u { try fail() }", pick(r, 3));
    else if (how == 4) line(r, "guard b%u else { return }", pick(r, 3));
    else if (r->accesses) overlapping(r);
    else set_or_use(r);
}

static void nested(Rf *r) {
    const unsigned loops = r->loops;
    switch (pick(r, 8)) {
    case 0: case 1:
        line(r, "if b%u {", pick(r, 3));
        inside(r, 2);
        if (pick(r, 3)) { line(r, "} else {"); inside(r, 2); }
        line(r, "}");
        break;
    case 2:
        line(r, "switch n {");
        line(r, "case 0:");
        r->loops = 0;                                         /* a break would leave the switch */
        inside(r, 2);
        line(r, "case 1, 2:");
        inside(r, 2);
        line(r, "default:");
        inside(r, 2);
        line(r, "}");
        break;
    case 3:
        line(r, "while more() {");
        r->loops++;
        inside(r, 2);
        line(r, "}");
        break;
    case 4:
        line(r, "for _ in 0..<n {");
        r->loops++;
        inside(r, 2);
        line(r, "}");
        break;
    case 5:
        line(r, "repeat {");
        r->loops++;
        inside(r, 2);
        line(r, "} while more()");
        break;
    case 6:
        line(r, "do {");
        r->depth++;
        line(r, "try fail()");
        r->depth--;
        inside(r, 2);
        line(r, "} catch {");
        inside(r, 2);
        line(r, "}");
        break;
    default:
        line(r, "if let o%u = o {", r->names);
        r->depth++;
        line(r, "use(o%u)", r->names++);
        r->depth--;
        inside(r, 2);
        line(r, "}");
        break;
    }
    r->loops = loops;
}

/* ---- Do they overlap? ---- */

/* A place in variable `v` that holds an Int, and one that holds a struct Q. */
static const char *number_in(Rf *r, char *out, size_t size, unsigned v) {
    static const char *const parts[] = {".a", ".b", ".q.x", ".q.y", ".t.0", ".t.1", ".l[0]", ".l[n]", ".c", ".q.d"};
    snprintf(out, size, "v%u%s", v, parts[pick(r, sizeof parts / sizeof *parts)]);
    return out;
}

static void overlapping(Rf *r) {
    char a[32], b[32];
    const unsigned v = pick(r, r->vars), w = pick(r, 4) ? v : pick(r, r->vars);
    number_in(r, a, sizeof a, v);
    number_in(r, b, sizeof b, w);
    switch (pick(r, 14)) {
    case 0: line(r, "both(&%s, &%s)", a, b); break;
    case 1: line(r, "both(&%s, &v%u.q.x)", a, w); break;
    case 2: line(r, "with(&%s) { use(%s) }", a, b); break;
    case 3: line(r, "with(&%s) { %s = 1 }", a, b); break;
    case 4: line(r, "with(&%s) { with(&%s) { use(v%u.a) } }", a, b, w); break;
    case 5: line(r, "whole(&v%u, &%s)", v, b); break;
    case 6: line(r, "v%u.change(&%s)", v, b); break;
    case 7: line(r, "v%u.change { use(%s) }", v, b); break;
    case 8: line(r, "v%u.q.change(&%s)", v, b); break;
    case 9: line(r, "now { %s = 2 }", a); break;
    case 10: line(r, "%s = after(&%s)", a, b); break;
    case 11: line(r, "three(&%s, &v%u.b, &%s)", a, w, b); break;
    case 12: line(r, "func g%u() { %s += 1 }; with(&%s, g%u)", r->names, b, a, r->names); r->names++; break;
    default: line(r, "with(&v%u.q) { if b0 { use(%s) } else { %s = 3 } }", v, a, b); break;
    }
}

static void body(Rf *r, unsigned count) {
    for (unsigned i = 0; i < count; i++) {
        const unsigned what = pick(r, 10);
        if (what < 3 && r->depth < 4) nested(r);
        else if (what < 4) leave(r);
        else if (r->accesses) overlapping(r);
        else set_or_use(r);
    }
}

static void random_function(Rf *r, unsigned number) {
    r->names = r->lets = r->loops = 0;
    r->depth = 1;
    r->vars = 1 + pick(r, 3);
    fprintf(r->out, "func f%u(_ b0: Bool, _ b1: Bool, _ b2: Bool, _ n: Int, _ o: Int?%s) throws {\n", number,
            r->accesses ? ", _ v0: inout P" : "");
    for (unsigned v = r->accesses ? 1 : 0; v < r->vars; v++) {
        const unsigned kind = r->kinds[v] = pick(r, 5), let = !r->accesses && pick(r, 2);
        r->lets |= let << v;
        if (r->accesses) line(r, "var v%u = P()", v);
        else line(r, "%s v%u: %s", let ? "let" : "var", v, rf_types[kind]);
    }
    body(r, 3 + pick(r, 4));
    fprintf(r->out, "}\n");
}

static void random_program(FILE *out, uint64_t seed, unsigned count, bool accesses) {
    Rf r = {.out = out, .state = seed * 0x9E3779B97F4A7C15u + 1, .accesses = accesses};
    fputs("struct Bad: Error {}\nfunc fail() throws { throw Bad() }\nfunc more() -> Bool { false }\n"
          "func use(_ x: Any, _ n: Int = 0) {}\nfunc now(_ f: () -> Void) { f() }\nfinal class C {}\n", out);
    if (accesses)
        fputs("struct Q {\n  var x = 1, y = 2\n  var d: Int { get { x } set { x = newValue } }\n"
              "  mutating func change(_ n: inout Int) { n += x }\n}\n"
              "struct P {\n  var a = 1, b = 2, q = Q(), t = (1, 2), l = [1, 2]\n  var c: Int { get { a } set { a = newValue } }\n"
              "  mutating func change(_ n: inout Int) { n += a }\n  mutating func change(_ f: () -> Void) { f() }\n}\n"
              "func both(_ a: inout Int, _ b: inout Int) {}\nfunc three(_ a: inout Int, _ b: inout Int, _ c: inout Int) {}\n"
              "func whole(_ p: inout P, _ b: inout Int) {}\nfunc after(_ a: inout Int) -> Int { a }\n"
              "func with<T>(_ x: inout T, _ f: () -> Void) { f() }\n", out);
    for (unsigned i = 0; i < count; i++) random_function(&r, i);
}
