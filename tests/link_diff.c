/* Differential link test: our objects against the stock compiler's, for the same Swift files.
 *
 * build: clang -std=c11 -O2 -Wall -Wextra -Werror tests/link_diff.c -o link_diff
 * usage: link_diff --rapidc PATH [options] CASE...
 *        link_diff --objects PAIRS.tsv
 *        link_diff --rapidc PATH --corpus DIR [options] [FEATURE | FEATURE/CASE]...
 *
 * A CASE is a directory of Swift files that form one module, or a single Swift file. `main.swift`, if there is one, is
 * the driver: the stock compiler always builds it. Every other file is a subject. For each subject the tool
 *   1. compares external symbols: a symbol that the stock object defines and another stock object of the module needs
 *      must be defined by ours ("missing", an error); other symbols that only the stock object defines are listed as
 *      "unmatched" (an error with --strict); module symbols that ours needs and nothing defines are "unresolved";
 *   2. links both ways, at -Onone and at -O without whole-module optimization: our subject with the other stock
 *      objects, and the stock subject with our other objects. At the end it links all of our objects together;
 *   3. runs each program and compares its standard output and exit status with the stock build.
 * A case without main.swift is linked as a dynamic library and not run, unless its only file has top-level code.
 * A subject that our compiler refuses is a fallback: it is counted and is no error, except with --require-native.
 *
 * With --corpus the cases are DIR/<feature>/<case>/, `expected.txt` in each holds the output of the stock compiler
 * (--record writes it), and the tool ends with a table for each feature: compiled, refused and wrong subjects.
 *
 * --one NAMES compiles with the one general path only, and with these of its capabilities open: names with commas, or
 * `all`. --plain leaves path selection and capabilities to the compiler. Build the tester from the same tree so it knows
 * whether the default can write dependency images. For error cases it requests the diagnostic report for line numbers.
 * With neither option the older path compiles alone. With --one a second table counts by capability (one/one_caps.def): a case or
 * file stands in the row of every capability that it uses, so the rows add up to more than the corpus. Files refused
 * before the path looked for capabilities are in a row of their own. --sdk-image PATH names the image that the path reads
 * the libraries from.
 *
 * A case may have C and Objective-C beside its Swift files. `bridge.h` is its bridging header. Its *.c and *.m are
 * compiled by clang and linked into every program; they may include the header that the stock compiler writes for the
 * module, M-Swift.h. With a `module.modulemap` in the case, or a `clang.txt`, the case is a folder of modules (-I) of
 * both sides. `clang.txt` has options for C, one on each line: clang gets them, and both Swift compilers behind -Xcc.
 * @CASE in an option is the folder of the case.
 *
 * A case may have a file `options`, see tests/link_case.h: the system it needs, language modes, features, and more modules
 * than the one. Cases that the mode or this machine leaves out are counted as skipped. A case can be a wrong program,
 * which both compilers have to reject on the same lines, see tests/link_reject.h, and can name a known fault.
 *
 * Programs with an object of ours are linked with -dead_strip at -O, as release builds of apps are: they must do what the
 * reference does without. --link-args ARGS gives the linker more arguments for these links, with commas between them, and
 * --linker PATH links them with another linker.
 *
 * With --platform ios-simulator everything is built for the iOS simulator. --simulator UDID runs the programs on that
 * booted device; without it they are only linked. A case may hold `expected.ios.txt` where the output differs.
 *
 * --swift-version 5 compiles both sides in language mode 5 (6 without it). A case may hold `expected.5.txt`, and
 * `expected.ios.5.txt`, where the output differs.
 *
 * --programs DIR keeps every program that is right, and the stock programs of the same cases, for tests/stress.c: the
 * program as <feature>.<case>.<label> and beside it, with `.want` at the end, what it prints.
 *
 * With --objects it compares finished objects only. Each line of the file has the module name, our object and the stock
 * object of the same source, and the tool lists the external symbols of that module that only the stock object defines.
 * Private symbols, and copies of functions from the standard library, are left out.
 *
 * The stock objects and their output are kept in a cache directory, keyed by the sources, the flags, the compiler and
 * the SDK, so only the first run of a case starts the stock compiler.
 *
 * --baseline FILE names the subjects that were compiled before, as --results writes them. One that is not compiled any
 * more is "lost", also when its case or file is gone; with features or cases named, only those are looked at. The line NEW
 * counts what is compiled and not in the file yet: until it is recorded, nobody notices when it is lost again.
 * tests/features/baseline.tsv belongs to the older path, baseline.one.tsv to `--one all`. To record, keep the lines of
 * --results whose third field is `compiled`.
 *
 * The exit status is 0 if nothing failed, 1 if something did or a --baseline subject is not compiled any more, 2 for a
 * case that the stock compiler itself cannot build or run, or whose output is not the recorded one.
 */
#include <CommonCrypto/CommonDigest.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <libproc.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <mach/mach_time.h>
#include <poll.h>
#include <pthread.h>
#include <regex.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MODULE "M"
#define MAX_MODULES 8
#define CACHE_FORMAT "link_diff 1"
#define MAX_FILES 32 /* a set of files is a bit mask */
#define MAX_ARGS 256
#define MAX_CAPS 64
#define NAME_BEGIN '\1' /* a mangled name inside a message, demangled when it is printed */
#define NAME_END '\2'

enum { ONONE, OPT, LEVELS };
static const char *const LEVEL_NAME[LEVELS] = {"-Onone", "-O"};

/* Symbols that the stock compiler emits for its own use: outlined copies, caches, reflection and force-load markers. */
static const char PRIVATE[] =
    "_FORCE_LOAD_|WO[a-z]+$|^_symbolic|^_associated|^_get_|swift_instantiate|swift_memcpy|swift_noop"
    "|swift_reflection_version|M[RdDXa]?R$|Md$|W[lL]$|TW$|MXX$|XXMXX$|Tm$|T[fgGB][0-9a-z_]*n?$|Tg5$";

extern char **environ;

/* ---- memory: one arena for each case, freed at once ---- */

typedef struct Block { struct Block *next; size_t used, cap; } Block;
typedef struct { Block *head; } Arena;

static void die(const char *format, ...) {
    va_list ap;
    va_start(ap, format);
    fputs("link_diff: ", stderr);
    vfprintf(stderr, format, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(3);
}

static void *arena_alloc(Arena *a, size_t n) {
    n = (n + 15) & ~(size_t)15;
    if (!a->head || a->head->cap - a->head->used < n) {
        size_t cap = n > 65536 ? n : 65536;
        Block *b = malloc(sizeof(Block) + 16 + cap);
        if (!b) die("out of memory");
        *b = (Block){a->head, 0, cap};
        a->head = b;
    }
    char *base = (char *)(((uintptr_t)(a->head + 1) + 15) & ~(uintptr_t)15);
    void *p = base + a->head->used;
    a->head->used += n;
    return memset(p, 0, n);
}

static void arena_free(Arena *a) {
    while (a->head) {
        Block *next = a->head->next;
        free(a->head);
        a->head = next;
    }
}

static char *text_n(Arena *a, const char *s, size_t n) {
    char *p = arena_alloc(a, n + 1);
    memcpy(p, s, n);
    return p;
}

__attribute__((format(printf, 2, 3))) static char *text(Arena *a, const char *format, ...) {
    va_list ap, again;
    va_start(ap, format);
    va_copy(again, ap);
    int n = vsnprintf(NULL, 0, format, ap);
    char *p = arena_alloc(a, (size_t)n + 1);
    vsnprintf(p, (size_t)n + 1, format, again);
    va_end(again);
    va_end(ap);
    return p;
}

typedef struct { char *data; size_t len, cap; } Buffer;

static void put_n(Buffer *b, const char *s, size_t n) {
    if (b->len + n + 1 > b->cap) {
        b->cap = (b->len + n + 1) * 2;
        b->data = realloc(b->data, b->cap);
        if (!b->data) die("out of memory");
    }
    if (n) memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = 0;
}

static void put(Buffer *b, const char *s) { put_n(b, s, strlen(s)); }

static void put_quoted(Buffer *b, const char *s) {
    put(b, "\"");
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        char tmp[8];
        if (c == '"' || c == '\\') put_n(b, (char[]){'\\', *s}, 2);
        else if (c == '\n') put(b, "\\n");
        else if (c == '\t') put(b, "\\t");
        else if (c == '\r') put(b, "\\r");
        else if (c < 32 && c != NAME_BEGIN && c != NAME_END) snprintf(tmp, sizeof tmp, "\\u%04x", c), put(b, tmp);
        else put_n(b, s, 1);
    }
    put(b, "\"");
}

static char *finish(Arena *a, Buffer *b) {
    char *p = text_n(a, b->data ? b->data : "", b->len);
    free(b->data);
    *b = (Buffer){0};
    return p;
}

/* ---- files ---- */

static char *read_file(Arena *a, const char *path, size_t *size) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (fd < 0) return NULL;
    if (fstat(fd, &st) != 0) return close(fd), NULL;
    char *p = arena_alloc(a, (size_t)st.st_size + 1);
    size_t n = 0;
    for (ssize_t got; n < (size_t)st.st_size && (got = read(fd, p + n, (size_t)st.st_size - n)) > 0;) n += (size_t)got;
    close(fd);
    if (size) *size = n;
    return p;
}

static bool write_file(const char *path, const char *data, size_t n) {
    FILE *f = fopen(path, "we");
    if (!f) return false;
    bool ok = fwrite(data, 1, n, f) == n;
    return fclose(f) == 0 && ok;
}

static bool is_dir(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static int remove_entry(const char *path, const struct stat *st, int type, struct FTW *ftw) {
    (void)st, (void)type, (void)ftw;
    return remove(path);
}

/* Programs that were killed may still write for a moment, so it tries again. */
static void remove_tree(const char *path) {
    for (int i = 0; i < 10 && access(path, F_OK) == 0; i++) {
        if (i) usleep(50000);
        nftw(path, remove_entry, 16, FTW_DEPTH | FTW_PHYS);
    }
}

static int by_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* Sorted names in a directory that end in `suffix`. */
static char **list_dir(Arena *a, const char *path, const char *suffix, size_t *count) {
    size_t n = 0, cap = 64, len = strlen(suffix);
    char **names = arena_alloc(a, cap * sizeof *names);
    DIR *d = opendir(path);
    *count = 0;
    if (!d) return names;
    for (struct dirent *e; (e = readdir(d));) {
        size_t l = strlen(e->d_name);
        if (e->d_name[0] == '.' || l < len || strcmp(e->d_name + l - len, suffix) != 0) continue;
        if (n == cap) {
            char **more = arena_alloc(a, 2 * cap * sizeof *more);
            memcpy(more, names, n * sizeof *more);
            names = more;
            cap *= 2;
        }
        names[n++] = text(a, "%s", e->d_name);
    }
    closedir(d);
    qsort(names, n, sizeof *names, by_name);
    *count = n;
    return names;
}

/* ---- programs ---- */

typedef struct { int status; char *out; size_t out_len; char *err; } Run; /* status -signal, -999 for a time-out */

static atomic_bool stopping;

static void on_signal(int sig) { (void)sig, stopping = true; }

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

/* Processor time of a program, of the children it has waited for, and of those that still run. In ticks of the machine. */
static uint64_t processor_ticks(pid_t pid, int depth) {
    struct rusage_info_v4 u;
    if (proc_pid_rusage(pid, RUSAGE_INFO_V4, (rusage_info_t *)&u)) return 0;
    uint64_t ticks = u.ri_user_time + u.ri_system_time + u.ri_child_user_time + u.ri_child_system_time;
    pid_t children[256];
    int n = depth < 8 ? proc_listchildpids(pid, children, (int)sizeof children) : 0;
    for (int i = 0; i < n && i < 256; i++) ticks += processor_ticks(children[i], depth + 1);
    return ticks;
}

/* The limit of a program does not depend on how busy the machine is: `seconds` of processor time, or as long, and at least
 * a minute, without using any. Time is counted in rounds of this watcher, and a round that comes late as a short one.
 * For a program that wakes up again and again without coming to an end there is a limit in all. */
typedef struct { double seconds, still, all, last; uint64_t most, before; } Watch;

static bool out_of_time(Watch *w, pid_t pid) {
    static mach_timebase_info_data_t base;
    if (!base.denom) mach_timebase_info(&base);
    const double at = now(), step = at - w->last < 0.1 ? at - w->last : 0.1;
    w->last = at, w->all += step, w->still += step;
    const uint64_t ticks = processor_ticks(pid, 0);
    if (ticks > w->most) w->most = ticks;
    if ((double)(w->most - w->before) * base.numer / base.denom > 2e7) w->before = w->most, w->still = 0;
    return (double)w->most * base.numer / base.denom / 1e9 > w->seconds || w->still > (w->seconds > 60 ? w->seconds : 60) ||
           w->all > 10 * w->seconds + 600;
}

/* Runs a program in its own process group, with limits on time and memory. `merge` puts stderr into `out`. */
static Run run(Arena *a, const char *const *argv, const char *cwd, double seconds, bool merge) {
    enum { LIMIT_MB = 6144 };
    Run r = {.status = -1, .out = "", .err = ""};
    int fds[2][2];
    if (stopping) return r;
    for (int i = 0; i < 2; i++)
        if (pipe(fds[i]) != 0) die("pipe: %s", strerror(errno));
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attr;
    sigset_t none;
    sigemptyset(&none);
    posix_spawn_file_actions_init(&actions);
    posix_spawnattr_init(&attr);
    posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&actions, fds[0][1], 1);
    posix_spawn_file_actions_adddup2(&actions, merge ? fds[0][1] : fds[1][1], 2);
#if defined(__MAC_OS_X_VERSION_MAX_ALLOWED) && __MAC_OS_X_VERSION_MAX_ALLOWED >= 260000
    if (cwd) posix_spawn_file_actions_addchdir(&actions, cwd);
#else
    if (cwd) posix_spawn_file_actions_addchdir_np(&actions, cwd);
#endif
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETSIGMASK);
    posix_spawnattr_setpgroup(&attr, 0);
    posix_spawnattr_setsigmask(&attr, &none);
    pid_t pid;
    int error = posix_spawnp(&pid, argv[0], &actions, &attr, (char *const *)(uintptr_t)argv, environ);
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attr);
    close(fds[0][1]);
    close(fds[1][1]);
    Buffer got[2] = {0};
    if (error) {
        put(&got[0], argv[0]), put(&got[0], ": "), put(&got[0], strerror(error));
    } else {
        struct pollfd p[2] = {{fds[0][0], POLLIN, 0}, {fds[1][0], POLLIN, 0}};
        Watch watch = {.seconds = seconds, .last = now()};
        const char *killed = NULL;
        while ((p[0].fd >= 0 || p[1].fd >= 0) && !killed) {
            poll(p, 2, 50);
            for (int i = 0; i < 2; i++) {
                char chunk[65536];
                if (p[i].fd < 0 || !p[i].revents) continue;
                ssize_t n = read(p[i].fd, chunk, sizeof chunk);
                if (n > 0) put_n(&got[i], chunk, (size_t)n);
                else if (n == 0 || errno != EINTR) p[i].fd = -1;
            }
            struct rusage_info_v4 usage;
            if (out_of_time(&watch, pid)) killed = "timeout";
            else if (stopping) killed = "stopped";
            else if (got[0].len + got[1].len > 64u << 20) killed = "too much output";
            else if (proc_pid_rusage(pid, RUSAGE_INFO_V4, (rusage_info_t *)&usage) == 0 &&
                     usage.ri_phys_footprint >> 20 > LIMIT_MB) killed = "too much memory";
        }
        int status = 0;
        while (!killed) { /* the output is closed, so the program ends now, unless it closed it by itself */
            pid_t w = waitpid(pid, &status, WNOHANG);
            if (w == pid || (w < 0 && errno != EINTR)) break;
            if (out_of_time(&watch, pid) || stopping) killed = "timeout";
            else usleep(500);
        }
        if (killed) {
            kill(-pid, SIGKILL);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            got[0].len = 0;
            put(&got[0], killed);
            r.status = -999;
        } else {
            r.status = WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status);
        }
    }
    close(fds[0][0]);
    close(fds[1][0]);
    r.out_len = got[0].len;
    r.out = finish(a, &got[0]);
    r.err = finish(a, &got[1]);
    return r;
}

/* ---- symbols ---- */

typedef struct { const char **names; size_t count; } Names; /* sorted */
typedef struct { Names defined, undefined; bool has_main, ok; } Symbols;

static bool contains(const Names *set, const char *name) {
    return set->count && bsearch(&name, set->names, set->count, sizeof *set->names, by_name);
}

/* The external symbols of an arm64 object, as `nm -g` lists them. */
static Symbols read_symbols(Arena *a, const char *path) {
    Symbols s = {0};
    size_t size = 0;
    const char *p = read_file(a, path, &size);
    const struct mach_header_64 *h = (const void *)p;
    if (!p || size < sizeof *h || h->magic != MH_MAGIC_64) return s;
    size_t at = sizeof *h;
    for (uint32_t i = 0; i < h->ncmds && at + sizeof(struct load_command) <= size; i++) {
        const struct load_command *lc = (const void *)(p + at);
        if (lc->cmd == LC_SYMTAB && at + sizeof(struct symtab_command) <= size) {
            const struct symtab_command *t = (const void *)lc;
            if (t->symoff + (uint64_t)t->nsyms * sizeof(struct nlist_64) > size || t->stroff + (uint64_t)t->strsize > size)
                return s;
            const struct nlist_64 *n = (const void *)(p + t->symoff);
            s.defined.names = arena_alloc(a, (t->nsyms + 1) * sizeof(char *));
            s.undefined.names = arena_alloc(a, (t->nsyms + 1) * sizeof(char *));
            for (uint32_t k = 0; k < t->nsyms; k++) {
                if ((n[k].n_type & N_STAB) || !(n[k].n_type & N_EXT) || n[k].n_un.n_strx >= t->strsize) continue;
                const char *name = p + t->stroff + n[k].n_un.n_strx;
                bool undefined = (n[k].n_type & N_TYPE) == N_UNDF && n[k].n_value == 0;
                Names *set = undefined ? &s.undefined : &s.defined;
                set->names[set->count++] = name;
                if (!undefined && !strcmp(name, "_main")) s.has_main = true;
            }
            s.ok = true;
        }
        if (lc->cmdsize < sizeof *lc) return s;
        at += lc->cmdsize;
    }
    if (s.defined.count) qsort(s.defined.names, s.defined.count, sizeof(char *), by_name);
    if (s.undefined.count) qsort(s.undefined.names, s.undefined.count, sizeof(char *), by_name);
    return s;
}

/* ---- options and tools ---- */

typedef struct { const char *argv[MAX_ARGS]; int count, objects, output; } LinkCommand;

static struct {
    const char *rapidc, *sdk_table, *swiftc, *swift_version, *minos, *sdk_version, *corpus, *cache, *results, *baseline,
        *platform, *simulator, *objects, *one, *sdk_image, *link_args, *linker, *programs;
    int timeout, jobs;
    bool strict, require_native, verbose, keep, record, quiet, debug, ios, run, some, plain;
    const char *compiler_id, *sdk, *simctl, *host, *clang;
} opt = {.swiftc = "swiftc", .swift_version = "6", .sdk_version = "27.0", .timeout = 20, .jobs = 8, .platform = "macos"};

static Arena forever;
static regex_t private_symbol;
static char work_root[] = "/tmp/link_diff.XXXXXX";

static char *first_line(Run r) { return r.out[strcspn(r.out, "\n")] = 0, r.out; }

/* Splits a command line that the stock driver prints with -###, where unusual arguments are in quotes. */
static LinkCommand parse_link_command(char *line) {
    LinkCommand c = {.objects = -1, .output = -1};
    char *in = line;
    while (*in && *in != '\n' && c.count < MAX_ARGS - 1) {
        char *out = in, *start = in, quote = 0;
        for (; *in && *in != '\n' && (quote || *in != ' '); in++) {
            if (*in == '\\' && quote != '\'' && in[1]) *out++ = *++in;
            else if (quote ? *in == quote : (*in == '"' || *in == '\'')) quote = quote ? 0 : *in;
            else *out++ = *in;
        }
        while (*in == ' ') in++;
        bool last = !*in || *in == '\n';
        if (last) in = "";
        *out = 0;
        if (!*start) continue;
        size_t n = strlen(start);
        if (n > 9 && !strcmp(start + n - 9, "/object.o")) c.objects = c.count;
        if (n > 8 && !strcmp(start + n - 8, "/program")) c.output = c.count;
        c.argv[c.count++] = start;
    }
    return c;
}

static const char *target_of(Arena *a, const char *minos) {
    return text(a, opt.ios ? "arm64-apple-ios%s-simulator" : "arm64-apple-macos%s", minos);
}

/* How the stock driver links, for each oldest system that a case asks for: a program and a dynamic library. */
typedef struct LinkTarget { struct LinkTarget *next; const char *minos; LinkCommand command[2]; } LinkTarget;
static LinkTarget *link_targets;
static pthread_mutex_t link_lock = PTHREAD_MUTEX_INITIALIZER;

static const LinkCommand *link_command(const char *minos, bool library) {
    Arena *a = &forever;
    pthread_mutex_lock(&link_lock);
    LinkTarget *t = link_targets;
    while (t && strcmp(t->minos, minos) != 0) t = t->next;
    if (!t) {
        const char *object = text(a, "%s/object.o", work_root), *program = text(a, "%s/program", work_root);
        write_file(object, "", 0);
        t = arena_alloc(a, sizeof *t);
        *t = (LinkTarget){.next = link_targets, .minos = text(a, "%s", minos)};
        for (int kind = 0; kind < 2; kind++) {
            Run r = run(a, (const char *[]){opt.swiftc, "-###", object, "-o", program, "-target", target_of(a, minos), "-sdk",
                                            opt.sdk, kind ? "-emit-library" : NULL, NULL}, NULL, 60, false);
            t->command[kind] = parse_link_command(r.out);
            if (!stopping && (r.status != 0 || t->command[kind].objects < 0 || t->command[kind].output < 0))
                die("cannot read the link command of %s: %s%s", opt.swiftc, r.out, r.err);
        }
        link_targets = t;
    }
    pthread_mutex_unlock(&link_lock);
    return &t->command[library];
}

static void find_tools(void) {
    Arena *a = &forever;
    opt.sdk = first_line(run(a, (const char *[]){"xcrun", "--sdk", opt.ios ? "iphonesimulator" : "macosx",
                                              "--show-sdk-path", NULL}, NULL, 60, false));
    if (!strchr(opt.swiftc, '/'))
        opt.swiftc = first_line(run(a, (const char *[]){"xcrun", "-f", opt.swiftc, NULL}, NULL, 60, false));
    if (opt.simulator) opt.simctl = first_line(run(a, (const char *[]){"xcrun", "-f", "simctl", NULL}, NULL, 60, false));
    Run id = run(a, (const char *[]){opt.swiftc, "--version", NULL}, NULL, 60, false);
    if (id.status != 0) die("cannot run %s: %s", opt.swiftc, id.out);
    opt.clang = first_line(run(a, (const char *[]){"xcrun", "-f", "clang", NULL}, NULL, 60, false));
    opt.compiler_id = id.out;
}

/* ---- cases ---- */

#include "link_case.h"

typedef struct Problem { struct Problem *next; const char *subject, *kind, *detail; } Problem;
typedef struct { Problem *first, **end; int count; } Problems;
typedef enum { UNKNOWN, COMPILED, REFUSED, WRONG } State;
static const char *const STATE_NAME[] = {"unknown", "compiled", "refused", "wrong"};

typedef struct Outcome { struct Outcome *next; uint32_t mask; int level; bool good; Run run; char *log; } Outcome;

typedef struct {
    Arena arena;
    const char *path, *name, *feature; /* feature is NULL without --corpus */
    char *work;
    CaseOptions options;
    const char *minos, *target;
    struct { const char *name, *image; int first, count; bool untested; Args args; } module[MAX_MODULES]; /* last is the case */
    int modules, files, main; /* main is -1 without a main.swift that drives the others */
    bool script; /* the driver is a subject, or there is none */
    char *source[MAX_FILES], *stem[MAX_FILES]; /* the stem of a file in another module has the name of that in front */
    const char *theirs[LEVELS][MAX_FILES], *ours[MAX_FILES], *refusal[MAX_FILES];
    Symbols their_symbols[LEVELS][MAX_FILES], our_symbols[MAX_FILES];
    State state[MAX_FILES];
    Run expected;
    Outcome *outcomes;
    Problems errors, notes;
    int checks, native, refused;
    double our_time;
    const char *broken;
    uint64_t caps[MAX_FILES]; /* with --one: a bit for each capability that the file uses */
    char **foreign; /* the C and Objective-C files of the case, by name */
    const char **foreign_object, **c_options;
    size_t foreign_count, c_option_count;
    int error_line[MAX_FILES][32], error_count[MAX_FILES]; /* with --one: where ours found an error of the program */
    bool no_subject[MAX_FILES]; /* of a case with `expect errors`: stock finds nothing wrong in this file */
    bool closed; /* `open` names a fault that is not there any more */
} Case;

static void add_problem(Case *c, Problems *list, const char *subject, const char *kind, char *detail) {
    Problem *p = arena_alloc(&c->arena, sizeof *p);
    *p = (Problem){NULL, subject, kind, detail};
    if (!list->end) list->end = &list->first;
    *list->end = p;
    list->end = &p->next;
    list->count++;
}

static bool ends_in(const char *s, const char *suffix) {
    size_t n = strlen(s), k = strlen(suffix);
    return n >= k && !strcmp(s + n - k, suffix);
}

static char *put_folder(Arena *a, const char *option, const char *folder) {
    Buffer b = {0};
    for (const char *at; (at = strstr(option, "@CASE")); option = at + 5) put_n(&b, option, (size_t)(at - option)), put(&b, folder);
    put(&b, option);
    return finish(a, &b);
}

/* What the case has of C: its files to compile, its options, and for `args` those that show its headers to Swift. */
static void load_foreign(Case *c, const char *folder, Args *args) {
    Arena *a = &c->arena;
    size_t n, options = 0;
    char **names = list_dir(a, folder, "", &n), *lines = read_file(a, text(a, "%s/clang.txt", folder), NULL);
    c->foreign = arena_alloc(a, (n + 1) * sizeof *c->foreign);
    c->foreign_object = arena_alloc(a, (n + 1) * sizeof *c->foreign_object);
    for (size_t i = 0; i < n; i++)
        if (ends_in(names[i], ".c") || ends_in(names[i], ".m")) c->foreign[c->foreign_count++] = names[i];
    for (const char *p = lines; p && *p; p++) options += *p == '\n';
    c->c_options = arena_alloc(a, (options + 2) * sizeof *c->c_options);
    if (access(text(a, "%s/bridge.h", folder), R_OK) == 0) {
        add_arg(a, args, "-import-objc-header");
        add_arg(a, args, text(a, "%s/bridge.h", folder));
    }
    if (lines || access(text(a, "%s/module.modulemap", folder), R_OK) == 0) {
        add_arg(a, args, "-I");
        add_arg(a, args, folder);
    }
    for (char *line; lines && (line = strsep(&lines, "\n")) != NULL;) {
        if (!*line) continue;
        const char *option = put_folder(a, line, folder);
        c->c_options[c->c_option_count++] = option;
        add_arg(a, args, "-Xcc");
        add_arg(a, args, option);
    }
}

static bool add_file(Case *c, const char *path, const char *module) {
    Arena *a = &c->arena;
    char *full = realpath(path, NULL);
    if (!full) return c->broken = text(a, "%s: %s", path, strerror(errno)), false;
    const int i = c->files++;
    c->source[i] = text(a, "%s", full);
    free(full);
    const char *base = strrchr(c->source[i], '/') + 1;
    size_t len = strlen(base);
    c->stem[i] = text_n(a, base, len > 6 && !strcmp(base + len - 6, ".swift") ? len - 6 : len);
    if (module) c->stem[i] = text(a, "%s/%s", module, c->stem[i]);
    else if (!strcmp(c->stem[i], "main") && !c->options.no_driver && !c->options.rejected) c->main = i;
    return true;
}

/* The files of one module, from the folder `path`. `name` is NULL for the case itself. */
static bool load_module(Case *c, const char *path, const char *name) {
    Arena *a = &c->arena;
    size_t n = 1;
    if (c->modules == MAX_MODULES) return c->broken = "too many modules", false;
    const int k = c->modules++;
    c->module[k].name = name ? name : MODULE;
    c->module[k].first = c->files;
    add_args(a, &c->module[k].args, &c->options.args);
    if (is_dir(path)) {
        char **names = list_dir(a, path, ".swift", &n);
        if (n == 0) return c->broken = text(a, "no Swift files in %s", path), false;
        if (n > (size_t)(MAX_FILES - c->files)) return c->broken = "too many files", false;
        for (size_t i = 0; i < n; i++) if (!add_file(c, text(a, "%s/%s", path, names[i]), name)) return false;
    } else if (!add_file(c, path, name)) {
        return false;
    }
    c->module[k].count = c->files - c->module[k].first;
    c->module[k].untested = c->options.untested;
    if (!name) return true;
    CaseOptions own = read_options(a, path);
    if (own.wrong || own.minos || own.no_driver || own.modules.count)
        return c->broken = text(a, "%s/options: %s", name, own.wrong ? own.wrong : "a module has only arguments of its own"), false;
    add_args(a, &c->module[k].args, &own.args);
    c->module[k].untested |= own.untested;
    return true;
}

static bool load_case(Case *c) {
    Arena *a = &c->arena;
    c->main = -1;
    c->options = read_options(a, c->path);
    if (c->options.wrong) return c->broken = text(a, "options: %s", c->options.wrong), false;
    c->minos = c->options.minos && by_version(c->options.minos, opt.minos) > 0 ? c->options.minos : opt.minos;
    c->target = target_of(a, c->minos);
    for (size_t i = 0; i < c->options.modules.count; i++) {
        const char *name = c->options.modules.items[i];
        if (!load_module(c, text(a, "%s/%s", c->path, name), name)) return false;
    }
    if (!load_module(c, c->path, NULL)) return false;
    char *folder = is_dir(c->path) ? realpath(c->path, NULL) : NULL;
    if (folder) load_foreign(c, text(a, "%s", folder), &c->module[c->modules - 1].args);
    free(folder);
    c->script = (c->options.no_driver || c->options.rejected) && !access(text(a, "%s/main.swift", c->path), R_OK);
    if (opt.corpus && c->files - (c->main >= 0) < 1) return c->broken = "no file to test beside main.swift", false;
    return true;
}

/* On a simulator the program is not our child, so it has to be found by its path if it does not end. */
static Run run_program(Arena *a, const char *exe) {
    if (!opt.simulator) return run(a, (const char *[]){exe, NULL}, NULL, opt.timeout, false);
    Run r = run(a, (const char *[]){opt.simctl, "spawn", opt.simulator, exe, NULL}, NULL, opt.timeout, false);
    if (r.status == -999) run(a, (const char *[]){"/usr/bin/pkill", "-9", "-f", exe, NULL}, NULL, 10, false);
    return r;
}

/* Links the objects and runs the program. The result has a log if the linker fails. `ours`: not the reference, and
 * the level of the stock objects in it. */
static Outcome link_and_run(Case *c, const char *label, const char *const *objects, bool program, bool ours, int level) {
    Arena *a = &c->arena;
    Outcome o = {0};
    const LinkCommand *command = link_command(c->minos, !program);
    const char **argv = arena_alloc(a, (MAX_ARGS + MAX_FILES + c->foreign_count) * sizeof *argv);
    const char *exe = text(a, "%s/%s", c->work, label);
    int n = 0;
    for (int i = 0; i < command->count; i++) {
        if (i == command->objects) {
            for (int k = 0; k < c->files; k++) argv[n++] = objects[k];
            for (size_t k = 0; k < c->foreign_count; k++) argv[n++] = c->foreign_object[k];
        } else argv[n++] = i == command->output ? exe : command->argv[i];
    }
    if (ours && opt.linker) argv[0] = opt.linker;
    if (ours && level == OPT) argv[n++] = "-dead_strip";
    if (ours && opt.link_args)
        for (char *more = text(a, "%s", opt.link_args), *arg; (arg = strsep(&more, ",")) != NULL && n < MAX_ARGS;) argv[n++] = arg;
    argv[n] = NULL;
    Run link = run(a, argv, NULL, 300, true);
    if (link.status != 0) {
        Buffer b = {0};
        int lines = 0;
        for (char *line = link.out, *end; *line && lines < 8; line = end) {
            end = line + strcspn(line, "\n");
            if (*end) *end++ = 0;
            if (strstr(line, "Undefined") || strstr(line, "referenced") || strstr(line, "\"_") ||
                strstr(line, "duplicate") || strstr(line, "error")) {
                if (lines++) put(&b, "\n");
                put(&b, line);
            }
        }
        if (!lines) put(&b, "the linker failed");
        o.log = finish(a, &b);
        o.run.status = link.status;
        return o;
    }
    if (!program || !opt.run) {
        o.run.out = "linked", o.run.out_len = 6;
    } else {
        o.run = run_program(a, exe);
    }
    if (!opt.keep && !opt.programs) unlink(exe);
    return o;
}

static bool same_output(const Run *x, const Run *y) {
    return x->status == y->status && x->out_len == y->out_len && !memcmp(x->out, y->out, x->out_len);
}

/* ---- the stock compiler's side ---- */

/* Everything in the folder of a case may decide what it prints, only not its Swift files, which are counted by themselves,
 * and the recorded outputs. */
static void add_folder(CC_SHA256_CTX *sha, Arena *a, const char *folder, const char *under) {
    size_t n;
    char **names = list_dir(a, folder, "", &n);
    for (size_t i = 0; i < n; i++) {
        char *path = text(a, "%s/%s", folder, names[i]), *name = text(a, "%s%s", under, names[i]);
        if (is_dir(path)) {
            add_folder(sha, a, path, text(a, "%s/", name));
            continue;
        }
        if (!*under && (ends_in(name, ".swift") || !strncmp(name, "expected.", 9))) continue;
        size_t size = 0;
        const char *data = read_file(a, path, &size);
        CC_SHA256_Update(sha, name, (CC_LONG)strlen(name) + 1);
        CC_SHA256_Update(sha, &size, sizeof size);
        if (data) CC_SHA256_Update(sha, data, (CC_LONG)size);
    }
}

static char *cache_key(Case *c) {
    CC_SHA256_CTX sha;
    unsigned char digest[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256_Init(&sha);
    const char *parts[] = {CACHE_FORMAT, opt.compiler_id, opt.sdk, c->target, opt.swift_version, opt.run ? "run" : "link"};
    for (size_t i = 0; i < sizeof parts / sizeof *parts; i++) CC_SHA256_Update(&sha, parts[i], (CC_LONG)strlen(parts[i]) + 1);
    for (int i = 0; i < c->files; i++) {
        size_t size = 0;
        const char *data = read_file(&c->arena, c->source[i], &size);
        CC_SHA256_Update(&sha, c->stem[i], (CC_LONG)strlen(c->stem[i]) + 1);
        CC_SHA256_Update(&sha, &size, sizeof size);
        if (data) CC_SHA256_Update(&sha, data, (CC_LONG)size);
    }
    if (is_dir(c->path)) add_folder(&sha, &c->arena, c->path, "");
    for (size_t i = 0; i < c->options.args.count; i++)
        CC_SHA256_Update(&sha, c->options.args.items[i], (CC_LONG)strlen(c->options.args.items[i]) + 1);
    CC_SHA256_Final(digest, &sha);
    char hex[33];
    for (int i = 0; i < 16; i++) snprintf(hex + 2 * i, 3, "%02x", digest[i]);
    return text(&c->arena, "%s/%s", opt.cache, hex);
}

static void use_reference(Case *c, const char *dir) {
    for (int level = 0; level < LEVELS; level++)
        for (int i = 0; i < c->files; i++)
            c->theirs[level][i] = text(&c->arena, "%s/%s/%s.o", dir, LEVEL_NAME[level] + 1, c->stem[i]);
    for (size_t i = 0; i < c->foreign_count; i++) c->foreign_object[i] = text(&c->arena, "%s/clang/%s.o", dir, c->foreign[i]);
}

static bool load_reference(Case *c, const char *dir) {
    char *status = read_file(&c->arena, text(&c->arena, "%s/status", dir), NULL);
    c->expected.out = read_file(&c->arena, text(&c->arena, "%s/output", dir), &c->expected.out_len);
    if (!status || !c->expected.out) return false;
    c->expected.status = atoi(status);
    use_reference(c, dir);
    return true;
}

static char *error_lines(Arena *a, char *log) {
    Buffer b = {0};
    for (char *line = log, *end; *line && b.len < 800; line = end) {
        end = line + strcspn(line, "\n");
        if (*end) *end++ = 0;
        if (strstr(line, "error")) put(&b, b.len ? "\n" : ""), put(&b, line);
    }
    return finish(a, &b);
}

/* Compiles the C and Objective-C files of the case. They find the module's header in `dir`. */
static bool build_foreign(Case *c, const char *dir) {
    Arena *a = &c->arena;
    if (c->foreign_count) mkdir(text(a, "%s/clang", dir), 0755);
    for (size_t i = 0; i < c->foreign_count; i++) {
        const char *head[] = {opt.clang, "-c", "-O1", "-fmodules", "-target", c->target, "-isysroot", opt.sdk, "-I", dir,
                              "-o", c->foreign_object[i], c->foreign[i]};
        const size_t heads = sizeof head / sizeof *head;
        const char **argv = arena_alloc(a, (heads + c->c_option_count + 2) * sizeof *argv);
        memcpy(argv, head, sizeof head);
        if (c->c_option_count) memcpy(argv + heads, c->c_options, c->c_option_count * sizeof *argv);
        if (ends_in(c->foreign[i], ".m")) argv[heads + c->c_option_count] = "-fobjc-arc";
        Run r = run(a, argv, c->path, 300, true);
        if (r.status != 0) return c->broken = text(a, "clang %s: %s", c->foreign[i], error_lines(a, r.out)), false;
    }
    return true;
}

#include "link_reject.h"

/* Compiles one module of the case with the stock compiler. Objects of module M go to `out`, those of another module to a
 * folder in it; the module files that later ones import are in `out`. */
static bool stock_module(Case *c, int k, int level, const char *out) {
    Arena *a = &c->arena;
    const bool app = k == c->modules - 1, library = app ? c->main < 0 && !c->script : true;
    const char *name = c->module[k].name, *cwd = app ? out : text(a, "%s/%s", out, name);
    Args args = {0};
    const char *head[] = {opt.swiftc, "-c", "-j1", "-module-name", name, "-swift-version",
                          opt.swift_version, "-target", c->target, "-sdk", opt.sdk, LEVEL_NAME[level]};
    mkdir(cwd, 0755);
    for (size_t i = 0; i < sizeof head / sizeof *head; i++) add_arg(a, &args, head[i]);
    if (!c->module[k].untested) add_arg(a, &args, "-enable-testing");
    if (level == OPT) add_arg(a, &args, "-no-whole-module-optimization");
    if (app && c->options.rejected) add_arg(a, &args, "-continue-building-after-errors"); /* the errors of every file */
    add_args(a, &args, &c->module[k].args);
    if (app && c->foreign_count && level == ONONE)
        add_arg(a, &args, "-emit-objc-header-path"), add_arg(a, &args, text(a, "%s/../" MODULE "-Swift.h", out));
    if (c->modules > 1) add_arg(a, &args, "-I"), add_arg(a, &args, out);
    if (!app) add_arg(a, &args, "-emit-module-path"), add_arg(a, &args, text(a, "%s/%s.swiftmodule", out, name));
    for (int i = 0; i < c->module[k].count; i++) add_arg(a, &args, c->source[c->module[k].first + i]);
    add_arg(a, &args, library ? "-parse-as-library" : NULL);
    add_arg(a, &args, NULL);
    Run r = run(a, args.items, cwd, 300, true);
    if (app && c->options.rejected) {
        c->expected = (Run){.out = rejected_lines(a, r.out)};
        c->expected.out_len = strlen(c->expected.out);
        if (r.status == 0) c->broken = "swiftc accepts a case that expects errors";
        else if (!c->expected.out_len) c->broken = "swiftc fails without an error in a file of the case";
        return !c->broken;
    }
    if (r.status != 0 && app && library && c->files == 1 && strstr(r.out, "top level")) {
        args.items[args.count - 2] = NULL;
        r = run(a, args.items, cwd, 300, true);
    }
    if (r.status != 0) c->broken = text(a, "swiftc %s: %s", LEVEL_NAME[level], error_lines(a, r.out));
    return r.status == 0;
}

/* Compiles the case with the stock compiler, twice, and stores the objects and the output in the cache. */
static bool build_reference(Case *c, const char *entry) {
    Arena *a = &c->arena;
    char *dir = text(a, "%s.%d.%s", entry, (int)getpid(), strrchr(c->work, '/') + 1);
    if (mkdir(dir, 0755) != 0) return c->broken = text(a, "%s: %s", dir, strerror(errno)), false;
    use_reference(c, dir);
    for (int level = 0; level < LEVELS && !c->broken; level++) {
        const char *out = text(a, "%s/%s", dir, LEVEL_NAME[level] + 1);
        mkdir(out, 0755);
        for (int k = 0; k < c->modules && !c->broken; k++) stock_module(c, k, level, out);
        if (c->broken || c->options.rejected) break;
        if (level == ONONE && !build_foreign(c, dir)) break;
        bool program = false;
        for (int i = 0; i < c->files && !program; i++) program = read_symbols(a, c->theirs[level][i]).has_main;
        Outcome o = link_and_run(c, text(a, "reference%s", LEVEL_NAME[level]), c->theirs[level], program, false, level);
        if (o.log) c->broken = text(a, "swiftc %s cannot link: %s", LEVEL_NAME[level], o.log);
        else if (o.run.status == -999) c->broken = text(a, "swiftc %s: the program was stopped: %s", LEVEL_NAME[level], o.run.out);
        else if (level == ONONE) c->expected = o.run;
        else if (!same_output(&o.run, &c->expected)) c->broken = "the program prints different output at -Onone and -O";
    }
    char *status = text(a, "%d\n", c->expected.status);
    if (!c->broken && (!write_file(text(a, "%s/output", dir), c->expected.out, c->expected.out_len) ||
                       !write_file(text(a, "%s/status", dir), status, strlen(status))))
        c->broken = text(a, "cannot write to %s", dir);
    if (!c->broken) {
        /* Another run may have stored the same entry. Then ours goes away. */
        if (rename(dir, entry) != 0 && !is_dir(entry)) c->broken = text(a, "%s: %s", entry, strerror(errno));
        use_reference(c, entry);
    }
    remove_tree(dir);
    return !c->broken;
}

static void check_recorded(Case *c) {
    Arena *a = &c->arena;
    const bool mode_5 = !strcmp(opt.swift_version, "5");
    /* The first one that exists counts. A new output goes into the first one that is allowed. */
    const char *const names[] = {opt.ios && mode_5 ? "expected.ios.5.txt" : NULL, mode_5 ? "expected.5.txt" : NULL,
                                 opt.ios ? "expected.ios.txt" : NULL, "expected.txt"};
    char *path = NULL, *own = NULL;
    for (size_t i = 0; i < sizeof names / sizeof *names && !path; i++) {
        if (!names[i]) continue;
        path = text(a, "%s/%s", c->path, names[i]);
        if (!own) own = path;
        if (access(path, R_OK) != 0) path = NULL;
    }
    if (!path) path = opt.ios && !mode_5 ? text(a, "%s/expected.txt", c->path) : own;
    Buffer b = {0};
    put_n(&b, c->expected.out, c->expected.out_len);
    if (c->expected.status != 0) put(&b, text(a, "[exit status %d]\n", c->expected.status));
    size_t n = b.len, size = 0;
    char *got = finish(a, &b);
    const char *want = read_file(a, path, &size);
    if (opt.record) {
        if (want && size == n && !memcmp(want, got, n)) return;
        if (want) path = own;
        if (!write_file(path, got, n)) c->broken = text(a, "cannot write %s", path);
        return;
    }
    if (!want) c->broken = "expected.txt is missing, use --record";
    else if (size != n || memcmp(want, got, n) != 0) c->broken = "the stock compiler's output differs from expected.txt";
}

/* ---- our side ---- */

static const char *const CAP_NAME[] = {
#define ONE_CAP(id, name, state) name,
#include "../one/one_caps.def"
#undef ONE_CAP
};
enum { CAPS = sizeof CAP_NAME / sizeof *CAP_NAME };
_Static_assert(CAPS <= MAX_CAPS, "a set of capabilities is a bit mask");

/* Every file needs BASE. Its default tells us whether a plain call supports module images. */
enum {
#define ONE_CAP(id, name, state) DEFAULT_##id = DEFAULT_STATE_##state,
    DEFAULT_STATE_OPEN = 1, DEFAULT_STATE_CLOSED = 0,
#include "../one/one_caps.def"
#undef ONE_CAP
};

/* Splits off the next field of a line whose fields end at tabs. */
static char *field(char **line) {
    char *f = strsep(line, "\t");
    return f ? f : "";
}

/* The report of the one general path, format in one/pipe_report.c. Its files are numbered as in our batch. The first
 * reason of a file, without its place in the source, becomes its refusal, so that equal ones can be counted. */
static void read_one_report(Case *c, int k, const char *path) {
    Arena *a = &c->arena;
    int file[MAX_FILES], files = 0;
    bool reason[MAX_FILES] = {false};
    char *rest = read_file(a, path, NULL);
    for (int i = c->module[k].first; i < c->module[k].first + c->module[k].count; i++)
        if (i != c->main) file[files++] = i;
    for (char *line; rest && (line = strsep(&rest, "\n")) != NULL;) {
        char *number = field(&line), *kind = field(&line), *third = field(&line), *caps = field(&line), *end;
        long n = strtol(number, &end, 10);
        if (end == number || n < 0 || n >= files) continue;
        int i = file[n];
        if (!strcmp(kind, "file")) {
            for (char *name; (name = strsep(&caps, ",")) != NULL;)
                for (int k = 0; k < CAPS; k++)
                    if (!strcmp(name, CAP_NAME[k])) c->caps[i] |= 1ull << k;
            continue;
        }
        const int at = atoi(field(&line));
        if (!strcmp(third, "source") && at && c->error_count[i] < 32) c->error_line[i][c->error_count[i]++] = at;
        if (c->refusal[i] && !reason[i]) {
            for (int skip = 0; skip < 2; skip++) field(&line); /* column and place */
            char *why = text(a, "%s, %s, %s: %s", kind, third, caps, field(&line)), *out = why;
            for (const char *in = why; *in; out++) { /* "for 3 expressions" and "for 4 expressions" are one reason */
                size_t digits = in > why && in[-1] == ' ' ? strspn(in, "0123456789") : 0;
                *out = digits ? 'N' : *in;
                in += digits ? digits : 1;
            }
            *out = 0;
            c->refusal[i] = why;
            reason[i] = true;
        }
    }
}

/* Batch stdout is a protocol. Diagnostics, a crash after a write and a stale artifact cannot substitute for a verdict. */
static const char *batch_results(Case *c, int first, int after, Run r, const char *image, const char *const *objects) {
    bool refused = false;
    int next = first;
    for (char *line = r.out, *end; *line; line = end) {
        end = line + strcspn(line, "\n");
        if (*end) *end++ = 0;
        char *path = strchr(line, '\t');
        if (!path) continue;
        *path++ = 0;
        bool fallback = !strcmp(line, "FALLBACK");
        if (!fallback && strcmp(line, "OK")) continue;
        char *why = strchr(path, '\t');
        if (why) *why++ = 0;
        if (fallback ? !why || !*why : why != NULL) return "invalid file verdict";
        if (next == c->main && next < after) next++;
        if (next >= after || strcmp(path, c->source[next])) return "unexpected or repeated file verdict";
        if (fallback) {
            c->refusal[next] = why;
            refused = true;
        }
        next++;
    }
    if (r.status != (image && refused ? 1 : 0)) return "unexpected batch exit";
    if (next == c->main && next < after) next++;
    if (next != after) return "missing file verdict";
    struct stat st;
    if (image && refused && !lstat(image, &st)) return "image of a refused module";
    if (image && !refused && (lstat(image, &st) || !S_ISREG(st.st_mode) || !st.st_size))
        return "missing or empty module image";
    for (int i = first; i < after; i++) {
        if (i == c->main) continue;
        if (c->refusal[i]) {
            if (!lstat(objects[i], &st)) return "object of a refused file";
        } else {
            c->our_symbols[i] = read_symbols(&c->arena, objects[i]);
            if (!c->our_symbols[i].ok) return "missing or invalid object";
        }
    }
    return NULL;
}

/* Compiles module `k` of the case. One that others import also gives its image, which they read. */
static void build_our_module(Case *c, int k) {
    Arena *a = &c->arena;
    Buffer b = {0};
    const bool app = k == c->modules - 1;
    const char *name = c->module[k].name, *folder = app ? c->work : text(a, "%s/%s", c->work, name);
    const int first = c->module[k].first, after = first + c->module[k].count;
    const char *spec = text(a, "%s/batch.tsv", folder), *object[MAX_FILES];
    mkdir(folder, 0755);
    for (int i = first; i < after; i++) {
        object[i] = text(a, "%s/%s.o", c->work, c->stem[i]);
        if (i != c->main) put(&b, text(a, "%s\t%s\n", c->source[i], object[i]));
    }
    size_t n = b.len;
    if (!n) return; /* only the stock main */
    write_file(spec, finish(a, &b), n);
    double start = now();
    const char *head[] = {opt.rapidc, "--batch", spec, "--target", opt.platform, "--minos", c->minos, "--sdk",
                          opt.sdk_version, "--module-name", name, "-swift-version", opt.swift_version};
    Args args = {0};
    for (size_t i = 0; i < sizeof head / sizeof *head; i++) add_arg(a, &args, head[i]);
    if (!c->module[k].untested) add_arg(a, &args, "-enable-testing");
    if (opt.sdk_table) add_arg(a, &args, "--sdk-table"), add_arg(a, &args, opt.sdk_table);
    if (opt.sdk_image) add_arg(a, &args, "--sdk-image"), add_arg(a, &args, opt.sdk_image);
    add_args(a, &args, &c->module[k].args);
    if (opt.debug) add_arg(a, &args, "-g");                  /* ours only: it must not change what the program does */
    char *one_report = text(a, "%s/one.tsv", folder);
    if (!opt.plain) add_arg(a, &args, opt.one ? "--one=only" : "--one=off");
    const bool images = opt.one || (opt.plain && DEFAULT_BASE);
    const bool report = opt.one || (opt.plain && c->options.rejected);
    const char *image = images && !app ? text(a, "%s/%s.image", c->work, name) : NULL;
    if (images) {
        add_arg(a, &args, "-sdk"), add_arg(a, &args, opt.sdk); /* `#if canImport` and C headers are read from there */
        /* The driver is not among our files, so nothing here tells that a single subject is no script. Without a driver
         * the stock compiler has said by now whether a file is one. */
        bool script = c->script;
        for (int i = 0; i < c->files && app && c->main < 0; i++) script |= c->their_symbols[ONONE][i].has_main;
        if (!app || c->main >= 0 || !script) add_arg(a, &args, "-parse-as-library");
        if (opt.one) add_arg(a, &args, text(a, "--one-open=%s", opt.one));
        /* Only this path reads and writes module images. With --one=off even asking for one stops the entire batch. */
        if (image) add_arg(a, &args, "--emit-module-image"), add_arg(a, &args, image);
        for (int i = 0; i < k; i++) {
            if (c->module[i].image) add_arg(a, &args, "--module-image"), add_arg(a, &args, c->module[i].image);
        }
    }
    if (report) add_arg(a, &args, text(a, "--one-report=%s", one_report));
    add_arg(a, &args, NULL);
    Run r = run(a, args.items, NULL, 300, false);
    c->our_time += now() - start;
    const char *failure = batch_results(c, first, after, r, image, object);
    if (!failure && !r.status) c->module[k].image = image;
    if (report) read_one_report(c, k, one_report);
    for (int i = first; i < after; i++) {
        if (i == c->main) continue;
        if (failure) {
            c->state[i] = WRONG;
            c->refusal[i] = NULL;
            Buffer m = {0};
            put_quoted(&m, text(a, "%s (status %d): %.300s", failure, r.status, r.err));
            add_problem(c, &c->errors, c->stem[i], "compiler", finish(a, &m));
        } else if (c->refusal[i]) {
            c->state[i] = REFUSED;
            c->refused++;
        } else {
            c->state[i] = COMPILED;
            c->ours[i] = object[i];
            c->native++;
        }
    }
}

static void build_ours(Case *c) {
    for (int k = 0; k < c->modules; k++) build_our_module(c, k);
}

static char *name_list(Arena *a, const char **names, size_t n, bool json) {
    const char *quote = json ? "\"" : "";
    Buffer b = {0};
    put(&b, json ? "[" : "");
    for (size_t i = 0; i < n; i++) {
        put(&b, !i ? "" : json ? ", " : "; ");
        put(&b, quote);
        put_n(&b, (char[]){NAME_BEGIN}, 1);
        put(&b, names[i]);
        put_n(&b, (char[]){NAME_END}, 1);
        put(&b, quote);
    }
    put(&b, json ? "]" : "");
    return finish(a, &b);
}

static bool used_elsewhere(const Case *c, int subject, const char *name, bool defined) {
    for (int level = 0; level < LEVELS; level++)
        for (int i = 0; i < c->files; i++) {
            const Symbols *s = &c->their_symbols[level][i];
            if (i != subject && contains(defined ? &s->defined : &s->undefined, name)) return true;
        }
    return false;
}

static void check_symbols(Case *c, int s) {
    Arena *a = &c->arena;
    const Symbols *ours = &c->our_symbols[s];
    c->checks++;
    if (!ours->ok) add_problem(c, &c->errors, c->stem[s], "object", "\"no symbol table\""), c->state[s] = WRONG;
    for (int level = 0; level < LEVELS; level++) {
        const Names *theirs = &c->their_symbols[level][s].defined;
        const char **missing = arena_alloc(a, (theirs->count + 1) * sizeof *missing);
        size_t n = 0;
        for (size_t i = 0; i < theirs->count; i++)
            if (!contains(&ours->defined, theirs->names[i]) && used_elsewhere(c, s, theirs->names[i], false))
                missing[n++] = theirs->names[i];
        if (!n) continue;
        add_problem(c, &c->errors, c->stem[s], "missing",
                    text(a, "{\"level\": \"%s\", \"symbols\": %s}", LEVEL_NAME[level], name_list(a, missing, n, true)));
        c->state[s] = WRONG;
    }
    const Names *theirs = &c->their_symbols[ONONE][s].defined;
    const char **list = arena_alloc(a, (theirs->count + ours->undefined.count + 1) * sizeof *list);
    size_t n = 0;
    for (size_t i = 0; i < theirs->count; i++)
        if (!contains(&ours->defined, theirs->names[i]) && !used_elsewhere(c, s, theirs->names[i], false) &&
            regexec(&private_symbol, theirs->names[i], 0, NULL, 0) != 0)
            list[n++] = theirs->names[i];
    if (n) add_problem(c, opt.strict ? &c->errors : &c->notes, c->stem[s], "unmatched",
                       name_list(a, list, n, opt.strict));
    if (n && opt.strict) c->state[s] = WRONG;
    n = 0;
    for (size_t i = 0; i < ours->undefined.count; i++) {
        bool of_case = false;
        for (int k = 0; k < c->modules && !of_case; k++) {
            const char *prefix = text(a, "_$s%zu%s", strlen(c->module[k].name), c->module[k].name);
            of_case = !strncmp(ours->undefined.names[i], prefix, strlen(prefix));
        }
        if (of_case && !used_elsewhere(c, s, ours->undefined.names[i], true)) list[n++] = ours->undefined.names[i];
    }
    if (n) add_problem(c, &c->errors, c->stem[s], "unresolved", name_list(a, list, n, true)), c->state[s] = WRONG;
}

/* Only programs that end well: a run that is disturbed cannot be told from one that is meant to fail. */
static void keep_program(Case *c, const Outcome *o, const char *label) {
    Arena *a = &c->arena;
    if (!o->good || c->expected.status != 0 || !c->feature || !opt.run) return;
    char *name = text(a, "%s.%s", c->feature, strrchr(c->name, '/') + 1);
    char *to = text(a, "%s/%s.%s%s", opt.programs, name, o->mask ? text(a, "%x", o->mask) : "stock", LEVEL_NAME[o->level]);
    if (rename(text(a, "%s/%s", c->work, label), to) != 0 ||
        !write_file(text(a, "%s.want", to), c->expected.out, c->expected.out_len)) die("%s: %s", to, strerror(errno));
}

/* The program made of our objects for the files in `mask` and stock objects for the rest, each one built once. */
static const Outcome *program(Case *c, uint32_t mask, int level) {
    for (Outcome *o = c->outcomes; o; o = o->next)
        if (o->mask == mask && o->level == level) return o;
    const char *objects[MAX_FILES];
    bool has_main = false;
    for (int i = 0; i < c->files; i++) {
        bool mine = mask >> i & 1;
        objects[i] = mine ? c->ours[i] : c->theirs[level][i];
        has_main |= mine ? c->our_symbols[i].has_main : c->their_symbols[level][i].has_main;
    }
    Outcome *o = arena_alloc(&c->arena, sizeof *o);
    const char *label = text(&c->arena, "%x%s", mask, LEVEL_NAME[level]);
    *o = link_and_run(c, label, objects, c->main >= 0 || has_main, true, level);
    o->good = !o->log && same_output(&o->run, &c->expected);
    o->mask = mask;
    o->level = level;
    if (opt.programs) keep_program(c, o, label);
    o->next = c->outcomes;
    return c->outcomes = o;
}

static char *line_at(Arena *a, const char *p, int line) {
    for (; line > 1 && *p; line--) p += strcspn(p, "\n"), p += *p == '\n';
    return *p ? text_n(a, p, strcspn(p, "\n")) : "<end>";
}

static void check_program(Case *c, const char *subject, char *label, uint32_t mask, int level) {
    Arena *a = &c->arena;
    const Outcome *o = program(c, mask, level);
    Buffer b = {0};
    c->checks++;
    if (o->good) return;
    put(&b, "{\"program\": ");
    put_quoted(&b, label);
    if (o->log) {
        put(&b, ", \"log\": ");
        put_quoted(&b, o->log);
    } else {
        int line = 1;
        const char *x = c->expected.out, *y = o->run.out;
        for (const char *p = x, *q = y; *p && *p == *q; p++, q++) line += *p == '\n';
        put(&b, text(a, ", \"status\": %d, \"line\": %d, \"expected\": ", o->run.status, line));
        put_quoted(&b, line_at(a, x, line));
        put(&b, ", \"got\": ");
        put_quoted(&b, line_at(a, y, line));
        if (o->run.status != c->expected.status && *o->run.err) {
            put(&b, ", \"stderr\": ");
            put_quoted(&b, line_at(a, o->run.err, 1));
        }
    }
    put(&b, "}");
    add_problem(c, &c->errors, subject, o->log ? "link" : "output", finish(a, &b));
}

/* A wrong program is blamed on the objects that fail alone. If there are none, it is blamed on all of ours in it. */
static void find_culprits(Case *c) {
    for (const Outcome *o = c->outcomes; o; o = o->next)
        if (!o->good && !(o->mask & (o->mask - 1))) c->state[__builtin_ctz(o->mask)] = WRONG;
    uint32_t wrong = 0;
    for (int i = 0; i < c->files; i++) wrong |= (uint32_t)(c->state[i] == WRONG) << i;
    for (const Outcome *o = c->outcomes; o; o = o->next)
        for (int i = 0; i < c->files && !o->good && !(o->mask & wrong); i++)
            if (o->mask >> i & 1) c->state[i] = WRONG;
}

static void test_case(Case *c) {
    Arena *a = &c->arena;
    if (!load_case(c)) return;
    char *entry = cache_key(c);
    if (!load_reference(c, entry) && !build_reference(c, entry)) return;
    if (opt.corpus && opt.run) check_recorded(c);
    if (c->broken || opt.record) return;
    for (int level = 0; level < LEVELS && !c->options.rejected; level++)
        for (int i = 0; i < c->files; i++) c->their_symbols[level][i] = read_symbols(a, c->theirs[level][i]);
    build_ours(c);
    if (c->options.rejected) {
        /* A failure to build a dependency cannot prove that a client was correctly rejected. */
        const int first = c->module[c->modules - 1].first;
        bool failed = false, missing = false;
        for (int i = 0; i < first; i++) {
            c->no_subject[i] = true;
            failed |= c->state[i] == WRONG;
            missing |= c->state[i] != COMPILED;
        }
        for (int i = first; i < c->files; i++) {
            if (missing) c->error_count[i] = 0;
            judge_rejected(c, i);
            if (!c->no_subject[i] && failed) {
                c->state[i] = WRONG;
                c->refusal[i] = NULL;
            }
        }
        return;
    }
    uint32_t all = 0;
    for (int i = 0; i < c->files; i++) all |= (uint32_t)(c->ours[i] != NULL) << i;
    for (int level = 0; level < LEVELS && opt.programs; level++)
        if (!program(c, 0, level)->good) {
            c->broken = "the stock program does not print the same twice";
            return;
        }
    for (int s = 0; s < c->files; s++) {
        if (c->refusal[s] && opt.require_native) {
            Buffer b = {0};
            put_quoted(&b, c->refusal[s]);
            add_problem(c, &c->errors, c->stem[s], "fallback", finish(a, &b));
        }
        if (!c->ours[s]) continue;
        check_symbols(c, s);
        for (int level = 0; level < LEVELS; level++) {
            uint32_t bit = 1u << s;
            check_program(c, c->stem[s], text(a, "ours %s with swiftc %s", c->stem[s], LEVEL_NAME[level]), bit, level);
            if (all != bit)
                check_program(c, c->stem[s], text(a, "swiftc %s %s with ours", c->stem[s], LEVEL_NAME[level]),
                              all & ~bit, level);
        }
    }
    for (int level = 0; level < LEVELS && c->native > 1; level++)
        check_program(c, "*", text(a, "all ours %s", LEVEL_NAME[level]), all, level);
    find_culprits(c);
}

/* ---- all cases ---- */

static struct { Case *cases; size_t count; atomic_size_t next; } queue;

static void *worker(void *unused) {
    for (size_t i; (i = atomic_fetch_add(&queue.next, 1)) < queue.count;) {
        Case *c = &queue.cases[i];
        c->work = text(&c->arena, "%s/%zu", work_root, i);
        mkdir(c->work, 0755);
        if (!stopping) test_case(c);
        if (c->options.open && !c->broken && !opt.record) c->closed = !c->errors.count;
        if (stopping) c->broken = "stopped";
        if (!opt.keep) remove_tree(c->work);
    }
    return unused;
}

static void add_case(const char *path, const char *name, const char *feature) {
    if (queue.count % 256 == 0) queue.cases = realloc(queue.cases, (queue.count + 256) * sizeof(Case));
    if (!queue.cases) die("out of memory");
    queue.cases[queue.count++] = (Case){.path = path, .name = name, .feature = feature};
}

/* Whether a folder holds a case, and one for this run. */
static bool is_case(const char *path, int *skipped) {
    Arena *a = &forever;
    const CaseOptions o = read_options(a, path);
    if (access(text(a, "%s/main.swift", path), R_OK) != 0 && !o.no_driver && !o.rejected && !o.wrong) return false;
    const bool left_out = !(!strcmp(opt.swift_version, "5") ? o.mode_5 : o.mode_6) ||
                          (o.minos && opt.run && by_version(o.minos, opt.host) > 0);
    *skipped += left_out;
    return !left_out;
}

static int skipped_cases;

static void find_corpus(char **names, int count) {
    Arena *a = &forever;
    size_t features, cases;
    bool *used = arena_alloc(a, (size_t)count + 1);
    char **feature = list_dir(a, opt.corpus, "", &features);
    for (size_t f = 0; f < features; f++) {
        char *folder = text(a, "%s/%s", opt.corpus, feature[f]), **list = list_dir(a, folder, "", &cases);
        for (size_t k = 0; k < cases; k++) {
            char *path = text(a, "%s/%s", folder, list[k]), *name = text(a, "%s/%s", feature[f], list[k]);
            bool wanted = count == 0;
            for (int i = 0; i < count; i++) {
                size_t n = strlen(names[i]);
                while (n && names[i][n - 1] == '/') n--;
                if (!strncmp(name, names[i], n) && (!name[n] || name[n] == '/')) wanted = used[i] = true;
            }
            if (wanted && is_case(path, &skipped_cases)) add_case(path, name, feature[f]);
        }
    }
    for (int i = 0; i < count; i++)
        if (!used[i]) die("no such feature or case: %s", names[i]);
}

/* ---- report ---- */

typedef struct { const char *mangled, *clear; } Clear;
static Clear *clear_names;
static size_t clear_count;

static int by_mangled(const void *a, const void *b) { return strcmp(((const Clear *)a)->mangled, ((const Clear *)b)->mangled); }

/* Demangles the names of all messages with one process. */
static void demangle_all(void) {
    Arena *a = &forever;
    size_t cap = 0;
    for (size_t i = 0; i < queue.count; i++)
        for (int k = 0; k < 2; k++)
            for (Problem *p = (k ? &queue.cases[i].notes : &queue.cases[i].errors)->first; p && (!k || opt.verbose); p = p->next)
                for (const char *s = p->detail; (s = strchr(s, NAME_BEGIN)); s++) {
                    if (clear_count == cap) clear_names = realloc(clear_names, (cap = cap * 2 + 256) * sizeof *clear_names);
                    if (!clear_names) die("out of memory");
                    clear_names[clear_count++] = (Clear){text_n(a, s + 1, strcspn(s + 1, "\2")), NULL};
                }
    if (!clear_count) return;
    qsort(clear_names, clear_count, sizeof *clear_names, by_mangled);
    size_t n = 1;
    for (size_t i = 1; i < clear_count; i++)
        if (strcmp(clear_names[i].mangled, clear_names[n - 1].mangled) != 0) clear_names[n++] = clear_names[i];
    clear_count = n;
    Buffer b = {0};
    for (size_t i = 0; i < clear_count; i++) put(&b, clear_names[i].mangled), put(&b, "\n");
    char *list = text(a, "%s/names", work_root);
    write_file(list, b.data, b.len);
    free(b.data);
    Run r = run(a, (const char *[]){"/bin/sh", "-c", "exec xcrun swift-demangle --compact < \"$0\"", list, NULL}, NULL, 60, false);
    char *line = r.out;
    for (size_t i = 0; r.status == 0 && i < clear_count && *line; i++) {
        size_t len = strcspn(line, "\n");
        clear_names[i].clear = text_n(a, line, len);
        line += len + (line[len] == '\n');
    }
}

static void print_detail(const char *s) {
    for (; *s; s++) {
        if (*s != NAME_BEGIN) {
            putchar(*s);
            continue;
        }
        size_t n = strcspn(++s, "\2");
        Clear key = {text_n(&forever, s, n), NULL};
        const Clear *found = clear_count ? bsearch(&key, clear_names, clear_count, sizeof key, by_mangled) : NULL;
        fputs(key.mangled, stdout);
        if (found && found->clear) printf("  %s", found->clear);
        s += n;
    }
}

typedef struct { int cases, whole, broken, open, state[4]; } Count;

static void count_case(Count *n, const Case *c) {
    int subjects = 0, compiled = 0;
    n->cases++;
    n->broken += c->broken != NULL;
    for (int i = 0; i < c->files && !c->broken; i++) {
        if (i == c->main || c->no_subject[i]) continue;
        subjects++;
        compiled += c->state[i] == COMPILED;
        if (c->options.open && c->state[i] == WRONG) n->open++;
        else n->state[c->state[i]]++;
    }
    n->whole += subjects && subjects == compiled;
}

static void print_row(const char *name, const Count *n) {
    printf("%-28s %6d %6d %9d %8d %6d %7d\n", name, n->cases, n->whole, n->state[COMPILED], n->state[REFUSED],
           n->state[WRONG], n->broken);
}

/* The cases and files that use capability `cap`; with CAPS, the files for which none was noted. */
static void print_capabilities(void) {
    printf("\n%-28s %6s %6s %9s %8s %6s %7s\n", "capability", "cases", "whole", "compiled", "refused", "wrong", "broken");
    for (int cap = 0; cap <= CAPS; cap++) {
        Count row = {0};
        for (size_t i = 0; i < queue.count; i++) {
            const Case *c = &queue.cases[i];
            int used = 0, compiled = 0, subjects = 0;
            for (int k = 0; k < c->files && !c->broken; k++) {
                if (k == c->main || c->no_subject[k]) continue;
                subjects++;
                compiled += c->state[k] == COMPILED;
                if (c->options.open && c->state[k] == WRONG) continue;
                if (cap < CAPS ? !(c->caps[k] >> cap & 1) : c->caps[k] != 0) continue;
                used++;
                row.state[c->state[k]]++;
            }
            row.cases += used > 0;
            row.whole += used && compiled == subjects;
        }
        if (row.cases || cap < CAPS) print_row(cap < CAPS ? CAP_NAME[cap] : "(none noted)", &row);
    }
}

typedef struct { const char *why; int count; } Reason;

static int by_count(const void *a, const void *b) {
    const Reason *x = a, *y = b;
    return x->count != y->count ? y->count - x->count : strcmp(x->why, y->why);
}

static void print_table(const Count *total) {
    size_t subjects = 0, n = 0;
    printf("\n%-28s %6s %6s %9s %8s %6s %7s\n", "feature", "cases", "whole", "compiled", "refused", "wrong", "broken");
    for (size_t i = 0; i < queue.count;) {
        Count row = {0};
        const char *feature = queue.cases[i].feature;
        for (; i < queue.count && !strcmp(queue.cases[i].feature, feature); i++) {
            count_case(&row, &queue.cases[i]);
            subjects += (size_t)queue.cases[i].files;
        }
        print_row(feature, &row);
    }
    print_row("TOTAL", total);
    if (opt.one) print_capabilities();
    const char **all = arena_alloc(&forever, (subjects + 1) * sizeof *all);
    Reason *reasons = arena_alloc(&forever, (subjects + 1) * sizeof *reasons);
    for (size_t i = 0; i < queue.count; i++)
        for (int k = 0; k < queue.cases[i].files; k++)
            if (queue.cases[i].refusal[k]) all[n++] = queue.cases[i].refusal[k];
    if (!n) return;
    qsort(all, n, sizeof *all, by_name);
    size_t kinds = 0;
    for (size_t i = 0; i < n; i++) {
        if (!i || strcmp(all[i], all[i - 1]) != 0) reasons[kinds++].why = all[i];
        reasons[kinds - 1].count++;
    }
    qsort(reasons, kinds, sizeof *reasons, by_count);
    printf("\nmost frequent refusals\n");
    for (size_t i = 0; i < kinds && i < 25; i++) printf("%5d  %s\n", reasons[i].count, reasons[i].why);
}

/* A results file has one line for each subject: case, subject, state, refusal reason. */
static void write_results(void) {
    FILE *f = fopen(opt.results, "we");
    if (!f) die("%s: %s", opt.results, strerror(errno));
    for (size_t i = 0; i < queue.count; i++) {
        const Case *c = &queue.cases[i];
        for (int k = 0; k < c->files; k++)
            if (k != c->main && !c->no_subject[k]) fprintf(f, "%s\t%s\t%s\t%s\n", c->name, c->stem[k], c->broken ? "broken" : STATE_NAME[c->state[k]],
                                      c->refusal[k] ? c->refusal[k] : "");
    }
    if (fclose(f) != 0) die("cannot write %s", opt.results);
}

/* Both lists are in the order of the corpus, so one pass finds each old line. */
static int count_lost(int compiled) {
    int lost = 0, kept = 0;
    size_t at = 0;
    char *line = read_file(&forever, opt.baseline, NULL);
    if (!line) die("cannot read %s", opt.baseline);
    for (char *end; *line; line = end) {
        end = line + strcspn(line, "\n");
        if (*end) *end++ = 0;
        char *subject = strchr(line, '\t'), *state = subject ? strchr(subject + 1, '\t') : NULL;
        if (!state) continue;
        *subject++ = 0;
        *state++ = 0;
        state[strcspn(state, "\t")] = 0;
        if (strcmp(state, "compiled") != 0) continue;
        for (size_t tried = 0; tried < queue.count && strcmp(queue.cases[at].name, line) != 0; tried++) at = (at + 1) % queue.count;
        const Case *c = queue.count && !strcmp(queue.cases[at].name, line) ? &queue.cases[at] : NULL;
        if (!c && opt.some) continue;
        int k = 0;
        while (c && k < c->files && strcmp(c->stem[k], subject) != 0) k++;
        bool there = c && k < c->files;
        if (there && !c->broken && c->state[k] == COMPILED) {
            kept++;
        } else {
            lost++;
            const char *why = c && c->broken ? c->broken : !there ? "it is not in the corpus any more" : c->refusal[k];
            printf("LOST %s/%s: %s\n", line, subject, why ? why : STATE_NAME[c->state[k]]);
        }
    }
    if (compiled > kept && !opt.some) printf("NEW %d compiled files are not in %s yet\n", compiled - kept, opt.baseline);
    return lost;
}

static int report(double seconds) {
    if (!opt.run) puts("The programs are linked but not run, use --simulator UDID to run them.");
    Count total = {0};
    int errors = 0, native = 0, subjects = 0, lost = 0, closed = 0;
    double our_time = 0;
    demangle_all();
    for (size_t i = 0; i < queue.count; i++) {
        const Case *c = &queue.cases[i];
        count_case(&total, c);
        if (c->broken) {
            printf("BROKEN CASE %s: %s\n", c->name, c->broken);
            continue;
        }
        if (!c->options.open) errors += c->errors.count;
        if (c->closed) printf("CLOSED CASE %s: %s is not there any more, take that line out of options\n", c->name, c->options.open);
        closed += c->closed;
        native += c->native;
        subjects += c->files - (c->main >= 0);
        our_time += c->our_time;
        if (opt.quiet || opt.record) continue;
        for (const Problem *p = c->errors.first; p; p = p->next) {
            if (c->options.open) printf("OPEN %s ", c->options.open);
            printf("FAIL %s/%s %s: ", c->name, p->subject, p->kind);
            print_detail(p->detail);
            putchar('\n');
        }
        for (int k = 0; k < c->files && opt.verbose; k++)
            if (c->refusal[k]) printf("FALLBACK %s/%s: %s\n", c->name, c->stem[k], c->refusal[k]);
        for (const Problem *p = c->notes.first; p && opt.verbose; p = p->next) {
            printf("NOTE %s/%s %s: ", c->name, p->subject, p->kind);
            print_detail(p->detail);
            putchar('\n');
        }
        if (!opt.corpus)
            printf("%s: subjects=%d native=%d fallback=%d checks=%d errors=%d\n", c->name, c->files - (c->main >= 0),
                   c->native, c->refused, c->checks, c->errors.count);
    }
    if (opt.results) write_results();
    if (opt.baseline) lost = count_lost(total.state[COMPILED]);
    if (opt.record) {
        printf("RECORDED %d cases, %d broken\n", total.cases - total.broken, total.broken);
    } else if (opt.corpus) {
        print_table(&total);
        printf("\nFEATURES cases=%d whole=%d compiled=%d refused=%d wrong=%d broken=%d lost=%d skipped=%d open=%d closed=%d\n", total.cases,
               total.whole, total.state[COMPILED], total.state[REFUSED], total.state[WRONG], total.broken, lost,
               skipped_cases, total.open, closed);
    } else {
        printf("LINK_DIFF cases=%zu native=%d/%d errors=%d broken_cases=%d\n", queue.count, native, subjects, errors, total.broken);
    }
    if (subjects && !opt.record)
        printf("time: %.1f s, our compiler %.1f ms for each file\n", seconds, 1000 * our_time / subjects);
    return errors || lost ? 1 : total.broken ? 2 : 0;
}

/* `_$sS...` and `_$ss...` belong to the standard library or to C, unless the module extends them. */
static bool is_foreign(Arena *a, const char *name, const char *module) {
    if (!strncmp(name, "___swift", 8)) return true;
    return (!strncmp(name, "_$sS", 4) || !strncmp(name, "_$ss", 4)) &&
           !strstr(name, text(a, "%zu%s", strlen(module), module));
}

static int compare_objects(void) {
    int objects = 0, incomplete = 0, symbols = 0;
    Arena *a = &forever;
    char *line = read_file(a, opt.objects, NULL);
    if (!line) die("cannot read %s", opt.objects);
    for (char *end; *line; line = end) {
        end = line + strcspn(line, "\n");
        if (*end) *end++ = 0;
        char *ours = strchr(line, '\t'), *theirs = ours ? strchr(ours + 1, '\t') : NULL;
        if (!theirs) die("%s: a line needs a name and two objects", opt.objects);
        *ours++ = *theirs++ = 0;
        const Symbols x = read_symbols(a, ours), y = read_symbols(a, theirs);
        if (!x.ok || !y.ok) die("%s: cannot read the objects", line);
        int missing = 0;
        for (size_t i = 0; i < y.defined.count; i++) {
            const char *name = y.defined.names[i];
            if (contains(&x.defined, name) || is_foreign(a, name, line) || regexec(&private_symbol, name, 0, NULL, 0) == 0)
                continue;
            missing++;
            if (!opt.quiet) printf("MISSING %s: %s\n", line, name);
        }
        objects++;
        incomplete += missing > 0;
        symbols += missing;
    }
    printf("OBJECTS compared=%d incomplete=%d missing_symbols=%d\n", objects, incomplete, symbols);
    return incomplete != 0;
}

static const char *absolute(const char *path) {
    char *full = realpath(path, NULL);
    if (!full) die("%s: %s", path, strerror(errno));
    return full;
}

/* Identifies the compiler and its table. Results are worthless if somebody builds them again during the run. */
static struct stat stamp(const char *path) {
    struct stat st = {0};
    if (path) stat(path, &st);
    return st;
}

static bool replaced(const char *path, const struct stat *old) {
    struct stat st = stamp(path);
    return st.st_ino != old->st_ino || st.st_size != old->st_size || st.st_mtimespec.tv_sec != old->st_mtimespec.tv_sec ||
           st.st_mtimespec.tv_nsec != old->st_mtimespec.tv_nsec;
}

int main(int argc, char **argv) {
    struct { const char *name; const char **value; int *number; bool *flag; } options[] = {
        {"--rapidc", &opt.rapidc, 0, 0}, {"--sdk-table", &opt.sdk_table, 0, 0}, {"--swiftc", &opt.swiftc, 0, 0},
        {"--swift-version", &opt.swift_version, 0, 0}, {"--minos", &opt.minos, 0, 0},
        {"--sdk-version", &opt.sdk_version, 0, 0}, {"--corpus", &opt.corpus, 0, 0}, {"--cache", &opt.cache, 0, 0},
        {"--results", &opt.results, 0, 0}, {"--baseline", &opt.baseline, 0, 0}, {"--timeout", 0, &opt.timeout, 0},
        {"--jobs", 0, &opt.jobs, 0}, {"--platform", &opt.platform, 0, 0}, {"--simulator", &opt.simulator, 0, 0},
        {"--objects", &opt.objects, 0, 0}, {"--one", &opt.one, 0, 0}, {"--plain", 0, 0, &opt.plain},
        {"--sdk-image", &opt.sdk_image, 0, 0}, {"--link-args", &opt.link_args, 0, 0}, {"--linker", &opt.linker, 0, 0},
        {"--programs", &opt.programs, 0, 0},
        {"--strict", 0, 0, &opt.strict}, {"--require-native", 0, 0, &opt.require_native},
        {"--verbose", 0, 0, &opt.verbose}, {"--keep", 0, 0, &opt.keep}, {"--record", 0, 0, &opt.record},
        {"--quiet", 0, 0, &opt.quiet}, {"--debug", 0, 0, &opt.debug},
    };
    enum { OPTIONS = sizeof options / sizeof *options };
    int names = 0;
    for (int i = 1; i < argc; i++) {
        int k = 0;
        if (argv[i][0] != '-') {
            argv[names++] = argv[i];
            continue;
        }
        while (k < OPTIONS && strcmp(argv[i], options[k].name) != 0) k++;
        if (k == OPTIONS) die("unknown option %s, see the top of tests/link_diff.c", argv[i]);
        if (options[k].flag) *options[k].flag = true;
        else if (++i >= argc) die("%s needs a value", options[k].name);
        else if (options[k].value) *options[k].value = argv[i];
        else *options[k].number = atoi(argv[i]);
    }
    if (regcomp(&private_symbol, PRIVATE, REG_EXTENDED | REG_NOSUB) != 0) die("bad pattern");
    if (opt.plain && opt.one) die("--plain and --one cannot be used together");
    if (opt.objects) return compare_objects();
    if (!opt.rapidc && !opt.record) die("--rapidc is required");
    if (!names && !opt.corpus) die("no cases");
    if (strcmp(opt.swift_version, "5") != 0 && strcmp(opt.swift_version, "6") != 0) die("--swift-version is 5 or 6");
    if (opt.jobs < 1 || opt.timeout < 1) die("--jobs and --timeout must be positive");
    opt.ios = !strcmp(opt.platform, "ios-simulator");
    if (!opt.ios && strcmp(opt.platform, "macos") != 0) die("--platform is macos or ios-simulator");
    if (opt.simulator && !opt.ios) die("--simulator needs --platform ios-simulator");
    opt.run = !opt.ios || opt.simulator;
    opt.some = names > 0;
    if (opt.record && !opt.run) die("--record needs --simulator");
    if (!opt.minos) opt.minos = opt.ios ? "18.0" : "15.0";
    if (opt.rapidc) opt.rapidc = absolute(opt.rapidc);
    if (opt.sdk_table) opt.sdk_table = absolute(opt.sdk_table);
    if (opt.sdk_image) opt.sdk_image = absolute(opt.sdk_image);
    if (!opt.cache) opt.cache = text(&forever, "%s/.cache/link_diff", getenv("HOME") ? getenv("HOME") : "/tmp");
    for (char *p = strchr(opt.cache + 1, '/'); p; p = strchr(p + 1, '/')) mkdir(text_n(&forever, opt.cache, (size_t)(p - opt.cache)), 0755);
    mkdir(opt.cache, 0755);
    opt.cache = absolute(opt.cache);
    if (opt.programs) {
        if (!opt.corpus) die("--programs needs --corpus");
        mkdir(opt.programs, 0755);
        opt.programs = absolute(opt.programs);
    }
    if (!mkdtemp(work_root)) die("%s: %s", work_root, strerror(errno));
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    double start = now();
    if (!opt.ios) opt.host = first_line(run(&forever, (const char *[]){"sw_vers", "-productVersion", NULL}, NULL, 60, false));
    else opt.host = opt.sdk_version; /* the simulator that is there runs what this SDK builds */
    if (opt.corpus) {
        find_corpus(argv, names);
    } else {
        for (int i = 0; i < names; i++) {
            size_t n = strlen(argv[i]);
            while (n > 1 && argv[i][n - 1] == '/') argv[i][--n] = 0;
            const char *base = strrchr(argv[i], '/');
            add_case(argv[i], base ? base + 1 : argv[i], NULL);
        }
    }
    find_tools();
    const struct stat compiler = stamp(opt.rapidc), table = stamp(opt.sdk_table), image = stamp(opt.sdk_image);
    pthread_t threads[64];
    int count = opt.jobs > 64 ? 64 : opt.jobs;
    if ((size_t)count > queue.count) count = (int)queue.count;
    for (int i = 0; i < count; i++)
        if (pthread_create(&threads[i], NULL, worker, NULL) != 0) die("cannot start a thread");
    for (int i = 0; i < count; i++) pthread_join(threads[i], NULL);
    double seconds = now() - start;
    bool changed = replaced(opt.rapidc, &compiler) || replaced(opt.sdk_table, &table) || replaced(opt.sdk_image, &image);
    int status = 3;
    if (changed) fputs("link_diff: the compiler or its table changed during the run, no results\n", stderr);
    else status = report(seconds);
    for (size_t i = 0; i < queue.count; i++) arena_free(&queue.cases[i].arena);
    if (opt.keep) fprintf(stderr, "kept %s\n", work_root);
    else remove_tree(work_root);
    return status;
}
