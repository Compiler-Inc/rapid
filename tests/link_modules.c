/* Differential test of programs made of several modules: our objects against the stock compiler's, module by module.
 *
 * build: clang -std=c11 -O2 -Wall -Wextra -Werror tests/link_modules.c -o link_modules
 * usage: link_modules --rapidc PATH --sdk-image PATH --sdk-table PATH --corpus tests/modules --cache DIR [options] [NAME]...
 *
 * A case is a directory DIR/<feature>/<case>/ with the file `modules`: one line for each module, the name and its options,
 * in the order in which they are built. The last one is the program; its files, and those of every other module, stand in a
 * directory with the name of the module. `<module>@2` holds a NEWER version of that library: programs that were built with
 * the first one are run with it as they are. `expected.txt` is the output with the stock compiler and `expected.2.txt` that
 * with the newer libraries; --record writes both.
 *
 * Every library is a dynamic one. For each case the tool builds all of it with the stock compiler, at -Onone and at -O, and
 * with ours, and runs
 *   our program with each set of stock's libraries, each stock program with our libraries, and ours with ours;
 *   the same programs, not built again, with the newer libraries of both compilers.
 * Output and exit status have to be those of the stock build. It also compares what the libraries define and what the
 * program needs of them, by name and by weak or strong. A difference that has a reason stands in the file `symbols` of the
 * case, one in a line, "<module> <+|-|~><symbol> <reason>": only ours has it, only stock has it, or one of them is weak.
 *
 * In the feature `wrong` a case is a program with errors, and `errors.txt` has the lines that the stock compiler complains
 * about, "<module>/<file>:<line>". Ours has to report an error in each of those lines and in no other.
 *
 * NAME is a feature or feature/case. --platform ios-simulator with --simulator UDID runs everything there. --baseline FILE
 * names cases that were whole before; one that is not any more is lost. --results FILE writes such a list.
 *
 * The exit status is 0 if nothing is wrong, broken or lost. A refusal is no error; it is counted.
 */
#include "tools.h"

#include <CommonCrypto/CommonDigest.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <pthread.h>

#define CACHE_FORMAT "link_modules 2"
#define MAX_MODULES 8
#define MAX_ARGS 128

static struct {
    const char *rapidc, *sdk_table, *sdk_image, *corpus, *cache, *platform, *simulator, *minos, *sdk_version, *swift_version,
        *baseline, *results, *keep;
    int jobs, timeout;
    bool record, verbose, ios;
    const char *swiftc, *sdk, *target, *compiler_id;
} opt = {.platform = "macos", .minos = NULL, .sdk_version = "27.3", .swift_version = "6", .jobs = 6, .timeout = 60};

static Arena forever;
static char work_root[] = "/tmp/link_modules.XXXXXX";
static atomic_int next_case;

/* Who compiled a set of modules. */
enum { OURS, ONONE, OPT, MAKERS };
static const char *const MAKER[MAKERS] = {"ours", "stock", "stock-O"};

typedef struct { const char *name, *options[MAX_ARGS]; int option_count; bool newer; } Module;
typedef struct { const char *name; bool weak; } Symbol;
typedef struct { Symbol *items; size_t count; } Symbols;
typedef enum { WHOLE, REFUSED, WRONG, BROKEN, UNUSABLE } State;
static const char *const STATE[] = {"whole", "refused", "wrong", "broken", "unusable"};

typedef struct {
    Arena arena;
    const char *path, *name, *cached, *work;
    Module modules[MAX_MODULES];
    int count;                        /* the program is the last one */
    bool newer;                       /* some library has a second version */
    State state;
    Buffer report;
    int runs, right, differences;
    double seconds;
} Case;

__attribute__((format(printf, 4, 5))) static void say(Case *c, State state, const char *what, const char *format, ...) {
    va_list ap;
    char line[1400];
    va_start(ap, format);
    vsnprintf(line, sizeof line, format, ap);
    va_end(ap);
    for (char *p = line; *p; p++) if (*p == '\n') *p = '/';
    put(&c->report, text(&c->arena, "    %s: %s: %s\n", STATE[state], what, line));
    if (state > c->state) c->state = state;
}

/* ---- Command lines ---- */

typedef struct { const char *argv[MAX_ARGS * 2]; int count; } Args;
static void add(Args *a, const char *s) {
    if (a->count >= MAX_ARGS * 2 - 1) die("too many arguments");
    a->argv[a->count++] = s;
}
#define ADD(a, ...) do { \
    const char *const more[] = {__VA_ARGS__}; \
    for (size_t i = 0; i < sizeof more / sizeof *more; i++) add(a, more[i]); \
} while (0)

static void make_dir(const char *path) {
    if (mkdir(path, 0777) != 0 && errno != EEXIST) die("%s: %s", path, strerror(errno));
}

static const char *source_dir(Case *c, const Module *m, bool newer) {
    return text(&c->arena, "%s/%s%s", c->path, m->name, newer && m->newer ? "@2" : "");
}

static const char *error_lines(Arena *a, const char *log) {
    Buffer b = {0};
    int left = 4;
    for (const char *p = log; *p && left;) {
        const size_t n = strcspn(p, "\n");
        const char *line = text_n(a, p, n);
        if (strstr(line, "error:") || strstr(line, "Undefined") || strstr(line, "\"_") || strstr(line, "refused") || strstr(line, "cannot"))
            put(&b, line), put(&b, " / "), left--;
        p += n + (p[n] == '\n');
    }
    if (!b.len) put_n(&b, log, strnlen(log, 500));
    return finish(a, &b);
}

/* ---- The stock compiler ---- */

/* Libraries of `dir` in front of module number `end`. */
static void add_libraries(Case *c, Args *a, const char *dir, int end) {
    ADD(a, "-L", dir);
    for (int i = 0; i < end; i++) add(a, text(&c->arena, "-l%s", c->modules[i].name));
}

static void add_install_name(Case *c, Args *a, const Module *m) {
    ADD(a, "-Xlinker", "-install_name", "-Xlinker", text(&c->arena, "@rpath/lib%s.dylib", m->name));
}

static bool stock_module(Case *c, int index, const char *dir, int maker, bool newer) {
    Arena *a = &c->arena;
    const Module *m = &c->modules[index];
    const bool program = index == c->count - 1;
    const char *sources = source_dir(c, m, newer);
    size_t count;
    char **files = list_dir(a, sources, ".swift", &count);
    Args args = {0};
    ADD(&args, opt.swiftc, "-target", opt.target, "-sdk", opt.sdk, "-swift-version", opt.swift_version, "-module-name", m->name,
        "-module-cache-path", text(a, "%s/clang", opt.cache), "-j1");
    if (maker == OPT) add(&args, "-O");
    for (int i = 0; i < m->option_count; i++) add(&args, m->options[i]);
    ADD(&args, "-I", dir);
    if (program) {
        const char *objects = text(a, "%s/objects", dir);
        bool script = false;
        for (size_t i = 0; i < count; i++) script |= !strcmp(files[i], "main.swift");
        make_dir(objects);
        add(&args, "-c");
        if (!script) add(&args, "-parse-as-library");
        for (size_t i = 0; i < count; i++) add(&args, text(a, "%s/%s", sources, files[i]));
        const Run r = run(a, args.argv, NULL, objects, opt.timeout, true);
        if (r.status != 0) return say(c, UNUSABLE, "the stock compiler", "%s: %s", m->name, error_lines(a, r.out)), false;
        size_t made;
        char **items = list_dir(a, objects, ".o", &made);
        Args link = {0};
        ADD(&link, opt.swiftc, "-target", opt.target, "-sdk", opt.sdk, "-o", text(a, "%s/program", dir));
        for (size_t i = 0; i < made; i++) add(&link, text(a, "%s/%s", objects, items[i]));
        add_libraries(c, &link, dir, index);
        const Run l = run(a, link.argv, NULL, NULL, opt.timeout, true);
        if (l.status != 0) return say(c, UNUSABLE, "the stock linker", "%s", error_lines(a, l.out)), false;
        return true;
    }
    ADD(&args, "-parse-as-library", "-emit-library", "-emit-module", "-emit-module-path", text(a, "%s/%s.swiftmodule", dir, m->name),
        "-o", text(a, "%s/lib%s.dylib", dir, m->name));
    add_install_name(c, &args, m);
    add_libraries(c, &args, dir, index);
    for (size_t i = 0; i < count; i++) add(&args, text(a, "%s/%s", sources, files[i]));
    const Run r = run(a, args.argv, NULL, NULL, opt.timeout, true);
    return r.status == 0 || (say(c, UNUSABLE, "the stock compiler", "%s%s: %s", m->name, newer ? "@2" : "", error_lines(a, r.out)), false);
}

static const char *set_dir(Case *c, int maker, bool newer) {
    return text(&c->arena, "%s/%s%s", maker == OURS ? c->work : c->cached, MAKER[maker], newer ? "@2" : "");
}

static bool build_stock(Case *c) {
    for (int maker = ONONE; maker <= OPT; maker++) {
        for (int newer = 0; newer <= c->newer; newer++) {
            const char *dir = set_dir(c, maker, newer);
            make_dir(dir);
            for (int i = 0; i < c->count - newer; i++)
                if (!stock_module(c, i, dir, maker, newer)) return false;
        }
    }
    return true;
}

/* ---- Ours ---- */

typedef struct { bool written, linked; const char *why; } Built;

static bool compile_ours(Case *c, int index, const char *dir, bool newer, const char **why) {
    Arena *a = &c->arena;
    const Module *m = &c->modules[index];
    const bool program = index == c->count - 1;
    const char *sources = source_dir(c, m, newer), *objects = text(a, "%s/%s.objects", dir, m->name);
    size_t count;
    char **files = list_dir(a, sources, ".swift", &count);
    Buffer spec = {0};
    bool script = false;
    make_dir(objects);
    for (size_t i = 0; i < count; i++) {
        put(&spec, text(a, "%s/%s\t%s/%.*s.o\n", sources, files[i], objects, (int)(strlen(files[i]) - 6), files[i]));
        script |= !strcmp(files[i], "main.swift");
    }
    const char *spec_path = text(a, "%s/%s.spec", dir, m->name);
    write_file(spec_path, spec.data ? spec.data : "", spec.len);
    (void)finish(a, &spec);
    Args args = {0};
    ADD(&args, opt.rapidc, "--batch", spec_path, "--target", opt.platform, "--minos", opt.minos, "--sdk", opt.sdk_version,
        "--module-name", m->name, "--sdk-table", opt.sdk_table, "--sdk-image", opt.sdk_image, "-sdk", opt.sdk,
        "-swift-version", opt.swift_version, "--one=only", "--one-open=all");
    if (!script) add(&args, "-parse-as-library");
    for (int i = 0; i < m->option_count; i++) add(&args, m->options[i]);
    for (int i = 0; i < index; i++) ADD(&args, "--module-image", text(a, "%s/%s.image", dir, c->modules[i].name));
    if (!program) ADD(&args, "--emit-module-image", text(a, "%s/%s.image", dir, m->name));
    const Run r = run(a, args.argv, NULL, NULL, opt.timeout, true);
    write_file(text(a, "%s/%s.log", dir, m->name), r.out, r.out_len);
    *why = error_lines(a, r.out);
    if (r.status < 0) return say(c, BROKEN, "our compiler", "%s: signal %d: %s", m->name, -r.status, *why), false;
    for (size_t i = 0; i < count; i++) {
        struct stat st;
        if (stat(text(a, "%s/%.*s.o", objects, (int)(strlen(files[i]) - 6), files[i]), &st) != 0 || !st.st_size) return false;
    }
    return r.status == 0;
}

/* Links the objects of one of our modules with the libraries of `against`. */
static bool link_ours(Case *c, int index, const char *dir, const char *against, const char *out) {
    Arena *a = &c->arena;
    const Module *m = &c->modules[index];
    const char *objects = text(a, "%s/%s.objects", dir, m->name);
    size_t count;
    char **items = list_dir(a, objects, ".o", &count);
    Args args = {0};
    ADD(&args, opt.swiftc, "-target", opt.target, "-sdk", opt.sdk, "-module-name", m->name, "-o", out);
    if (index < c->count - 1) {
        add(&args, "-emit-library");
        add_install_name(c, &args, m);
    }
    for (size_t i = 0; i < count; i++) add(&args, text(a, "%s/%s", objects, items[i]));
    add_libraries(c, &args, against, index);
    const Run r = run(a, args.argv, NULL, NULL, opt.timeout, true);
    if (r.status == 0) return true;
    say(c, BROKEN, "does not link", "%s: %s", m->name, error_lines(a, r.out));
    return false;
}

/* The program links with stock's libraries: with ours it is only run, and the loader finds what ours lack. */
static bool build_ours(Case *c, bool newer, bool *libraries) {
    Arena *a = &c->arena;
    const char *dir = set_dir(c, OURS, newer), *why;
    make_dir(dir);
    *libraries = true;
    for (int i = 0; i < c->count - 1; i++) {
        const Module *m = &c->modules[i];
        if (!compile_ours(c, i, dir, newer, &why)) {
            *libraries = false;
            say(c, REFUSED, "library", "%s%s: %s", m->name, newer ? "@2" : "", why);
        } else if (*libraries) {
            *libraries = link_ours(c, i, dir, dir, text(a, "%s/lib%s.dylib", dir, m->name));
        }
    }
    if (newer) return false;
    if (!compile_ours(c, c->count - 1, dir, false, &why)) return say(c, REFUSED, "program", "%s", why), false;
    return link_ours(c, c->count - 1, dir, set_dir(c, ONONE, false), text(a, "%s/program", dir));
}

/* ---- Running ---- */

static Run run_with(Case *c, const char *program, const char *libraries) {
    Arena *a = &c->arena;
    const char *variable = text(a, "%sDYLD_LIBRARY_PATH=%s", opt.simulator ? "SIMCTL_CHILD_" : "", libraries);
    int count = 0, kept = 0;
    while (environ[count]) count++;
    char **env = arena_alloc(a, ((size_t)count + 2) * sizeof *env);
    for (int i = 0; i < count; i++) if (!strstr(environ[i], "DYLD_")) env[kept++] = environ[i];
    env[kept] = (char *)(uintptr_t)variable;
    if (opt.simulator)
        return run(a, (const char *[]){"/usr/bin/xcrun", "simctl", "spawn", opt.simulator, program, NULL}, env, NULL, opt.timeout, false);
    return run(a, (const char *[]){program, NULL}, env, NULL, opt.timeout, false);
}

static void check_run(Case *c, int program, int libraries, bool newer, const Run *want) {
    const Run got = run_with(c, text(&c->arena, "%s/program", set_dir(c, program, false)), set_dir(c, libraries, newer));
    const char *what = text(&c->arena, "%s program with %s libraries%s", MAKER[program], MAKER[libraries], newer ? ", newer" : "");
    c->runs++;
    if (got.status == want->status && got.out_len == want->out_len && !memcmp(got.out, want->out, got.out_len)) {
        c->right++;
        return;
    }
    say(c, WRONG, what, "want %d %.300s got %d %.300s %.300s", want->status, want->out, got.status, got.out, got.err);
}

static bool check_recorded(Case *c, const char *file, const Run *r) {
    Arena *a = &c->arena;
    const char *path = text(a, "%s/%s", c->path, file);
    const char *now_is = r->status ? text(a, "%s[exit %d]\n", r->out, r->status) : r->out;
    if (opt.record) return write_file(path, now_is, strlen(now_is));
    const char *was = read_file(a, path, NULL);
    if (was && !strcmp(was, now_is)) return true;
    say(c, UNUSABLE, file, "the stock compiler prints %.300s", now_is);
    return false;
}

/* ---- Symbols ---- */

static int by_symbol(const void *a, const void *b) { return strcmp(((const Symbol *)a)->name, ((const Symbol *)b)->name); }

static Symbols read_symbols(Arena *a, const char *path, bool undefined) {
    Symbols s = {0};
    size_t size = 0, at = sizeof(struct mach_header_64);
    const char *p = read_file(a, path, &size);
    const struct mach_header_64 *h = (const void *)p;
    if (!p || size < at || h->magic != MH_MAGIC_64) return s;
    for (uint32_t i = 0; i < h->ncmds && at + sizeof(struct load_command) <= size; i++) {
        const struct load_command *lc = (const void *)(p + at);
        const struct symtab_command *t = (const void *)lc;
        at += lc->cmdsize;
        if (lc->cmd != LC_SYMTAB || t->stroff + (uint64_t)t->strsize > size) continue;
        const struct nlist_64 *n = (const void *)(p + t->symoff);
        s.items = arena_alloc(a, (t->nsyms + 1) * sizeof *s.items);
        for (uint32_t k = 0; k < t->nsyms; k++) {
            if (n[k].n_type & (N_STAB | N_PEXT) || !(n[k].n_type & N_EXT) || n[k].n_un.n_strx >= t->strsize) continue;
            const bool open = (n[k].n_type & N_TYPE) == N_UNDF;
            if (open != undefined) continue;
            s.items[s.count++] = (Symbol){p + t->stroff + n[k].n_un.n_strx, (n[k].n_desc & (open ? N_WEAK_REF : N_WEAK_DEF)) != 0};
        }
    }
    if (s.count) qsort(s.items, s.count, sizeof *s.items, by_symbol);
    return s;
}

/* Of all objects of a program together, each once. */
static Symbols read_all(Arena *a, const char *dir) {
    size_t count;
    char **files = list_dir(a, dir, ".o", &count);
    Symbols all = {0};
    for (size_t i = 0; i < count; i++) {
        const Symbols s = read_symbols(a, text(a, "%s/%s", dir, files[i]), true);
        Symbol *more = arena_alloc(a, (all.count + s.count + 1) * sizeof *more);
        if (all.count) memcpy(more, all.items, all.count * sizeof *more);
        if (s.count) memcpy(more + all.count, s.items, s.count * sizeof *more);
        all.items = more;
        all.count += s.count;
    }
    if (all.count) qsort(all.items, all.count, sizeof *all.items, by_symbol);
    size_t kept = 0;
    for (size_t i = 0; i < all.count; i++) {
        if (kept && !strcmp(all.items[kept - 1].name, all.items[i].name)) all.items[kept - 1].weak &= all.items[i].weak;
        else all.items[kept++] = all.items[i];
    }
    all.count = kept;
    return all;
}

/* Whether a library of the case could define it: its name is a part of the symbol. */
static bool is_of_case(Case *c, const char *symbol) {
    if (strstr(symbol, "FORCE_LOAD")) return false;
    for (int i = 0; i < c->count - 1; i++)
        if (strstr(symbol, text(&c->arena, "%zu%s", strlen(c->modules[i].name), c->modules[i].name))) return true;
    return false;
}

static bool has_reason(const char *reasons, const char *key) {
    const size_t n = strlen(key);
    for (const char *p = reasons; p && *p;) {
        if (!strncmp(p, key, n) && p[n] == ' ') return true;
        p = strchr(p, '\n');
        if (p) p++;
    }
    return false;
}

static void compare_symbols(Case *c, const char *module, Symbols ours, Symbols theirs, bool of_case) {
    const char *reasons = read_file(&c->arena, text(&c->arena, "%s/symbols", c->path), NULL);
    int told = 0, for_linker = 0;
    for (size_t i = 0, k = 0; i < ours.count || k < theirs.count;) {
        const int order = i == ours.count ? 1 : k == theirs.count ? -1 : strcmp(ours.items[i].name, theirs.items[k].name);
        const Symbol *s = order <= 0 ? &ours.items[i] : &theirs.items[k];
        const bool differs = order || ours.items[i].weak != theirs.items[k].weak;
        i += order <= 0;
        k += order >= 0;
        if (!differs || (of_case && !is_of_case(c, s->name))) continue;
        const char *key = text(&c->arena, "%s %c%s", module, order < 0 ? '+' : order ? '-' : '~', s->name);
        if (has_reason(reasons, key)) continue;
        c->differences++;
        /* one name for each version of the system: they are counted */
        if (!strncmp(s->name, "$ld$", 4)) for_linker++;
        else if (told++ < (opt.verbose ? 60 : 6)) put(&c->report, text(&c->arena, "    symbol: %s\n", key));
    }
    if (for_linker) put(&c->report, text(&c->arena, "    symbol: %s: %d of the linker's own ($ld$)\n", module, for_linker));
    if (told > (opt.verbose ? 60 : 6)) put(&c->report, text(&c->arena, "    symbol: %s: %d in all\n", module, told));
}

static void check_symbols(Case *c, bool libraries, bool program) {
    Arena *a = &c->arena;
    const char *ours = set_dir(c, OURS, false), *theirs = set_dir(c, ONONE, false);
    for (int i = 0; libraries && i < c->count - 1; i++) {
        const char *file = text(a, "lib%s.dylib", c->modules[i].name);
        compare_symbols(c, c->modules[i].name, read_symbols(a, text(a, "%s/%s", ours, file), false),
                        read_symbols(a, text(a, "%s/%s", theirs, file), false), false);
    }
    const char *name = c->modules[c->count - 1].name;
    if (program) compare_symbols(c, name, read_all(a, text(a, "%s/%s.objects", ours, name)), read_all(a, text(a, "%s/objects", theirs)), true);
}

/* ---- Programs with errors ---- */

/* "module/file.swift:line" of every error in `log`, sorted, each once. */
static const char *places(Case *c, const char *log) {
    Arena *a = &c->arena;
    size_t count = 0, cap = 1;
    for (const char *p = log; *p; p++) cap += *p == '\n';
    const char **lines = arena_alloc(a, (cap + 1) * sizeof *lines);
    const size_t skip = strlen(c->path) + 1;
    for (const char *p = log; *p;) {
        const size_t n = strcspn(p, "\n");
        const char *line = text_n(a, p, n), *mark = strstr(line, ": error: ");
        p += n + (p[n] == '\n');
        const char *at = mark ? strstr(line, c->path) : NULL, *dot = at ? strstr(at, ".swift:") : NULL;
        if (!dot || dot > mark) continue;
        const char *number = dot + 7;
        lines[count++] = text_n(a, at + skip, (size_t)(number - at) - skip + strspn(number, "0123456789"));
    }
    if (count) qsort(lines, count, sizeof *lines, by_name);
    Buffer b = {0};
    for (size_t i = 0; i < count; i++)
        if (!i || strcmp(lines[i], lines[i - 1])) put(&b, lines[i]), put(&b, "\n");
    return finish(a, &b);
}

static void test_wrong(Case *c) {
    Arena *a = &c->arena;
    const char *path = text(a, "%s/errors.txt", c->path), *want = read_file(a, path, NULL);
    const char *dir = set_dir(c, OURS, false), *stock = text(a, "%s/stock", c->work), *why = "";
    make_dir(dir);
    if (opt.record) {
        make_dir(stock);
        Buffer log = {0};
        for (int i = 0; i < c->count; i++) {
            const Module *m = &c->modules[i];
            size_t count;
            char **files = list_dir(a, source_dir(c, m, false), ".swift", &count);
            Args args = {0};
            ADD(&args, opt.swiftc, "-target", opt.target, "-sdk", opt.sdk, "-swift-version", opt.swift_version, "-module-name", m->name,
                "-I", stock, "-emit-module", "-emit-module-path", text(a, "%s/%s.swiftmodule", stock, m->name), "-c", "-wmo", "-o",
                text(a, "%s/%s.o", stock, m->name));
            bool script = false;
            for (size_t k = 0; k < count; k++) script |= !strcmp(files[k], "main.swift");
            if (!script) add(&args, "-parse-as-library");
            for (int k = 0; k < m->option_count; k++) add(&args, m->options[k]);
            for (size_t k = 0; k < count; k++) add(&args, text(a, "%s/%s", source_dir(c, m, false), files[k]));
            put(&log, run(a, args.argv, NULL, NULL, opt.timeout, true).out);
        }
        want = places(c, finish(a, &log));
        write_file(path, want, strlen(want));
    }
    if (!want || !*want) return say(c, UNUSABLE, "errors.txt", "the stock compiler finds no error");
    Buffer log = {0};
    bool accepted = true;
    for (int i = 0; i < c->count; i++) {
        accepted &= compile_ours(c, i, dir, false, &why);
        const char *name = text(a, "%s/%s.log", dir, c->modules[i].name);
        const char *all = read_file(a, name, NULL);
        put(&log, all ? all : "");
    }
    const char *got = places(c, finish(a, &log));
    c->runs++;
    if (!strcmp(got, want)) c->right++;
    else if (accepted) say(c, WRONG, "accepted", "want errors at %s", want);
    else say(c, REFUSED, "for another reason", "want errors at %s got %s: %s", want, got, why);
}

/* ---- Cases ---- */

static bool load_case(Case *c) {
    Arena *a = &c->arena;
    char *lines = read_file(a, text(a, "%s/modules", c->path), NULL);
    if (!lines) return say(c, UNUSABLE, "modules", "no such file"), false;
    for (char *line; (line = strsep(&lines, "\n"));) {
        if (!*line) continue;
        if (c->count == MAX_MODULES) return say(c, UNUSABLE, "modules", "too many"), false;
        Module *m = &c->modules[c->count++];
        m->name = strsep(&line, " ");
        for (char *word; (word = strsep(&line, " "));)
            if (*word && m->option_count < MAX_ARGS) m->options[m->option_count++] = word;
        m->newer = is_dir(text(a, "%s/%s@2", c->path, m->name));
        c->newer |= m->newer;
        size_t files;
        (void)list_dir(a, source_dir(c, m, false), ".swift", &files);
        if (!files) return say(c, UNUSABLE, m->name, "no files"), false;
    }
    return c->count > 0 || (say(c, UNUSABLE, "modules", "empty"), false);
}

static void hash_dir(CC_SHA256_CTX *h, Arena *a, const char *dir) {
    size_t count;
    char **files = list_dir(a, dir, ".swift", &count);
    for (size_t i = 0; i < count; i++) {
        size_t size = 0;
        const char *data = read_file(a, text(a, "%s/%s", dir, files[i]), &size);
        CC_SHA256_Update(h, files[i], (CC_LONG)strlen(files[i]) + 1);
        CC_SHA256_Update(h, &size, sizeof size);
        CC_SHA256_Update(h, data ? data : "", (CC_LONG)size);
    }
}

static const char *cache_key(Case *c) {
    Arena *a = &c->arena;
    CC_SHA256_CTX h;
    unsigned char sum[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256_Init(&h);
    const char *const all[] = {CACHE_FORMAT, opt.compiler_id, opt.sdk, opt.target, opt.swift_version, read_file(a, text(a, "%s/modules", c->path), NULL)};
    for (size_t i = 0; i < sizeof all / sizeof *all; i++) CC_SHA256_Update(&h, all[i], (CC_LONG)strlen(all[i]) + 1);
    for (int i = 0; i < c->count; i++)
        for (int newer = 0; newer <= c->modules[i].newer; newer++) hash_dir(&h, a, source_dir(c, &c->modules[i], newer));
    CC_SHA256_Final(sum, &h);
    char *key = arena_alloc(a, 33);
    for (int i = 0; i < 16; i++) snprintf(key + 2 * i, 3, "%02x", sum[i]);
    return key;
}

/* Built in a place of its own and moved into the cache when it is whole. */
static bool find_stock(Case *c) {
    Arena *a = &c->arena;
    const char *entry = text(a, "%s/%s", opt.cache, cache_key(c));
    c->cached = entry;
    if (is_dir(entry)) return true;
    c->cached = text(a, "%s/stock", c->work);
    make_dir(c->cached);
    if (!build_stock(c)) return false;
    if (rename(c->cached, entry) == 0 || is_dir(entry)) c->cached = entry;
    return true;
}

static void test_case(Case *c) {
    Arena *a = &c->arena;
    const double start = now();
    c->work = text(a, "%s/%s", opt.keep ? opt.keep : work_root, c->name);
    for (char *p = (char *)(uintptr_t)c->work + strlen(opt.keep ? opt.keep : work_root) + 1; *p; p++) if (*p == '/') *p = '.';
    make_dir(c->work);
    if (!load_case(c)) return;
    if (!strncmp(c->name, "wrong/", 6)) {
        test_wrong(c);
        c->seconds = now() - start;
        return;
    }
    if (!find_stock(c)) return;
    Run want[2] = {0};
    for (int newer = 0; newer <= c->newer; newer++) {
        want[newer] = run_with(c, text(a, "%s/program", set_dir(c, ONONE, false)), set_dir(c, ONONE, newer));
        const Run also = run_with(c, text(a, "%s/program", set_dir(c, OPT, false)), set_dir(c, OPT, newer));
        if (also.status != want[newer].status || strcmp(also.out, want[newer].out))
            say(c, UNUSABLE, "the stock compiler", "prints something else at -O: %.200s", also.out);
        if (want[newer].status < 0) say(c, UNUSABLE, "the stock program", "ends with %d: %.300s", want[newer].status, want[newer].err);
        if (!check_recorded(c, newer ? "expected.2.txt" : "expected.txt", &want[newer])) return;
    }
    if (c->state == UNUSABLE) return;
    bool libraries[2] = {false, false};
    const bool program = build_ours(c, false, &libraries[0]);
    if (c->newer) (void)build_ours(c, true, &libraries[1]);
    for (int newer = 0; newer <= c->newer; newer++) {
        for (int p = OURS; p < MAKERS; p++)
            for (int l = OURS; l < MAKERS; l++)
                if ((p == OURS || l == OURS) && (p != OURS || program) && (l != OURS || libraries[newer])) check_run(c, p, l, newer, &want[newer]);
    }
    check_symbols(c, libraries[0], program);
    c->seconds = now() - start;
}

static Case *cases;
static int case_count;
static pthread_mutex_t printing = PTHREAD_MUTEX_INITIALIZER;

static void *worker(void *unused) {
    for (int i; (i = atomic_fetch_add(&next_case, 1)) < case_count && !stopping;) {
        Case *c = &cases[i];
        test_case(c);
        pthread_mutex_lock(&printing);
        if (c->state != WHOLE || c->differences || opt.verbose) {
            printf("%s %s, %d of %d runs right%s\n%s", c->name, STATE[c->state], c->right, c->runs,
                   c->differences ? text(&c->arena, ", %d symbols differ", c->differences) : "", c->report.data ? c->report.data : "");
            fflush(stdout);
        }
        pthread_mutex_unlock(&printing);
        if (!opt.keep) remove_tree(c->work);
        arena_free(&c->arena);
    }
    return unused;
}

static bool is_wanted(const char *name, char **names, int count) {
    for (int i = 0; i < count; i++) {
        const size_t n = strlen(names[i]);
        if (!strncmp(name, names[i], n) && (!name[n] || name[n] == '/')) return true;
    }
    return count == 0;
}

static void find_cases(char **names, int count) {
    Arena *a = &forever;
    size_t features, items;
    char **feature = list_dir(a, opt.corpus, "", &features);
    int cap = 0;
    for (size_t f = 0; f < features; f++) {
        const char *dir = text(a, "%s/%s", opt.corpus, feature[f]);
        if (!is_dir(dir)) continue;
        char **item = list_dir(a, dir, "", &items);
        for (size_t i = 0; i < items; i++) {
            const char *name = text(a, "%s/%s", feature[f], item[i]);
            if (!is_wanted(name, names, count)) continue;
            if (case_count == cap) {
                cap = cap ? cap * 2 : 64;
                cases = realloc(cases, (size_t)cap * sizeof *cases);
                if (!cases) die("out of memory");
            }
            cases[case_count++] = (Case){.name = name, .path = text(a, "%s/%s", opt.corpus, name)};
        }
    }
}

static int report(double seconds) {
    int states[5] = {0}, runs = 0, right = 0, equal = 0, wrong_ones = 0, wrong_right = 0, pairs = 0, pairs_right = 0, lost = 0,
        accepted = 0;
    const char *before = opt.baseline ? read_file(&forever, opt.baseline, NULL) : NULL;
    Buffer whole = {0};
    for (int i = 0; i < case_count; i++) {
        const Case *c = &cases[i];
        const bool bad = !strncmp(c->name, "wrong/", 6);
        wrong_ones += bad;
        wrong_right += bad && c->state == WHOLE;
        accepted += bad && c->state == WRONG;
        states[c->state] += !bad || c->state > WRONG;
        runs += c->runs, right += c->right;
        equal += !bad && c->state == WHOLE && !c->differences;
        pairs += c->newer;
        pairs_right += c->newer && c->state == WHOLE;
        if (c->state == WHOLE) put(&whole, c->name), put(&whole, "\n");
        else if (before && has_reason(before, c->name)) lost++, printf("LOST %s\n", c->name);
    }
    if (opt.results) write_file(opt.results, whole.data ? whole.data : "", whole.len);
    printf("MODULES whole=%d refused=%d wrong=%d broken=%d unusable=%d lost=%d runs=%d/%d symbols-equal=%d newer=%d/%d errors=%d/%d "
           "accepted=%d seconds=%.0f\n", states[WHOLE], states[REFUSED], states[WRONG], states[BROKEN], states[UNUSABLE], lost,
           right, runs, equal, pairs_right, pairs, wrong_right, wrong_ones,
           accepted, seconds);
    return states[WRONG] || states[BROKEN] || states[UNUSABLE] || lost;
}

static const char *first_line(Run r) { return r.out[strcspn(r.out, "\n")] = 0, r.out; }

int main(int argc, char **argv) {
    const struct { const char *name; const char **text; bool *flag; int *number; } known[] = {
        {"--rapidc", &opt.rapidc, 0, 0}, {"--sdk-image", &opt.sdk_image, 0, 0}, {"--sdk-table", &opt.sdk_table, 0, 0},
        {"--corpus", &opt.corpus, 0, 0}, {"--cache", &opt.cache, 0, 0}, {"--platform", &opt.platform, 0, 0},
        {"--simulator", &opt.simulator, 0, 0}, {"--minos", &opt.minos, 0, 0}, {"--sdk-version", &opt.sdk_version, 0, 0},
        {"--swift-version", &opt.swift_version, 0, 0}, {"--baseline", &opt.baseline, 0, 0}, {"--results", &opt.results, 0, 0},
        {"--keep", &opt.keep, 0, 0}, {"--record", 0, &opt.record, 0}, {"--verbose", 0, &opt.verbose, 0}, {"--jobs", 0, 0, &opt.jobs},
        {"--timeout", 0, 0, &opt.timeout}};
    int at = 1;
    for (; at < argc && !strncmp(argv[at], "--", 2); at++) {
        size_t k = 0;
        while (k < sizeof known / sizeof *known && strcmp(argv[at], known[k].name)) k++;
        if (k == sizeof known / sizeof *known) die("unknown option %s", argv[at]);
        if (known[k].flag) { *known[k].flag = true; continue; }
        if (++at == argc) die("%s needs a value", known[k].name);
        if (known[k].text) *known[k].text = argv[at];
        else *known[k].number = atoi(argv[at]);
    }
    if (!opt.rapidc || !opt.sdk_image || !opt.sdk_table || !opt.corpus || !opt.cache) die("see the top of the source for the options");
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    Arena *a = &forever;
    const char **const paths[] = {&opt.rapidc, &opt.sdk_image, &opt.sdk_table, &opt.corpus, &opt.cache, &opt.keep};
    make_dir(opt.cache);
    if (opt.keep) make_dir(opt.keep);
    for (size_t i = 0; i < sizeof paths / sizeof *paths; i++) {
        if (*paths[i] && !(*paths[i] = realpath(*paths[i], NULL))) die("a path that does not exist");
    }
    opt.ios = !strncmp(opt.platform, "ios", 3);
    if (!opt.minos) opt.minos = "26.0";
    if (!mkdtemp(work_root)) die("no working directory");
    opt.sdk = first_line(run(a, (const char *[]){"xcrun", "--sdk", opt.ios ? "iphonesimulator" : "macosx", "--show-sdk-path", NULL}, NULL, NULL, 60, false));
    opt.swiftc = first_line(run(a, (const char *[]){"xcrun", "-f", "swiftc", NULL}, NULL, NULL, 60, false));
    opt.compiler_id = run(a, (const char *[]){opt.swiftc, "--version", NULL}, NULL, NULL, 60, false).out;
    opt.target = text(a, opt.ios ? "arm64-apple-ios%s-simulator" : "arm64-apple-macosx%s", opt.minos);
    find_cases(argv + at, argc - at);
    const double start = now();
    pthread_t threads[64];
    if (opt.jobs < 1 || opt.jobs > 64) opt.jobs = 6;
    for (int i = 0; i < opt.jobs; i++) pthread_create(&threads[i], NULL, worker, NULL);
    for (int i = 0; i < opt.jobs; i++) pthread_join(threads[i], NULL);
    remove_tree(work_root);
    return report(now() - start) ? 1 : 0;
}
