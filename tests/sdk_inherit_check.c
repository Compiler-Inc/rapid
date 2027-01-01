/* sdk_inherit_check: do the header classes of an image have the inits that stock gives them?
 * usage: sdk_inherit_check <image> <sdk> <toolchain bin> <cache> <jobs> [module ...]
 *        sdk_inherit_check               the small test
 * For each header class C the stock compiler answers three questions.
 *   subclass: `class S: C {}` gets a thunk for each designated init of C. They must be those of the image.
 *   own:      `C.init(a:b:)` must refer to a symbol of C, for each init that the image lists in C.
 *   none:     an init of the superclass that the image does not list in C must be refused.
 * Status 1 when an answer differs. Links with sdk/{sdk_image,sdk_image_ast,sdk_build,sdk_demangle,sdk_json}.c and
 * compiler/{arena,ast}.c. */
#include "../sdk/sdk_build.h"

#include <errno.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

typedef enum Kind { SUBCLASS, OWN, NONE, KINDS } Kind;

typedef struct Question {
    Kind kind;
    SdkDeclId class, init;
    bool refused, seen;
    const char *why;             /* the first error */
    char *thunks;                /* SUBCLASS: "init(frame:) init(coder:) " */
} Question;

typedef struct Job {
    SdkImage *img;
    const char *sdk, *bin, *cache, *tmp;
    SdkModuleId module;
    const char *name;
    Arena arena;
    Question *items;
    uint32_t count, cap;
    bool cannot_import;
} Job;

typedef struct Total { uint32_t asked[KINDS], refused[KINDS], wrong[KINDS], modules_out; } Total;

static void no_memory(void) { fprintf(stderr, "sdk_inherit_check: out of memory\n"); exit(2); }

static char *path_of(Job *j, const char *end) {
    const size_t n = strlen(j->tmp) + strlen(j->name) + strlen(end) + 2;
    char *s = arena_alloc(&j->arena, n, 1);
    snprintf(s, n, "%s/%s%s", j->tmp, j->name, end);
    return s;
}

/* ---- What the image says ---- */

static bool is_open_class(const SdkImage *img, SdkDeclId id, SdkDecl *d) {
    SdkForeign f;
    return sdk_decl(img, id, d) && d->kind == DECL_CLASS && !(d->flags & SDK_DECL_UNAVAILABLE) &&
           sdk_foreign(img, id, &f) && f.kind == SDK_FOREIGN_OBJC_CLASS;
}

static bool header_init(const SdkImage *img, SdkDeclId id, SdkDecl *d, SdkForeign *f) {
    return sdk_decl(img, id, d) && d->kind == DECL_INIT && sdk_foreign(img, id, f) && f->kind == SDK_FOREIGN_OBJC_METHOD;
}

static void add(Job *j, Kind kind, SdkDeclId class, SdkDeclId init) {
    if (j->count == j->cap) {
        j->cap = j->cap ? j->cap * 2 : 1024;
        j->items = realloc(j->items, j->cap * sizeof(*j->items));
        if (!j->items) no_memory();
    }
    j->items[j->count++] = (Question){ .kind = kind, .class = class, .init = init };
}

/* An init with this name in the class; `foreign`: one of a header. */
static bool lists(const SdkImage *img, SdkDeclId class, const char *full, bool foreign) {
    const SdkIds all = sdk_members(img, class, sv_from_cstr("init"));
    for (uint32_t i = 0; i < all.count; i++) {
        SdkDecl d;
        SdkForeign f;
        if (!sdk_decl(img, all.ids[i], &d) || strcmp(d.full_name, full) != 0) continue;
        if (sdk_foreign(img, all.ids[i], &f) == foreign) return true;
    }
    return false;
}

static bool swift_has(const SdkImage *img, SdkDeclId class, const char *full) {
    const SdkIds up = sdk_superclasses(img, class);
    if (lists(img, class, full, false)) return true;
    for (uint32_t i = 0; i < up.count; i++) if (lists(img, up.ids[i], full, false)) return true;
    return false;
}

static void ask_none(Job *j, SdkDeclId class) {
    const SdkDeclId up = sdk_superclass(j->img, class);
    if (!up) return;
    const SdkIds all = sdk_members(j->img, up, sv_from_cstr("init"));
    for (uint32_t i = 0; i < all.count; i++) {
        SdkDecl d, c;
        SdkForeign f;
        if (!header_init(j->img, all.ids[i], &d, &f) || !sdk_decl(j->img, up, &c) || d.module != c.module) continue;
        if ((f.flags & SDK_FOREIGN_FACTORY) && strcmp(f.c_type, "id") != 0) continue;   /* stock finds that of the superclass */
        if (!lists(j->img, class, d.full_name, true) && !swift_has(j->img, class, d.full_name)) add(j, NONE, class, all.ids[i]);
    }
}

static void collect(Job *j) {
    const uint32_t n = sdk_decl_count(j->img);
    for (SdkDeclId id = 1; id <= n; id++) {
        SdkDecl d, c;
        SdkForeign f;
        if (is_open_class(j->img, id, &d) && d.module == j->module) {
            add(j, SUBCLASS, id, SDK_NONE);
            ask_none(j, id);
        }
        if (header_init(j->img, id, &d, &f) && d.module == j->module && !(d.flags & SDK_DECL_UNAVAILABLE) &&
            is_open_class(j->img, d.nominal, &c)) add(j, OWN, d.nominal, id);
    }
}

/* ---- The questions as text ---- */

static void write_type(const SdkImage *img, FILE *f, SdkDeclId id) {
    SdkDecl d;
    if (!sdk_decl(img, id, &d)) return;
    if (d.nominal) { write_type(img, f, d.nominal); fputc('.', f); }
    fprintf(f, "`%s`", d.name);
}

/* NSNumber can stand for each parameter that the classes have. */
static void write_class(SdkImage *img, FILE *f, SdkDeclId id) {
    SdkGenerics g;
    write_type(img, f, id);
    if (!sdk_generics(img, id, &g)) return;
    for (uint32_t i = 0; i < g.param_count; i++) fputs(i ? ", NSNumber" : "<NSNumber", f);
    if (g.param_count) fputc('>', f);
}

static void write_question(Job *j, FILE *f, uint32_t i) {
    const Question *q = &j->items[i];
    SdkDecl d;
    if (q->kind == SUBCLASS) {
        fprintf(f, "class S%u: ", i);
        write_class(j->img, f, q->class);
        fputs(" {}\n", f);
        return;
    }
    if (!sdk_decl(j->img, q->init, &d)) return;
    const bool plain = !strcmp(d.full_name, "init()");
    fprintf(f, "@MainActor func f%u() { ", i);
    if (plain) fputs("let _: () -> ", f);
    if (plain) write_class(j->img, f, q->class);
    fputs(plain ? " = " : "_ = ", f);
    write_class(j->img, f, q->class);
    fprintf(f, ".%s }\n", plain ? "init" : d.full_name);
}

/* Line i + 3 has question i; it is empty when the question is not asked. */
static bool write_file(Job *j, const char *path, bool none) {
    FILE *f = fopen(path, "w");
    if (!f) { perror(path); return false; }
    fprintf(f, "import %s\nimport Foundation\n", j->name);
    for (uint32_t i = 0; i < j->count; i++) {
        if ((j->items[i].kind == NONE) == none && !j->items[i].refused) write_question(j, f, i);
        else fputc('\n', f);
    }
    return fclose(f) == 0;
}

/* ---- The answers ---- */

/* Marks the questions with an error. Returns how many are new, or -1 when the compiler did not run. */
static int run(Job *j, char *source, char *sil) {
    char *argv[] = { "/bin/sh", "-c", "exec \"$0\" \"$@\" 2>&1", (char *)(uintptr_t)j->bin, sil ? "-emit-silgen" : "-typecheck",
        "-suppress-warnings", "-module-name", "SdkClient", "-parse-as-library", "-swift-version", "5",
        "-diagnostic-style", "llvm", "-target", (char *)(uintptr_t)sdk_image_target(j->img), "-sdk", (char *)(uintptr_t)j->sdk,
        "-module-cache-path", (char *)(uintptr_t)j->cache, source, sil ? "-o" : NULL, sil, NULL };
    int pid, fresh = 0;
    FILE *f = sdk_run(argv, &pid);
    if (!f) return -1;
    char *line = NULL;
    size_t cap = 0, n = strlen(source);
    while (getline(&line, &cap, f) > 0) {
        const char *error = strstr(line, ": error: ");
        if (strncmp(line, source, n) != 0 || line[n] != ':' || !error) continue;
        const unsigned long at = strtoul(line + n + 1, NULL, 10);
        if (at == 1) j->cannot_import = true;
        if (at < 3 || at - 3 >= j->count || j->items[at - 3].refused) continue;
        j->items[at - 3].refused = true;
        j->items[at - 3].why = arena_copy_bytes(&j->arena, error + 9, (uint32_t)strcspn(error + 9, "\n"));
        fresh++;
    }
    free(line);
    sdk_run_end(f, pid);
    return fresh;
}

static void add_thunk(Question *q, const char *name, size_t n) {
    const size_t old = q->thunks ? strlen(q->thunks) : 0;
    q->thunks = realloc(q->thunks, old + n + 2);
    if (!q->thunks) no_memory();
    snprintf(q->thunks + old, n + 2, "%.*s ", (int)n, name);
}

static Question *numbered(Job *j, const char *digits, char **end) {
    const unsigned long i = strtoul(digits, end, 10);
    return *end != digits && i < j->count ? &j->items[i] : NULL;
}

/* "// @objc S12.init(frame:)" is a thunk. "// f13()" and "// ... in f13()" start a function of question 13. */
static void read_line(Job *j, const char *line, Question **now) {
    static const char thunk[] = "// @objc S";
    char *end;
    if (!strncmp(line, thunk, sizeof(thunk) - 1)) {
        Question *q = numbered(j, line + sizeof(thunk) - 1, &end);
        const char *close = strchr(end, ')');
        if (q && q->kind == SUBCLASS && !strncmp(end, ".init(", 6) && close) add_thunk(q, end + 1, (size_t)(close - end));
        return;
    }
    if (!strncmp(line, "// ", 3)) {
        const char *in = strstr(line, " in f"), *digits = in ? in + 5 : line[3] == 'f' ? line + 4 : NULL;
        Question *q = digits ? numbered(j, digits, &end) : NULL;
        if (q && q->kind == OWN && !strncmp(end, "()", 2)) *now = q;
        return;
    }
    if (!*now) return;
    const char *name = sdk_mangled(j->img, (*now)->class), *at = name ? strstr(line, name) : NULL;
    const char *stop = at ? strpbrk(at, " ,)") : NULL;
    if (stop && (!strncmp(stop - 2, "fC", 2) || (stop - at > 4 && !strncmp(stop - 4, "fCTO", 4)))) (*now)->seen = true;
}

static bool read_sil(Job *j, const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) { perror(path); return false; }
    char *line = NULL;
    size_t cap = 0;
    Question *now = NULL;
    while (getline(&line, &cap, f) > 0) read_line(j, line, &now);
    free(line);
    fclose(f);
    return true;
}

/* Takes one "name " out of the list. */
static bool take(char *list, const char *name) {
    const size_t n = strlen(name);
    for (char *p = list; p && *p; p = strchr(p, ' ') + 1) {
        if (strncmp(p, name, n) != 0 || p[n] != ' ') continue;
        memmove(p, p + n + 1, strlen(p + n + 1) + 1);
        return true;
    }
    return false;
}

/* Stock refuses to name the init, for example because a type in it is only declared forward. */
static bool is_refused(const Job *j, SdkDeclId init) {
    for (uint32_t i = 0; i < j->count; i++)
        if (j->items[i].kind == OWN && j->items[i].init == init) return j->items[i].refused;
    return false;
}

static bool check_thunks(Job *j, const Question *q, FILE *out) {
    const SdkIds all = sdk_members(j->img, q->class, sv_from_cstr("init"));
    bool ok = true;
    for (uint32_t i = 0; i < all.count; i++) {
        SdkDecl d;
        SdkForeign f;
        if (!header_init(j->img, all.ids[i], &d, &f) || !(f.flags & SDK_FOREIGN_DESIGNATED) ||
            (d.flags & SDK_DECL_UNAVAILABLE) || take(q->thunks, d.full_name) || d.module != j->module ||
            is_refused(j, all.ids[i])) continue;
        fprintf(out, "designated only in the image\t%s\t%s\n", sdk_mangled(j->img, q->class), d.full_name);
        ok = false;
    }
    if (!q->thunks || !q->thunks[0]) return ok;
    fprintf(out, "designated only in stock\t%s\t%s\n", sdk_mangled(j->img, q->class), q->thunks);
    return false;
}

static bool is_right(Job *j, const Question *q, FILE *out) {
    SdkDecl d;
    if (q->kind == SUBCLASS) return q->refused || check_thunks(j, q, out);
    if (q->kind == NONE ? q->refused : q->seen) return true;
    if (q->kind == OWN && q->refused) return true;      /* counted: ambiguous, or an argument does not fit */
    if (sdk_decl(j->img, q->init, &d))
        fprintf(out, "%s\t%s\t%s\n", q->kind == NONE ? "missing in the image" : "no symbol of its own",
                sdk_mangled(j->img, q->class), d.full_name);
    return false;
}

static int one(Job *j) {
    char *source = path_of(j, ".swift"), *sil = path_of(j, ".sil"), *none = path_of(j, ".none.swift");
    FILE *out = fopen(path_of(j, ".out"), "w");
    if (!out) return 1;
    collect(j);
    int fresh = 1;
    bool ok = true;
    for (int round = 0; ok && fresh && round < 20 && !j->cannot_import; round++) {
        ok = write_file(j, source, false);
        fresh = ok ? run(j, source, sil) : -1;
        ok = ok && fresh >= 0;
    }
    ok = ok && (j->cannot_import || (!fresh && read_sil(j, sil) && write_file(j, none, true) && run(j, none, NULL) >= 0));
    Total t = { .modules_out = j->cannot_import };
    char *text = NULL;
    size_t size = 0;
    FILE *lines = open_memstream(&text, &size);
    if (!lines) no_memory();
    for (uint32_t i = 0; ok && !j->cannot_import && i < j->count; i++) {
        t.asked[j->items[i].kind]++;
        t.refused[j->items[i].kind] += j->items[i].refused;
        t.wrong[j->items[i].kind] += !is_right(j, &j->items[i], lines);
        if (j->items[i].refused && j->items[i].kind != NONE) {
            SdkDecl d = { .full_name = "subclass" };
            if (j->items[i].init) sdk_decl(j->img, j->items[i].init, &d);
            fprintf(lines, "refused\t%s\t%s\t%s\n", sdk_mangled(j->img, j->items[i].class), d.full_name, j->items[i].why);
        }
    }
    fclose(lines);
    fwrite(&t, sizeof(t), 1, out);
    fwrite(text, 1, size, out);
    unlink(source);
    unlink(sil);
    unlink(none);
    return fclose(out) == 0 && ok ? 0 : 1;
}

/* ---- All modules ---- */

static uint32_t run_all(const Job *model, const SdkModuleId *modules, uint32_t count, long jobs) {
    uint32_t failed = 0, next = 0;
    long running = 0;
    while (next < count || running) {
        if (next < count && running < jobs) {
            fflush(NULL);
            const pid_t p = fork();
            if (p == 0) {
                Job j = *model;
                SdkModule m;
                j.module = modules[next];
                arena_init(&j.arena, 1u << 16);
                j.name = sdk_module(j.img, j.module, &m) ? m.name : "";
                const int status = one(&j);
                if (status) fprintf(stderr, "%s: no answers\n", j.name);
                _exit(status);
            }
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

static void show(Job *j, const SdkModuleId *modules, uint32_t count, Total *all) {
    for (uint32_t i = 0; i < count; i++) {
        SdkModule m;
        Total t;
        j->name = sdk_module(j->img, modules[i], &m) ? m.name : "";
        const char *path = path_of(j, ".out");
        FILE *f = fopen(path, "r");
        if (!f) continue;
        if (fread(&t, sizeof(t), 1, f) == 1) {
            for (int k = 0; k < KINDS; k++) {
                all->asked[k] += t.asked[k];
                all->refused[k] += t.refused[k];
                all->wrong[k] += t.wrong[k];
            }
            all->modules_out += t.modules_out;
            if (t.modules_out) printf("cannot be imported\t%s\n", j->name);
            for (int c; (c = getc(f)) != EOF;) putchar(c);
        }
        fclose(f);
        unlink(path);
    }
}

static uint32_t choose(const SdkImage *img, char **names, int count, SdkModuleId *out) {
    uint32_t n = 0;
    for (int i = 0; i < count; i++) {
        const SdkModuleId m = sdk_find_module(img, sv_from_cstr(names[i]));
        if (m) out[n++] = m; else fprintf(stderr, "no module %s\n", names[i]);
    }
    if (count) return n;
    bool *has = calloc((size_t)sdk_module_count(img) + 1, 1);
    if (!has) no_memory();
    for (SdkDeclId id = 1; id <= sdk_decl_count(img); id++) {
        SdkDecl d;
        if (is_open_class(img, id, &d)) has[d.module] = true;
    }
    for (SdkModuleId m = 1; m <= sdk_module_count(img); m++) if (has[m]) out[n++] = m;
    free(has);
    return n;
}

/* ---- The small test ---- */

static int checks, failures;
#define CHECK(x) ((void)checks++, (x) ? (void)0 : (void)(failures++, printf("FAIL line %d: %s\n", __LINE__, #x)))

static int small(void) {
    Question items[2] = { { .kind = SUBCLASS }, { .kind = OWN } };
    Job j = { .items = items, .count = 2 };
    Question *now = NULL;
    read_line(&j, "// @objc S0.init(frame:)\n", &now);
    read_line(&j, "// @objc S0.init(coder:)\n", &now);
    read_line(&j, "// @objc S0.deinit\n", &now);
    read_line(&j, "// @objc S7.init()\n", &now);
    CHECK(items[0].thunks && !strcmp(items[0].thunks, "init(frame:) init(coder:) "));
    CHECK(!take(items[0].thunks, "init(code:)") && !take(items[0].thunks, "init(coder:"));
    CHECK(take(items[0].thunks, "init(coder:)") && !strcmp(items[0].thunks, "init(frame:) "));
    CHECK(take(items[0].thunks, "init(frame:)") && !items[0].thunks[0] && !take(items[0].thunks, "init(frame:)"));
    read_line(&j, "// S0.init(frame:)\n", &now);
    CHECK(!now && !items[0].thunks[0]);
    read_line(&j, "// implicit closure #1 in f1()\n", &now);
    CHECK(now == &items[1]);
    now = NULL;
    read_line(&j, "// f1()\n", &now);
    CHECK(now == &items[1]);
    free(items[0].thunks);
    printf("sdk_inherit_check: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}

int main(int argc, char **argv) {
    if (argc == 1) return small();
    if (argc < 6) {
        fprintf(stderr, "usage: %s <image> <sdk> <toolchain bin> <cache> <jobs> [module ...]\n", argv[0]);
        return 2;
    }
    char err[256], tmp[] = "sdk_inherit_check.XXXXXX", bin[4096];
    Job j = { .img = sdk_image_open(argv[1], err, sizeof(err)), .sdk = argv[2], .bin = bin, .cache = argv[4], .tmp = tmp };
    if (!j.img) { fprintf(stderr, "%s\n", err); return 2; }
    if (snprintf(bin, sizeof(bin), "%s/swift-frontend", argv[3]) >= (int)sizeof(bin)) return 2;
    if (!mkdtemp(tmp)) { perror(tmp); return 2; }
    arena_init(&j.arena, 1u << 16);
    SdkModuleId *modules = calloc((size_t)sdk_module_count(j.img) + (size_t)argc, sizeof(*modules));
    if (!modules) no_memory();
    const uint32_t count = choose(j.img, argv + 6, argc - 6, modules);
    const long jobs = strtol(argv[5], NULL, 10);
    const uint32_t failed = run_all(&j, modules, count, jobs < 1 ? 1 : jobs);
    Total t = { 0 };
    show(&j, modules, count, &t);
    printf("%u modules, %u failed, %u cannot be imported\n", count, failed, t.modules_out);
    printf("subclasses: %u asked, %u refused, %u differ\n", t.asked[SUBCLASS], t.refused[SUBCLASS], t.wrong[SUBCLASS]);
    printf("own inits: %u asked, %u refused, %u without a symbol of the class\n", t.asked[OWN], t.refused[OWN], t.wrong[OWN]);
    printf("not listed: %u asked, %u refused, %u that stock has\n", t.asked[NONE], t.refused[NONE], t.wrong[NONE]);
    rmdir(tmp);
    free(modules);
    arena_free(&j.arena);
    sdk_image_close(j.img);
    return failed || t.wrong[SUBCLASS] || t.wrong[OWN] || t.wrong[NONE] ? 1 : 0;
}
