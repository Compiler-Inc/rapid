/*
 * main.c: the tests of package P16.
 *
 *     test_all                        everything, from the top folder of the repository, with the tools of Xcode
 *     test_all names|bridge ...       names.c, bridge.c: demangled symbols of any size
 *     test_all links <nm> <nm>        links.c
 *     test_all text                   text.c
 *
 * names.txt has stock symbols of every kind, each module after a line with its name. What the programs write themselves goes beside the test program.
 */
#include "one.h"
#include "tests.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FOLDER "tests/one/P16/"
#define SWIFTC "xcrun --sdk iphonesimulator swiftc -target arm64-apple-ios17.0-simulator -module-name M -package-name pk " \
               "-parse-as-library"

typedef ONE_VEC(char *) Paths;

static bool run(const char *command) {
    fflush(stdout);
    if (!system(command)) return true;
    printf("failed: %s\n", command);
    return false;
}

static char *object_symbols(Arena *a, const char *self, const char *name, const char *flags) {
    char *base = one_printf(a, "%s.%s", self, name);
    if (!run(one_printf(a, SWIFTC " %s -c " FOLDER "links.swift -o %s.o && xcrun nm -m %s.o > %s.nm", flags, base, base, base)))
        return NULL;
    return one_printf(a, "%s.nm", base);
}

/* One tree for each module of names.txt. */
static bool demangle_modules(Arena *a, const char *self, Paths *out) {
    FILE *in = fopen(FOLDER "names.txt", "r"), *to = NULL;
    if (!in) return false;
    char line[4096];
    while (fgets(line, sizeof line, in)) {
        if (line[0] == '#') {
            if (to) fclose(to);
            char *base = one_printf(a, "%s.%u", self, out->count);
            to = fopen(one_printf(a, "%s.txt", base), "w");
            *ONE_PUSH(a, out) = base;
        } else if (to) {
            fputs(line, to);
        }
    }
    if (to) fclose(to);
    fclose(in);
    for (uint32_t i = 0; i < out->count; i++) {
        const char *base = out->items[i];
        if (!run(one_printf(a, "xcrun swift-demangle -expand < %s.txt > %s.tree", base, base))) return false;
        out->items[i] = one_printf(a, "%s.tree", base);
    }
    return out->count > 0;
}

static int everything(char *self) {
    Arena a;
    arena_init(&a, 0);
    Paths args = {0};
    int bad = 1;
    if (demangle_modules(&a, self, &args)) {
        char **argv = ARENA_ALLOC_N(&a, char *, args.count + 4u);
        argv[0] = self;
        for (uint32_t i = 0; i < args.count; i++) argv[i + 1] = args.items[i];
        bad = names_main((int)args.count + 1, argv) | bridge_main((int)args.count + 1, argv);
    }
    char *plain = object_symbols(&a, self, "plain", ""), *testing = object_symbols(&a, self, "testing", "-enable-testing");
    if (!plain || !testing) bad = 1;
    else bad |= links_main(3, (char *[]){self, plain, testing, NULL});
    bad |= text_main();
    arena_free(&a);
    printf("P16: %s\n", bad ? "FAILED" : "ok");
    return bad;
}

int main(int argc, char **argv) {
    if (argc < 2) return everything(argv[0]);
    if (!strcmp(argv[1], "names")) return names_main(argc - 1, argv + 1);
    if (!strcmp(argv[1], "bridge")) return bridge_main(argc - 1, argv + 1);
    if (!strcmp(argv[1], "links")) return links_main(argc - 1, argv + 1);
    if (!strcmp(argv[1], "text")) return text_main();
    fprintf(stderr, "test_all [names|bridge|links|text ...]\n");
    return 2;
}
