/*
 * measure_clusters.c: asks the stock compiler which texts it takes as one Character, for every code point, and prints
 * the classes of compiler/text_cluster.c. Run it again when the stock compiler changes:
 *
 *     cc -std=c11 -O2 tools/measure_clusters.c -o /tmp/mc && /tmp/mc <jobs> > compiler/text_cluster_table.inc
 *
 * The rule of the stock compiler for literals looks at two neighbours at a time. So one test for each neighbour that
 * can tell two classes apart gives the class of a code point. Each test is a call with two overloads, one for a
 * Character and a worse one for any text; the generated SIL names the one that was chosen.
 */
#define _DARWIN_C_SOURCE
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

enum { TOP = 0x110000, CHUNK = 0x2000 };

typedef struct Test { const char *before, *after; uint32_t end; } Test;

/* Letters, marks and what stands in front of everything are tested everywhere, the rest where such letters can be. */
static const Test tests[] = {
    {"a", "", TOP}, {"", "\\u{301}", TOP}, {"", "a", TOP},
    {"", "\\u{1161}", 0x20000}, {"", "\\u{11A8}", 0x20000}, {"\\u{1100}", "", 0x20000}, {"\\u{1161}", "", 0x20000},
    {"\\u{11A8}", "", 0x20000}, {"\\u{1F1E9}", "", 0x20000}, {"\\r", "", 0x20000},
};
enum { TESTS = sizeof tests / sizeof *tests };

/* What a code point answers, test by test; the first line that fits counts. Another answer means that the rule of the
 * compiler is no longer the one that text_cluster.c has. */
static const struct { const char *name; uint32_t bits; uint32_t from; } classes[] = {
    {"OTHER", 0x002, 0}, {"CONTROL", 0x000, 0}, {"LF", 0x200, 0}, {"EXTEND", 0x1E3, 0}, {"EXTEND", 0x003, 0x20000},
    {"JOINER", 0x1FF, 0}, {"FLAG", 0x102, 0}, {"HANGUL_L", 0x02A, 0}, {"HANGUL_V", 0x07A, 0}, {"HANGUL_T", 0x0D2, 0},
    {"HANGUL_LV", 0x03A, 0}, {"HANGUL_LVT", 0x032, 0}, {"MODIFIER", 0x3E3, 0}, {"TAG", 0x001, 0x20000},
};

static const char *class_of(uint32_t c, uint32_t bits) {
    for (size_t i = 0; i < sizeof classes / sizeof *classes; ++i)
        if (classes[i].bits == bits && c >= classes[i].from) return classes[i].name;
    return NULL;
}

/* The code points that the stock compiler takes in an escape: these 32 are no scalars for it, other noncharacters are. */
static bool is_scalar(uint32_t c) { return (c < 0xD800 || c >= 0xE000) && (c < 0xFDD0 || c > 0xFDEF); }

static void write_source(const char *path, const Test *t, uint32_t from) {
    FILE *f = fopen(path, "w");
    if (!f) exit(2);
    fputs("struct Z: ExpressibleByStringLiteral { init(stringLiteral: String) {} }\n"
          "func p(_: Character) {}\n@_disfavoredOverload func p(_: Z) {}\nfunc all() {\n", f);
    for (uint32_t c = from; c < from + CHUNK; ++c)
        if (is_scalar(c)) fprintf(f, "p(\"%s\\u{%x}%s\")\n", t->before, c, t->after);
    fputs("}\n", f);
    if (fclose(f)) exit(2);
}

static bool run_chunk(uint8_t (*joins)[TOP], uint32_t test, uint32_t from) {
    char path[64], command[512], line[4096];
    snprintf(path, sizeof path, "/tmp/clusters.%d.swift", (int)getpid());
    write_source(path, &tests[test], from);
    snprintf(command, sizeof command, "xcrun swiftc -frontend -emit-silgen -sdk \"$(xcrun --sdk macosx --show-sdk-path)\" "
             "-swift-version 6 -parse-as-library -module-name M %s", path);
    FILE *f = popen(command, "r");
    if (!f) return false;
    uint32_t c = from;
    while (fgets(line, sizeof line, f)) {
        if (!strstr(line, "= function_ref @$s1M1pyy")) continue;
        while (c < from + CHUNK && !is_scalar(c)) ++c;
        if (c < from + CHUNK) joins[test][c] = strstr(line, "@$s1M1pyySJF") ? 1 : 2;
        ++c;
    }
    const bool ok = !pclose(f);
    unlink(path);
    for (c = from; c < from + CHUNK; ++c)
        if (is_scalar(c) && !joins[test][c]) return false;
    return ok;
}

int main(int argc, char **argv) {
    const uint32_t jobs = argc > 1 ? (uint32_t)atoi(argv[1]) : 4u;
    uint8_t (*joins)[TOP] = mmap(NULL, (size_t)TESTS * TOP, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
    if (joins == MAP_FAILED || !jobs) return 2;
    for (uint32_t j = 0; j < jobs; ++j) {
        if (fork()) continue;
        uint32_t n = 0;
        for (uint32_t t = 0; t < TESTS; ++t)
            for (uint32_t from = 0; from < tests[t].end; from += CHUNK)
                if (n++ % jobs == j && !run_chunk(joins, t, from) && !run_chunk(joins, t, from)) _exit(1);
        _exit(0);
    }
    bool ok = true;
    for (int status; wait(&status) > 0;) ok = ok && !status;
    if (!ok) {
        fputs("a run of the stock compiler failed\n", stderr);
        return 1;
    }
    /* One line for each run of code points of a class, without the letters that stand alone. */
    const char *before = "OTHER";
    uint32_t start = 0, last = 0;
    for (uint32_t c = 0; c <= TOP; ++c) {
        if (c < TOP && !is_scalar(c)) continue;
        uint32_t bits = 0;
        for (uint32_t t = 0; t < TESTS && c < TOP; ++t) bits |= (uint32_t)(joins[t][c] == 1) << t;
        const char *now = c == TOP ? "end" : class_of(c, bits);
        if (!now) {
            fprintf(stderr, "U+%04X answers 0x%03X, which is no known class\n", c, bits);
            return 1;
        }
        if (strcmp(now, before)) {
            if (strcmp(before, "OTHER")) printf("{0x%04X, 0x%04X, %s},\n", start, last, before);
            start = c;
        }
        before = now;
        last = c;
    }
    return 0;
}
