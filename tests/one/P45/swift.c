/*
 * swift.c: the random programs as Swift. Ours.swift has the functions, main.swift the types and the calls: every function runs
 * several times, and `cond` answers the same way whoever compiled it.
 */
#include "shape.h"

static const char *const names[] = {[KIND_SOLO] = "Solo", [KIND_OBJ] = "Obj", [KIND_QUAD] = "Quad", [KIND_OUTER] = "Outer"};

static const char prelude[] =
    "nonisolated(unsafe) var made = 0\nnonisolated(unsafe) var state: UInt64 = 0\n"
    "func next() -> Int { made += 1; return made }\n"
    "func say(_ s: String) { print(s, terminator: \" \") }\n"
    "func cond() -> Bool { state = state &* 6364136223846793005 &+ 1442695040888963407; return (state >> 33) % 2 == 1 }\n"
    "struct Stop: Error {}\n"
    "func may() throws { if cond() { throw Stop() } }\n"
    "struct Solo: ~Copyable { let n: Int; init() { n = next() }; deinit { say(\"-\\(n)\") } }\n"
    "final class Obj { let n: Int; init() { n = next() }; deinit { say(\"-\\(n)\") } }\n"
    "struct Quad: ~Copyable { var a: Solo; var b: Solo; var c: Solo; var d: Solo }\n"
    "struct Outer: ~Copyable { var q: Quad; var z: Solo }\n"
    "func makeSolo() -> Solo { Solo() }\nfunc makeObj() -> Obj { Obj() }\nfunc makeQuad() -> Quad { Quad(a: Solo(), b: Solo(), c: Solo(), d: Solo()) }\n"
    "func makeOuter() -> Outer { Outer(q: makeQuad(), z: Solo()) }\n"
    "func eat(_ x: consuming Solo) { say(\"eat\") }\nfunc eat(_ x: consuming Obj) { say(\"eat\") }\n"
    "func eat(_ x: consuming Quad) { say(\"eat\") }\nfunc eat(_ x: consuming Outer) { say(\"eat\") }\n"
    "func look(_ x: borrowing Solo) { say(\"look\") }\nfunc look(_ x: borrowing Obj) { say(\"look\") }\n"
    "func look(_ x: borrowing Quad) { say(\"look\") }\nfunc look(_ x: borrowing Outer) { say(\"look\") }\n"
    "func step() { say(\"x\") }\nfunc end() { say(\"e\") }\n"
    "func run(_ n: Int, _ text: String, _ f: () throws -> Void) {\n"
    "    for k in 0..<12 {\n"
    "        made = 0; state = UInt64(n * 100 + k) &* 0x9e3779b97f4a7c15\n"
    "        do { try f() } catch { say(\"k\") }\n"
    "        print(\"|\", n, text)\n"
    "    }\n"
    "}\n";

/* One use; returns what stands behind it. */
static const char *write_use(FILE *to, const char *at, Kind kind) {
    const char *var = "x", *type = names[kind];
    char path[8] = "";
    if (*at == '\'') { var = "y"; at++; }
    for (; *at == '.'; at += 2) {
        strncat(path, at, 2);
        type = at[1] == 'q' ? "Quad" : "Solo";
    }
    switch (*at) {
    case 'T': fprintf(to, "_ = consume %s%s; ", var, path); break;
    case 'E': fprintf(to, kind == KIND_OBJ ? "eat(consume %s%s); " : "eat(%s%s); ", var, path); break;
    case 'U': fprintf(to, "look(%s%s); ", var, path); break;
    default: fprintf(to, "%s%s = make%s(); ", var, path, type); break;
    }
    return at + 1;
}

static void write_function(FILE *to, const Sample *s, uint32_t number) {
    fprintf(to, "func f%u() throws { ", number);
    for (uint32_t k = 0; k < s->count; k++) {
        const char *type = names[s->kind];
        fprintf(to, s->text[k] == 'V' ? "var %s: %s = make%s(); " : "var %s: %s; ", k ? "y" : "x", type, type);
    }
    for (const char *at = s->text + s->count; *at;) {
        if (strchr("'.TEU=", *at)) { at = write_use(to, at, s->kind); continue; }
        switch (*at++) {
        case '(': fputs("if cond() { ", to); break;
        case '|': fputs("} else { ", to); break;
        case ')': case ']': fputs("}; ", to); break;
        case '[': fputs("while cond() { ", to); break;
        case '!': fputs("break ", to); break;
        case '^': fputs("continue ", to); break;
        case 'R': fputs("return ", to); break;
        case '?': fputs("try may(); ", to); break;
        case 'e': fputs("end(); ", to); break;
        default: fputs("step(); ", to); break;
        }
    }
    fputs("}\n", to);
}

static FILE *open_in(const char *folder, const char *name) {
    char path[4096];
    snprintf(path, sizeof path, "%s/%s", folder, name);
    FILE *f = fopen(path, "w");
    if (!f) perror(path);
    return f;
}

typedef struct Files { FILE *ours, *calls; uint32_t count; } Files;

static bool begin_files(Files *f, const char *folder) {
    *f = (Files){.ours = open_in(folder, "Ours.swift")};
    f->calls = f->ours ? open_in(folder, "main.swift") : NULL;
    if (f->calls) fputs(prelude, f->calls);
    return f->calls != NULL;
}

static void add_sample(Files *f, const Sample *s) {
    write_function(f->ours, s, f->count);
    fprintf(f->calls, "run(%u, \"%s\", f%u)\n", f->count, s->text, f->count);
    f->count++;
}

static bool end_files(Files *f) {
    const bool written = !fclose(f->ours);
    return !fclose(f->calls) && written;
}

bool write_swift(const char *folder, uint32_t programs, uint64_t seed) {
    Dice d = {seed};
    Files f;
    if (!begin_files(&f, folder)) return false;
    while (f.count < programs) {
        const Sample s = random_sample(&d);
        if (!sample_is_wrong(&s, 20000)) add_sample(&f, &s);
    }
    return end_files(&f);
}

/* Each text begins with the first letter of its type: S, O(bj), Q or N(ested). */
bool write_swift_texts(const char *folder, char *const *texts, uint32_t count) {
    Files f;
    if (!begin_files(&f, folder)) return false;
    for (uint32_t n = 0; n < count; n++) {
        const char letter = texts[n][0];
        Sample s = {.kind = letter == 'S' ? KIND_SOLO : letter == 'O' ? KIND_OBJ : letter == 'Q' ? KIND_QUAD : KIND_OUTER};
        snprintf(s.text, sizeof s.text, "%s", texts[n] + 1);
        while (s.count < 2 && (s.text[s.count] == 'V' || s.text[s.count] == 'D')) s.count++;
        add_sample(&f, &s);
    }
    return end_files(&f);
}
