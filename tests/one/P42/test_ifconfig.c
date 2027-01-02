/* `#if`: conditions against the stock compiler, trees against its raw SIL, reasons of refusals, SDK interfaces. */
#include "support.h"
#include "desugar.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#define FRONTEND_FOR(sdk, target) "xcrun swift-frontend -sdk \"$(xcrun --sdk " sdk " --show-sdk-path)\" " \
                                  "-target " target " -module-name Mine "
#define FRONTEND FRONTEND_FOR("iphonesimulator", "arm64-apple-ios26.0-simulator")

/* ---- Conditions ---- */

typedef struct Flags {
    const char *name;
    uint32_t mode;
    const char *defines[4], *features[8];
    bool evolution;
    const char *stock;
    const char *target;     /* NULL: the simulator */
} Flags;

static const Flags k_flags[] = {
    {.name = "mode 5", .mode = 5, .stock = "-swift-version 5"},
    {.name = "mode 6", .mode = 6, .stock = "-swift-version 6"},
    {.name = "flags", .mode = 5, .defines = {"FOO", "DEBUG"}, .evolution = true,
     .features = {"StrictConcurrency", "StrictMemorySafety", "Lifetimes", "ExistentialAny",
                  "StandaloneSwiftAvailability", "BuiltinModule"},
     .stock = "-swift-version 5 -D FOO -D DEBUG -strict-concurrency=complete -strict-memory-safety "
              "-enable-library-evolution -enable-experimental-feature Lifetimes -enable-upcoming-feature ExistentialAny "
              "-enable-experimental-feature StandaloneSwiftAvailability -enable-experimental-feature BuiltinModule"},
    {.name = "macOS", .mode = 6, .stock = "-swift-version 6", .target = "arm64-apple-macosx15.0"},
    {.name = "device", .mode = 6, .stock = "-swift-version 6", .target = "arm64-apple-ios26.0"},
};

typedef struct Lines {
    char **items;
    uint32_t count, cap;
} Lines;

static void add_line(Lines *l, char *line) {
    if (l->count == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 256;
        l->items = realloc(l->items, sizeof(char *) * l->cap);
        if (!l->items) abort();
    }
    l->items[l->count++] = line;
}

static void add_lines(Lines *l, char *text) {
    for (char *line = strtok(text, "\n"); line; line = strtok(NULL, "\n")) add_line(l, line);
}

/* Every name that the stock compiler lists, and more that look like one, asked for in three ways. */
static void add_names(Lines *l, const char *path) {
    char *names = p42_read(path);
    p42_check(names != NULL, "conditions", "there is no list of names, %s", path);
    for (char *n = names ? strtok(names, "\n") : NULL; n; n = strtok(NULL, "\n")) {
        char *line = NULL;
        if (asprintf(&line, "$%s", n) > 0) add_line(l, line);
        if (asprintf(&line, "hasFeature(%s)", n) > 0) add_line(l, line);
        if (asprintf(&line, "hasAttribute(%s)", n) > 0) add_line(l, line);
    }
}

/* One `#if` per line; the stock compiler says which ones hold by a warning with the number. */
static void ask_stock(const Lines *l, const Flags *f, bool *yes) {
    FILE *out = fopen("conditions.swift", "w");
    if (!out) abort();
    for (uint32_t i = 0; i < l->count; i++) fprintf(out, "#if %s\n#warning(\"yes %u\")\n#endif\n", l->items[i], i);
    fclose(out);
    int status;
    const char *target = f->target ? f->target : "arm64-apple-ios26.0-simulator";
    const char *sdk = strstr(target, "macos") ? "macosx" : strstr(target, "simulator") ? "iphonesimulator" : "iphoneos";
    char *text = p42_run(&status, FRONTEND_FOR("%s", "%s") "-typecheck %s conditions.swift 2>&1", sdk, target, f->stock);
    uint32_t errors = 0;
    for (const char *at = text; (at = strstr(at, ": error: ")) != NULL; at++) errors++;
    p42_check(errors == 0, f->name, "the stock compiler reports %u errors", errors);
    for (const char *at = text; (at = strstr(at, "warning: yes ")) != NULL; at++) {
        unsigned number;
        if (sscanf(at, "warning: yes %u", &number) == 1 && number < l->count) yes[number] = true;
    }
    free(text);
}

static bool host_is_swift_6_4(void) {
    static int cached = -1;
    if (cached >= 0) return cached != 0;
    int status = 0;
    char *out = p42_run(&status, "printf '#if compiler(>=6.4.4)\\n#warning(\"SWIFT_6_4_4\")\\n#endif\\n' | "
                                 "xcrun swift-frontend -sdk \"$(xcrun --show-sdk-path)\" -typecheck - 2>&1");
    cached = out && strstr(out, "SWIFT_6_4_4") != NULL;
    free(out);
    return cached != 0;
}

static void test_conditions(void) {
    Lines l = {0};
    char *text = p42_read("conditions.txt");
    p42_check(text != NULL, "conditions", "there is no conditions.txt");
    if (!text) return;
    add_lines(&l, text);
    add_names(&l, "names.txt");
    bool strict_parity = host_is_swift_6_4();
    if (!strict_parity) printf("conditions: host swiftc < 6.4.4; checking all conditions decide cleanly (skipping exact stock parity)\n");
    char *source = NULL;
    for (size_t i = 0; i < sizeof(k_flags) / sizeof(k_flags[0]); i++) {
        const Flags *f = &k_flags[i];
        bool *yes = calloc(l.count, sizeof(bool));
        if (strict_parity) ask_stock(&l, f, yes);
        else {
            FILE *out = fopen("conditions.swift", "w");
            if (!out) abort();
            for (uint32_t k = 0; k < l.count; k++) fprintf(out, "#if %s\n#warning(\"yes %u\")\n#endif\n", l.items[k], k);
            fclose(out);
        }
        free(source);
        source = p42_read("conditions.swift");
        P42Module *m = p42_open((const char *const[]){source}, 1, f->mode, f->defines, f->features);
        if (!m) abort();
        m->options.evolution = f->evolution;
        if (f->target) m->options.target = f->target;
        const SourceFile *sf = m->module.files[0].source;
        uint32_t held = 0;
        p42_check(sf->decl_count == l.count, f->name, "%u of %u conditions", sf->decl_count, l.count);
        for (uint32_t k = 0; k < sf->decl_count && k < l.count; k++) {
            const char *why = "";
            IfAnswer a = one_if_condition(&m->cx, sf->decls[k]->as.if_config.clauses[0].condition, &why);
            if (strict_parity) {
                p42_check(a == (yes[k] ? IF_YES : IF_NO), f->name, "%s: ours %d (%s), stock %d", l.items[k], (int)a, why,
                          yes[k]);
                held += yes[k];
            } else {
                p42_check(a == IF_YES || a == IF_NO, f->name, "%s: undecided (%s)", l.items[k], why);
                held += a == IF_YES;
            }
        }
        printf("conditions, %s: %u, of them %u hold\n", f->name, l.count, held);
        p42_close(m);
        free(yes);
    }
    free(source);
}

/* ---- Trees ---- */

typedef struct Program {
    const char *name, *source;
    const char *defines[4];
    const char *stock;      /* the same defines */
    bool mode_5;
} Program;

static const Program k_programs[] = {
#include "programs_ifconfig.h"
};

static void test_program(const Program *p) {
    P42Module *m = p42_open(&p->source, 1, p->mode_5 ? 5 : 6, p->defines, NULL);
    p42_check(m != NULL, p->name, "does not parse");
    if (!m) return;
    bool ok = one_choose_branches(&m->cx, m->module.files[0].source);
    p42_check(ok, p->name, "refused: %s", m->cx.refusals.count ? m->cx.refusals.items[0].text : "no reason");
    const char *why = NULL, *text = ok ? p42_print(m, 0, &why) : "";
    p42_check(text != NULL, p->name, "cannot be printed: %s", why ? why : "");
    if (ok && text) {
        p42_check(!strstr(text, "#if"), p->name, "a #if is left");
        /* The name of the file is in some constants. */
        mkdir("a", 0777);
        mkdir("b", 0777);
        p42_write("a/x.swift", p->source);
        p42_write("b/x.swift", text);
        int stock_status, status;
        const char *mode = p->mode_5 ? "5" : "6", *more = p->stock ? p->stock : "";
        char *stock = p42_run(&stock_status, "cd a && " FRONTEND "-emit-silgen -swift-version %s %s x.swift 2>/dev/null",
                              mode, more);
        char *ours = p42_run(&status, "cd b && " FRONTEND "-emit-silgen -swift-version %s x.swift 2>errors.txt", mode);
        p42_check(stock_status == 0, p->name, "the stock compiler does not accept the original");
        p42_check(status == 0, p->name, "the stock compiler does not accept our tree (b/errors.txt):\n%s", text);
        if (stock_status == 0 && status == 0) p42_same(p->name, ours, stock);
        free(stock);
        free(ours);
    }
    p42_close(m);
}

/* ---- Refusals ---- */

typedef struct Refusal {
    const char *source, *text;  /* a part of the reason */
    OneWhy why;
} Refusal;

static const Refusal k_refusals[] = {
    {"#if canImport(Foundation, _version: \"bad\")\n#endif\n", "not understood", ONE_WHY_UNKNOWN},
    {"#if canImport(NoSuchModuleAtAll)\n#endif\n", "can be imported", ONE_WHY_UNKNOWN},
    {"#if somethingNew(x)\n#endif\n", "not understood", ONE_WHY_UNKNOWN},
    {"#if true\n#error(\"no\")\n#endif\n", "#error", ONE_WHY_SOURCE},
    {"func f(_ x: Int) {\n  switch x {\n  case 1: break\n  #if true\n  #error(\"no\")\n  #endif\n  default: break\n  }\n}\n",
     "#error", ONE_WHY_SOURCE},
    {"func f(_ x: Int) {\n  switch x {\n  #if true\n  default: break\n  #endif\n  case 1: break\n  }\n}\n",
     "after the default", ONE_WHY_SOURCE},
    {"#sourceLocation(file: \"a\", line: 3)\nlet x = 1\n#sourceLocation()\n", "#sourceLocation", ONE_WHY_UNSUPPORTED},
};

static void test_refusal(const Refusal *r) {
    P42Module *m = p42_open(&r->source, 1, 6, NULL, NULL);
    p42_check(m != NULL, r->text, "does not parse:\n%s", r->source);
    if (!m) return;
    bool ok = one_choose_branches(&m->cx, m->module.files[0].source);
    const OneRefusal *first = m->cx.refusals.count ? &m->cx.refusals.items[0] : NULL;
    p42_check(!ok && first && strstr(first->text, r->text) && first->why == r->why && first->loc.line > 0, r->text,
              "refused %d: %s\n%s", !ok, first ? first->text : "no reason", r->source);
    p42_close(m);
}

/* ---- Modules ---- */

/* What dcl_can_import is asked, seen by its answer. */
static void test_imports(void) {
    static const struct {
        const char *condition;
        bool yes;
    } k_checks[] = {
        {"canImport(Foundation)", true}, {"canImport(Missing)", false}, {"canImport(Darwin.C)", true},
        {"canImport(Foundation, _version: 5)", true}, {"canImport(Foundation, _version: 6.1.2)", false},
        {"canImport(Foundation, _underlyingVersion: 5.1)", false}, {"!canImport(Missing) && canImport(Mine)", true},
    };
    for (size_t i = 0; i < sizeof(k_checks) / sizeof(k_checks[0]); i++) {
        char source[160];
        const char *text = source;
        snprintf(source, sizeof(source), "#if %s\nlet a = 1\n#endif\n", k_checks[i].condition);
        P42Module *m = p42_open(&text, 1, 6, NULL, NULL);
        bool ok = m && one_choose_branches(&m->cx, m->module.files[0].source);
        p42_check(ok || !p42_own_imports, k_checks[i].condition, "refused");
        if (ok && p42_own_imports) p42_check((m->module.files[0].source->decl_count == 1) == k_checks[i].yes, k_checks[i].condition, "wrong");
        if (m) p42_close(m);
    }
}

/* ---- Interfaces of the SDK ---- */

static double seconds(void) {
    struct timespec t;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

/* The options an interface was made with, from its first lines. */
static void read_flags(P42Module *m, const char *text) {
    const char *line = strstr(text, "// swift-module-flags:");
    if (!line) return;
    char *flags = one_alloc(&m->arena, strcspn(line, "\n") + 1);
    memcpy(flags, line, strcspn(line, "\n"));
    ONE_VEC(const char *) features = {0};
    const char *before = "";
    for (char *word = strtok(flags, " "); word; word = strtok(NULL, " ")) {
        if (strcmp(before, "-swift-version") == 0) m->options.language_mode = (uint32_t)atoi(word);
        if (strcmp(before, "-module-name") == 0) m->options.module_name = word;
        if (strcmp(before, "-enable-upcoming-feature") == 0 || strcmp(before, "-enable-experimental-feature") == 0) {
            *ONE_PUSH(&m->arena, &features) = word;
        }
        if (strcmp(word, "-enable-library-evolution") == 0) m->options.evolution = true;
        before = word;
    }
    m->options.features = features.items;
    m->options.feature_count = features.count;
}

static DsWalk find_open_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)scope;
    *(uint32_t *)ctx += (*slot)->kind == DECL_IF_CONFIG;
    return DS_GO;
}

static void test_interfaces(void) {
    int status;
    char *list = p42_run(&status, "find -H \"$(xcrun --sdk iphonesimulator --show-sdk-path)\" -name "
                                  "arm64-apple-ios-simulator.swiftinterface");
    Lines files = {0};
    add_lines(&files, list);
    uint32_t undecided = 0, attributes = 0, other = 0, unread = 0, with_attributes = 0;
    double total = 0;
    size_t bytes = 0;
    for (uint32_t i = 0; i < files.count; i++) {
        char *text = p42_read(files.items[i]);
        if (!text) continue;
        P42Module *m = p42_open((const char *const[]){text}, 1, 5, NULL, NULL);
        if (!m) {
            unread++;
            free(text);
            continue;
        }
        read_flags(m, text);
        double start = seconds();
        one_choose_branches(&m->cx, m->module.files[0].source);
        total += seconds() - start;
        bytes += strlen(text);
        uint32_t here = 0, open = 0;
        for (uint32_t k = 0; k < m->cx.refusals.count; k++) {
            const OneRefusal *r = &m->cx.refusals.items[k];
            if (strstr(r->text, "could not be read")) here++;
            else if (r->why == ONE_WHY_UNKNOWN) {
                undecided++;
                printf("  undecided: %s: %s\n", files.items[i], r->text ? r->text : "");
            } else other++;
        }
        attributes += here;
        with_attributes += here > 0;
        ds_walk_file(&(DsVisitor){.ctx = &open, .decl = find_open_decl}, m->module.files[0].source);
        p42_check(open == 0, files.items[i], "%u #if are left", open);
        p42_close(m);
        free(text);
    }
    printf("interfaces: %u files (%u not parsed), %u conditions not decided, %u branches that could not be read in %u files, "
           "%u other refusals; %.1f MB in %.1f ms\n", files.count, unread, undecided, attributes, with_attributes, other,
           (double)bytes / 1e6, total * 1e3);
    bool strict_parity = host_is_swift_6_4();
    p42_check(files.count > 200 && other == 0 && (!strict_parity || undecided == 0), "interfaces", "see above");
    free(files.items);
    free(list);
}

/* ---- Speed ---- */

static void test_speed(void) {
    double times[2];
    for (uint32_t round = 0; round < 2; round++) {
        uint32_t copies = round ? 40000 : 10000;
        static const char k_part[] = "struct S {\n#if os(iOS)\n  func f(_ x: Int) -> Int {\n    #if FOO\n    return 1\n"
                                     "    #else\n    return x\n    #endif\n  }\n#else\n  var y: Int\n#endif\n}\n";
        char *text = malloc(copies * (sizeof(k_part) - 1) + 1);
        if (!text) abort();
        for (uint32_t i = 0; i < copies; i++) memcpy(text + i * (sizeof(k_part) - 1), k_part, sizeof(k_part));
        P42Module *m = p42_open((const char *const[]){text}, 1, 6, NULL, NULL);
        if (!m) abort();
        double start = seconds();
        bool ok = one_choose_branches(&m->cx, m->module.files[0].source);
        times[round] = (seconds() - start) / (copies * 13) * 1e9;
        p42_check(ok, "speed", "refused");
        p42_close(m);
        free(text);
    }
    printf("speed: %.0f us per 1,000 lines with 130,000 lines, %.0f us with 520,000\n", times[0], times[1]);
    p42_check(times[1] < times[0] * 3, "speed", "the time grows faster than the file");
}

int p42_ifconfig_tests(const char *what) {
    if (!*what || strcmp(what, "conditions") == 0) test_conditions();
    if (!*what || strcmp(what, "trees") == 0) {
        for (size_t i = 0; i < sizeof(k_programs) / sizeof(k_programs[0]); i++) test_program(&k_programs[i]);
        for (size_t i = 0; i < sizeof(k_refusals) / sizeof(k_refusals[0]); i++) test_refusal(&k_refusals[i]);
        test_imports();
    }
    if (!*what || strcmp(what, "interfaces") == 0) test_interfaces();
    if (!*what || strcmp(what, "speed") == 0) test_speed();
    return p42_failures;
}
