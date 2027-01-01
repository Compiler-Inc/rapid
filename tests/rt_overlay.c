/*
 * rt_overlay.c — run a Swift program on runtime types that our compiler wrote.
 *
 *   rt_overlay --ours OURS.o [--keep-ref SYMBOL]... [--expect SYMBOL]... [--module M] [--symbols] FILE.swift...
 *
 * swiftc compiles the files at -Onone and at -O. In its objects every external symbol that OURS.o defines too becomes a
 * weak definition, so the linker takes ours. The program must print what swiftc's own build prints.
 *   --keep-ref SYMBOL   take this one from swiftc although we define it
 *   --expect SYMBOL     fail if OURS.o does not define it
 *   --symbols           do not run anything; list what swiftc defines and OURS.o does not
 * Exit status: 0 equal, 1 our error, 2 the case itself is broken.
 */
#include <errno.h>
#include <fcntl.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

typedef struct { char *data; size_t len; } Bytes;
typedef struct { const char **v; size_t n, cap; } Names;

static void die(const char *what, const char *arg) {
    fprintf(stderr, "rt_overlay: %s: %s\n", what, arg);
    exit(2);
}

static void push(Names *n, const char *s) {
    if (n->n == n->cap) {
        n->cap = n->cap ? n->cap * 2 : 64;
        n->v = realloc(n->v, n->cap * sizeof(*n->v));
        if (!n->v) die("out of memory", s);
    }
    n->v[n->n++] = s;
}

static int by_name(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }
static bool has(const Names *n, const char *s) { return n->n && bsearch(&s, n->v, n->n, sizeof(*n->v), by_name); }

static Bytes read_file(const char *path) {
    Bytes b = { NULL, 0 };
    FILE *f = fopen(path, "rb");
    struct stat st;
    if (!f || fstat(fileno(f), &st) != 0) die(strerror(errno), path);
    b.len = (size_t)st.st_size;
    b.data = malloc(b.len + 1);
    if (!b.data || fread(b.data, 1, b.len, f) != b.len) die("cannot read", path);
    b.data[b.len] = '\0';
    fclose(f);
    return b;
}

/* Calls `each` for every external definition of a 64-bit object. */
static void each_definition(const char *path, Bytes b, void (*each)(struct nlist_64 *, const char *, void *), void *ctx) {
    struct mach_header_64 *h = (struct mach_header_64 *)b.data;
    if (b.len < sizeof(*h) || h->magic != MH_MAGIC_64) die("not a 64-bit object", path);
    size_t at = sizeof(*h);
    for (uint32_t i = 0; i < h->ncmds; i++) {
        struct load_command *lc = (struct load_command *)(b.data + at);
        if (lc->cmd == LC_SYMTAB) {
            struct symtab_command *st = (struct symtab_command *)lc;
            struct nlist_64 *syms = (struct nlist_64 *)(b.data + st->symoff);
            for (uint32_t k = 0; k < st->nsyms; k++)
                if ((syms[k].n_type & N_TYPE) == N_SECT && (syms[k].n_type & N_EXT) && !(syms[k].n_type & N_PEXT))
                    each(&syms[k], b.data + st->stroff + syms[k].n_un.n_strx, ctx);
        }
        at += lc->cmdsize;
    }
}

static void collect(struct nlist_64 *n, const char *name, void *ctx) { (void)n; push(ctx, name); }

typedef struct { const Names *ours, *keep; size_t changed; } Weaken;
static void weaken(struct nlist_64 *n, const char *name, void *ctx) {
    Weaken *w = ctx;
    if (!has(w->ours, name) || has(w->keep, name)) return;
    n->n_desc |= N_WEAK_DEF;
    w->changed++;
}

static void missing(struct nlist_64 *n, const char *name, void *ctx) {
    (void)n;
    if (!has(ctx, name)) printf("  %s\n", name);
}

/* Run a program; its output goes to `out`. Returns the wait status. The program is stopped after `seconds`. */
static int run(char *const argv[], const char *out, unsigned seconds) {
    char limit[64];
    snprintf(limit, sizeof(limit), "alarm %u; exec @ARGV", seconds);
    size_t n = 0;
    while (argv[n]) n++;
    char **av = calloc(n + 4, sizeof(*av));
    if (!av) die("out of memory", argv[0]);
    av[0] = "/usr/bin/perl";
    av[1] = "-e";
    av[2] = limit;
    memcpy(av + 3, argv, n * sizeof(*av));
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, out, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    pid_t pid;
    int status = -1;
    if (posix_spawn(&pid, av[0], &fa, NULL, av, environ) != 0) die("cannot start", argv[0]);
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    posix_spawn_file_actions_destroy(&fa);
    free(av);
    return status;
}

static void show(const char *title, const char *path) {
    Bytes b = read_file(path);
    printf("%s\n%.3000s\n", title, b.data);
    free(b.data);
}

static void describe(const char *who, int status) {
    if (WIFSIGNALED(status)) printf("  %s: signal %d\n", who, WTERMSIG(status));
    else printf("  %s: exit %d\n", who, WEXITSTATUS(status));
}

/* Print the first line that differs. */
static void show_difference(const char *want, const char *got) {
    unsigned line = 1;
    while (*want && *want == *got) {
        if (*want == '\n') line++;
        want++;
        got++;
    }
    printf("  line %u, from the difference on\n    want: %.*s\n    got:  %.*s\n", line, (int)strcspn(want, "\n"), want,
           (int)strcspn(got, "\n"), got);
}

int main(int argc, char **argv) {
    Names files = { 0 }, keep = { 0 }, expect = { 0 }, ours = { 0 };
    const char *our_path = NULL, *module = "M";
    bool only_symbols = false;
    for (int i = 1; i < argc; i++) {
        bool more = i + 1 < argc;
        if (!strcmp(argv[i], "--ours") && more) our_path = argv[++i];
        else if (!strcmp(argv[i], "--keep-ref") && more) push(&keep, argv[++i]);
        else if (!strcmp(argv[i], "--expect") && more) push(&expect, argv[++i]);
        else if (!strcmp(argv[i], "--module") && more) module = argv[++i];
        else if (!strcmp(argv[i], "--symbols")) only_symbols = true;
        else if (argv[i][0] == '-') die("unknown option", argv[i]);
        else push(&files, argv[i]);
    }
    if (!our_path || !files.n) die("usage", "rt_overlay --ours OURS.o FILE.swift...");
    setvbuf(stdout, NULL, _IOLBF, 0);
    Bytes mine = read_file(our_path);
    each_definition(our_path, mine, collect, &ours);
    if (ours.n) qsort(ours.v, ours.n, sizeof(*ours.v), by_name);
    if (keep.n) qsort(keep.v, keep.n, sizeof(*keep.v), by_name);
    for (size_t i = 0; i < expect.n; i++)
        if (!has(&ours, expect.v[i])) {
            printf("FAIL not defined by us: %s\n", expect.v[i]);
            return 1;
        }

    char dir[] = "/tmp/rt_overlay.XXXXXX";
    if (!mkdtemp(dir)) die("mkdtemp", strerror(errno));
    char log[64], ref[64], mixed[64], out_ref[64], out_mixed[64], map[64];
    snprintf(log, sizeof(log), "%s/log", dir);
    snprintf(ref, sizeof(ref), "%s/ref", dir);
    snprintf(mixed, sizeof(mixed), "%s/mixed", dir);
    snprintf(out_ref, sizeof(out_ref), "%s/ref.txt", dir);
    snprintf(out_mixed, sizeof(out_mixed), "%s/mixed.txt", dir);
    snprintf(map, sizeof(map), "%s/map.json", dir);
    char **objs = calloc(files.n, sizeof(*objs));
    char **av = calloc(files.n * 2 + 32, sizeof(*av));
    FILE *f = fopen(map, "w");
    if (!objs || !av || !f) die("cannot write", map);
    fputs("{", f);
    for (size_t i = 0; i < files.n; i++) {
        objs[i] = malloc(96);
        if (!objs[i]) die("out of memory", files.v[i]);
        snprintf(objs[i], 96, "%s/%zu.o", dir, i);
        fprintf(f, "%s\"%s\":{\"object\":\"%s\"}", i ? "," : "", files.v[i], objs[i]);
    }
    fputs("}", f);
    fclose(f);

    int result = 0;
    const char *levels[] = { "-Onone", "-O" };
    for (int l = 0; l < 2 && result != 2; l++) {
        size_t n = 0;
        const char *base[] = { "/usr/bin/xcrun", "swiftc", "-c", "-module-name", module, "-enable-testing",
            "-swift-version", "5", "-suppress-warnings", "-target", "arm64-apple-macos15.0", "-output-file-map", map,
            levels[l], "-no-whole-module-optimization" };
        for (size_t i = 0; i < sizeof(base) / sizeof(base[0]); i++) av[n++] = (char *)base[i];
        for (size_t i = 0; i < files.n; i++) av[n++] = (char *)files.v[i];
        av[n] = NULL;
        if (run(av, log, 300) != 0) {
            show("BROKEN CASE compile", log);
            result = 2;
            break;
        }
        const char *link[] = { "/usr/bin/xcrun", "swiftc", "-target", "arm64-apple-macos15.0", "-o", NULL };
        const size_t nlink = sizeof(link) / sizeof(link[0]);
        for (size_t i = 0; i < nlink; i++) av[i] = (char *)link[i];
        for (size_t i = 0; i < files.n; i++) av[nlink + i] = objs[i];
        av[nlink + files.n] = NULL;
        if (only_symbols) {
            for (size_t i = 0; i < files.n; i++) {
                Bytes b = read_file(objs[i]);
                printf("%s %s\n", levels[l], files.v[i]);
                each_definition(objs[i], b, missing, &ours);
                free(b.data);
            }
            continue;
        }
        av[nlink - 1] = ref;
        if (run(av, log, 300) != 0) {
            show("BROKEN CASE link", log);
            result = 2;
            break;
        }
        int want = run((char *[]){ ref, NULL }, out_ref, 20);
        Weaken w = { &ours, &keep, 0 };
        for (size_t i = 0; i < files.n; i++) {
            Bytes b = read_file(objs[i]);
            each_definition(objs[i], b, weaken, &w);
            FILE *o = fopen(objs[i], "wb");
            if (!o || fwrite(b.data, 1, b.len, o) != b.len || fclose(o) != 0) die("cannot write", objs[i]);
            free(b.data);
        }
        av[nlink - 1] = mixed;
        av[nlink + files.n] = (char *)our_path;
        av[nlink + files.n + 1] = NULL;
        if (run(av, log, 300) != 0) {
            show("FAIL link", log);
            result = 1;
            continue;
        }
        int got = run((char *[]){ mixed, NULL }, out_mixed, 20);
        Bytes a = read_file(out_ref), b = read_file(out_mixed);
        if (want == got && a.len == b.len && !memcmp(a.data, b.data, a.len)) {
            printf("PASS %s: %zu bytes of output, %zu definitions replaced\n", levels[l], a.len, w.changed);
        } else {
            printf("FAIL %s\n", levels[l]);
            describe("swiftc", want);
            describe("ours", got);
            show_difference(a.data, b.data);
            result = 1;
        }
        free(a.data);
        free(b.data);
    }
    for (size_t i = 0; i < files.n; i++) unlink(objs[i]);
    const char *temps[] = { log, ref, mixed, out_ref, out_mixed, map };
    for (size_t i = 0; i < sizeof(temps) / sizeof(temps[0]); i++) unlink(temps[i]);
    rmdir(dir);
    return result;
}
