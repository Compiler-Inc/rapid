/* sdk_load_order: do the header tables have the types that a real program sees?
 * usage: sdk_load_order <work directory> <sdk> <target> <toolchain bin> <cache> <jobs> [module ...]
 *        sdk_load_order                 the small test
 * The type of a C declaration can depend on what else is loaded: CGFloat is Double without CoreGraphics. The stock
 * compiler is asked for the type of each function, variable and init of <M>.clang.tsv, with M alone and with UIKit
 * loaded too. Where the answers differ, the table must have the second one: each word that only the second has, and
 * none that only the first has. Status 1 when a row has not, unless it is one of the exceptions below.
 * Links with sdk/{sdk_build,sdk_json}.c and compiler/{arena,ast,lexer,parser}.c as the extractor does. */
#include "../sdk/sdk_build.h"

#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

/* A pointer to a C record that the module only declares: OpaquePointer until the header with the record is loaded. */
static const char *const exceptions[][2] = {
    { "ObjectiveC", "objc_addLoadImageFunc(_:)" },
    { "ObjectiveC", "objc_copyImageHeaders(_:)" },
    { "_DarwinFoundation3", "searchfs(_:_:_:_:_:_:)" },
};

typedef struct Ask {
    const char *work, *sdk, *target, *bin, *cache, *tmp;
} Ask;

typedef struct Row { const char *path, *decl, *alone, *loaded; } Row;

typedef struct Rows { Arena arena; Row *items; uint32_t count, cap; } Rows;

static void no_memory(void) { fprintf(stderr, "sdk_load_order: out of memory\n"); exit(2); }

static char *format(Arena *a, const char *one, const char *two, const char *three, const char *four) {
    size_t n = strlen(one) + strlen(two) + strlen(three) + strlen(four) + 1;
    char *s = arena_alloc(a, n, 1);
    snprintf(s, n, "%s%s%s%s", one, two, three, four);
    return s;
}

static bool is_word(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

static bool has(const char *text, const char *word, size_t n) {
    for (const char *p = text; *p; p++)
        if ((p == text || !is_word(p[-1])) && !strncmp(p, word, n) && !is_word(p[n])) return true;
    return false;
}

/* Is there a word that is in `a`, not in `b`, and whose being in `decl` is `in`? */
static bool some_word(const char *a, const char *b, const char *decl, bool in) {
    for (const char *p = a; *p;) {
        size_t n = 0;
        while (is_word(p[n])) n++;
        if (n && !has(b, p, n) && has(decl, p, n) == in) return true;
        p += n ? n : 1;
    }
    return false;
}

static bool is_right(const Row *r) {
    if (!r->alone || !r->loaded || !strcmp(r->alone, r->loaded)) return true;
    return !some_word(r->loaded, r->alone, r->decl, false) && !some_word(r->alone, r->loaded, r->decl, true);
}

static bool is_exception(const char *module, const char *path) {
    for (size_t i = 0; i < sizeof(exceptions) / sizeof(exceptions[0]); i++)
        if (!strcmp(module, exceptions[i][0]) && !strcmp(path, exceptions[i][1])) return true;
    return false;
}

/* "`CGPoint`.`x`", "`CGPoint`.init(x:y:)" */
static void write_path(FILE *f, const char *path, size_t len) {
    for (size_t i = 0; i < len;) {
        size_t n = 0;
        while (i + n < len && path[i + n] != '.' && path[i + n] != '(') n++;
        const bool init = n == 4 && !strncmp(path + i, "init", 4);
        fprintf(f, init ? "%.*s" : "`%.*s`", (int)n, path + i);
        i += n;
        if (i < len && path[i] == '(') { fprintf(f, "%.*s", (int)(len - i), path + i); return; }
        if (i < len) fputc(path[i++], f);
    }
}

static void write_question(FILE *f, const char *path, bool is_static, uint32_t index) {
    const char *dot = NULL;
    for (const char *p = path; *p && *p != '('; p++) if (*p == '.') dot = p;
    size_t n = strlen(path);
    if (n > 2 && !strcmp(path + n - 2, "()") && !(dot && !strcmp(dot, ".init()"))) n -= 2;
    fprintf(f, "func Q%u(", index);
    if (dot && !strchr(dot, '(') && !is_static) {
        fputs("_ x: ", f);
        write_path(f, path, (size_t)(dot - path));
        fprintf(f, ") { let _: Never = x.`%s` }\n", dot + 1);
        return;
    }
    fputs(") { let _: Never = ", f);
    write_path(f, path, n);
    fputs(" }\n", f);
}

static const char *copy(Rows *r, StrView s) { return arena_copy_bytes(&r->arena, s.ptr, s.len); }

/* Reads the rows that have a type and writes one question for each. */
static bool write_questions(const Ask *a, const char *module, Rows *rows, FILE *f) {
    enum { PATH, KIND, STATIC, USR, DECL, MANGLED, ORIGIN, FIELDS = 32 };
    SdkTsv t;
    StrView v[FIELDS];
    if (!sdk_tsv_open(&t, format(&rows->arena, a->work, "/", module, ".clang.tsv"))) return false;
    bool ok = true;
    for (int n; (n = sdk_tsv_row(&t, &rows->arena, v, FIELDS)) != 0;) {
        if (n <= ORIGIN) { ok = false; break; }
        const StrView kind = v[KIND];
        if (!v[PATH].len || !is_word(v[PATH].ptr[0]) || sv_eq_cstr(v[ORIGIN], "swift") ||
            !(sv_eq_cstr(kind, "func") || sv_eq_cstr(kind, "var") || sv_eq_cstr(kind, "let") || sv_eq_cstr(kind, "init")))
            continue;
        if (rows->count == rows->cap) {
            rows->cap = rows->cap ? rows->cap * 2 : 1024;
            rows->items = realloc(rows->items, rows->cap * sizeof(*rows->items));
            if (!rows->items) no_memory();
        }
        const char *path = copy(rows, v[PATH]);
        write_question(f, path, sv_eq_cstr(v[STATIC], "1"), rows->count);
        rows->items[rows->count++] = (Row){ .path = path, .decl = copy(rows, v[DECL]) };
    }
    sdk_tsv_close(&t);
    return ok;
}

/* "cannot convert value of type 'A' (aka 'B') to specified type", "'A' is not convertible to 'Never'". The type has
 * the alias and what it stands for. */
static const char *type_in(Rows *rows, const char *message) {
    static const char convert[] = "cannot convert value of type '";
    const bool value = !strncmp(message, convert, sizeof(convert) - 1);
    const char *type = value ? message + sizeof(convert) - 1 : message + 1;
    const char *end = value ? strstr(type, " to specified type") : strstr(type, " is not convertible to 'Never'");
    if (!end || (!value && message[0] != '\'')) return NULL;
    return arena_copy_bytes(&rows->arena, type, (uint32_t)(end - type));
}

/* Each question gives an error; those that name a type are the answers. A few modules have names that no program
 * can find. No error at all means that the compiler did not run. */
static bool ask(const Ask *a, Rows *rows, char *client, bool loaded) {
    char *load = format(&rows->arena, a->tmp, "/load.swift", "", "");
    char *argv[] = { "/bin/sh", "-c", "exec \"$0\" \"$@\" 2>&1", format(&rows->arena, a->bin, "/swift-frontend", "", ""),
        "-typecheck", "-suppress-warnings", "-module-name", "SdkClient", "-swift-version", "5", "-diagnostic-style", "llvm",
        "-enable-upcoming-feature", "MemberImportVisibility", "-target", (char *)(uintptr_t)a->target, "-sdk",
        (char *)(uintptr_t)a->sdk, "-module-cache-path", (char *)(uintptr_t)a->cache, "-primary-file", client,
        loaded ? load : NULL, NULL };
    int pid;
    FILE *f = sdk_run(argv, &pid);
    if (!f) return false;
    char *line = NULL;
    size_t cap = 0, n = strlen(client);
    uint32_t errors = 0;
    while (getline(&line, &cap, f) > 0) {
        if (strncmp(line, client, n) != 0 || line[n] != ':') continue;
        unsigned long at = strtoul(line + n + 1, NULL, 10);
        const char *message = strstr(line, ": error: ");
        const char *type = message ? type_in(rows, message + 9) : NULL;
        errors += message != NULL;
        if (!type || at < 2 || at - 2 >= rows->count) continue;
        *(loaded ? &rows->items[at - 2].loaded : &rows->items[at - 2].alone) = type;
    }
    free(line);
    sdk_run_end(f, pid);
    return errors || !rows->count;
}

/* Writes "asked answered depend wrong" and then a line for each row that is wrong or an exception. */
static int one(const Ask *a, const char *module) {
    Rows rows = { 0 };
    arena_init(&rows.arena, 1u << 20);
    char *client = format(&rows.arena, a->tmp, "/", module, ".swift");
    FILE *f = fopen(client, "w"), *out = fopen(format(&rows.arena, a->tmp, "/", module, ".out"), "w");
    if (!f || !out) { perror(client); return 1; }
    fprintf(f, "import %s\n", module);
    bool ok = write_questions(a, module, &rows, f);
    ok = fclose(f) == 0 && ok && ask(a, &rows, client, false) && ask(a, &rows, client, true);
    if (!ok) fprintf(stderr, "%s: no answers for %u declarations\n", module, rows.count);
    uint32_t answered = 0, depend = 0, wrong = 0;
    for (uint32_t i = 0; i < rows.count; i++) {
        const Row *r = &rows.items[i];
        answered += r->alone && r->loaded;
        depend += r->alone && r->loaded && strcmp(r->alone, r->loaded);
        wrong += !is_right(r) && !is_exception(module, r->path);
    }
    fprintf(out, "%u %u %u %u\n", rows.count, answered, depend, wrong);
    for (uint32_t i = 0; i < rows.count; i++) {
        const Row *r = &rows.items[i];
        if (!is_right(r)) fprintf(out, "%s\t%s\t%s\t%s\t%s\t%s\n", is_exception(module, r->path) ? "exception" : "wrong",
                                  module, r->path, r->decl, r->alone, r->loaded);
    }
    ok = fclose(out) == 0 && ok;
    unlink(client);
    free(rows.items);
    arena_free(&rows.arena);
    return ok ? 0 : 1;
}

static int by_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static char **list_modules(const char *work, uint32_t *count) {
    static const char end[] = ".clang.tsv";
    char **names = NULL;
    uint32_t cap = 0;
    DIR *d = opendir(work);
    for (struct dirent *e; d && (e = readdir(d));) {
        size_t n = strlen(e->d_name), k = sizeof(end) - 1;
        if (n <= k || strcmp(e->d_name + n - k, end) != 0) continue;
        if (*count == cap) names = realloc(names, (cap = cap ? cap * 2 : 64) * sizeof(*names));
        if (!names || !(names[*count] = strndup(e->d_name, n - k))) no_memory();
        ++*count;
    }
    if (d) closedir(d);
    if (*count) qsort(names, *count, sizeof(*names), by_name);
    return names;
}

/* Several modules at a time, each in a process of its own. */
static uint32_t run_all(const Ask *a, char **modules, uint32_t count, long jobs) {
    uint32_t failed = 0, next = 0;
    long running = 0;
    while (next < count || running) {
        if (next < count && running < jobs) {
            fflush(NULL);
            pid_t p = fork();
            if (p == 0) _exit(one(a, modules[next]));
            if (p < 0) { perror("fork"); failed++; } else running++;
            next++;
            continue;
        }
        int status = 0;
        if (wait(&status) < 0) { if (errno == EINTR) continue; break; }
        running--;
        failed += !WIFEXITED(status) || WEXITSTATUS(status) != 0;
    }
    return failed;
}

static void show(const Ask *a, char **modules, uint32_t count, uint32_t total[4]) {
    Arena arena;
    arena_init(&arena, 1u << 16);
    for (uint32_t i = 0; i < count; i++) {
        char *path = format(&arena, a->tmp, "/", modules[i], ".out"), *line = NULL;
        FILE *f = fopen(path, "r");
        size_t cap = 0;
        uint32_t n[4] = { 0 };
        if (f && getline(&line, &cap, f) > 0 && sscanf(line, "%u %u %u %u", &n[0], &n[1], &n[2], &n[3]) == 4)
            while (getline(&line, &cap, f) > 0) fputs(line, stdout);
        for (int k = 0; k < 4; k++) total[k] += n[k];
        if (f) fclose(f);
        free(line);
        unlink(path);
    }
    arena_free(&arena);
}

static int checks, failures;
#define CHECK(x) ((void)checks++, (x) ? (void)0 : (void)(failures++, printf("FAIL line %d: %s\n", __LINE__, #x)))

static void check_question(const char *path, bool is_static, const char *expected) {
    char *text = NULL;
    size_t n = 0;
    FILE *f = open_memstream(&text, &n);
    if (!f) no_memory();
    write_question(f, path, is_static, 7);
    fclose(f);
    checks++;
    if (strcmp(text, expected) != 0) { failures++; printf("FAIL %s: %s", path, text); }
    free(text);
}

static bool right(const char *decl, const char *alone, const char *loaded) {
    return is_right(&(Row){ .path = "a", .decl = decl, .alone = alone, .loaded = loaded });
}

static int small(void) {
    check_question("KPoint.x", false, "func Q7(_ x: `KPoint`) { let _: Never = x.`x` }\n");
    check_question("KPoint.zero", true, "func Q7() { let _: Never = `KPoint`.`zero` }\n");
    check_question("KPoint.init(x:y:)", false, "func Q7() { let _: Never = `KPoint`.init(x:y:) }\n");
    check_question("KPoint.init()", false, "func Q7() { let _: Never = `KPoint`.init() }\n");
    check_question("kfree(_:)", false, "func Q7() { let _: Never = `kfree`(_:) }\n");
    check_question("krun()", false, "func Q7() { let _: Never = `krun` }\n");
    Rows rows = { 0 };
    arena_init(&rows.arena, 4096);
    CHECK(!strcmp(type_in(&rows, "cannot convert value of type 'Int' to specified type 'Never'"), "Int'"));
    CHECK(!strcmp(type_in(&rows, "cannot convert value of type 'KA' (aka 'Int') to specified type 'Never'"), "KA' (aka 'Int')"));
    CHECK(!strcmp(type_in(&rows, "'KA' (aka 'Int') is not convertible to 'Never'"), "KA' (aka 'Int')"));
    CHECK(!type_in(&rows, "cannot find 'x' in scope") && !type_in(&rows, "'x' is not a member"));
    arena_free(&rows.arena);
    CHECK(!right("var x: Double", "Double", "CGFloat"));
    CHECK(right("var x: CGFloat", "Double", "CGFloat"));
    CHECK(!right("init(x: Double, y: Double)", "(Double, Double) -> P", "(CGFloat, Double) -> P"));
    CHECK(right("init(x: CGFloat, y: Double)", "(Double, Double) -> P", "(CGFloat, Double) -> P"));
    CHECK(right("var x: Double", "Double", "Double"));
    CHECK(right("var x: Double", "Double", NULL));
    CHECK(!right("var x: CGFloatX", "Double", "CGFloat"));
    CHECK(is_exception("ObjectiveC", "objc_copyImageHeaders(_:)") && !is_exception("Kit", "objc_copyImageHeaders(_:)"));
    printf("sdk_load_order: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}

int main(int argc, char **argv) {
    if (argc == 1) return small();
    if (argc < 7) {
        fprintf(stderr, "usage: %s <work> <sdk> <target> <toolchain bin> <cache> <jobs> [module ...]\n", argv[0]);
        return 2;
    }
    char tmp[] = "sdk_load_order.XXXXXX", load[sizeof(tmp) + 16];
    if (!mkdtemp(tmp)) { perror(tmp); return 2; }
    Ask a = { argv[1], argv[2], argv[3], argv[4], argv[5], tmp };
    snprintf(load, sizeof(load), "%s/load.swift", tmp);
    FILE *f = fopen(load, "w");
    if (!f || fputs("import UIKit\n", f) < 0 || fclose(f) != 0) { perror(load); return 2; }
    uint32_t found = 0, total[4] = { 0 };
    char **all = argc > 7 ? NULL : list_modules(argv[1], &found), **modules = argc > 7 ? argv + 7 : all;
    const uint32_t count = argc > 7 ? (uint32_t)(argc - 7) : found;
    const long jobs = strtol(argv[6], NULL, 10);
    const uint32_t failed = run_all(&a, modules, count, jobs < 1 ? 1 : jobs);
    show(&a, modules, count, total);
    printf("%u modules, %u failed; %u declarations asked, %u with a type both times, %u depend on what is loaded, %u wrong\n",
           count, failed, total[0], total[1], total[2], total[3]);
    for (uint32_t i = 0; i < found; i++) free(all[i]);
    free(all);
    unlink(load);
    rmdir(tmp);
    return !count || failed || total[3] ? 1 : 0;
}
