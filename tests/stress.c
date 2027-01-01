/* Runs the programs that link_diff made many times under a scheduler that makes trouble (tests/stress/chaos.c), and looks
 * for wrong output, crashes, hangs and leaks.
 *
 * build: clang -std=c11 -O2 -Wall -Wextra -Werror tests/stress.c -o stress
 *        clang -std=c11 -O2 -Wall -Wextra -Werror -dynamiclib tests/stress/chaos.c -o chaos.dylib
 *              -isysroot SDK -L SDK/usr/lib/swift -lswift_Concurrency
 * usage: link_diff ... --corpus tests/features --programs DIR [FEATURE | FEATURE/CASE]...
 *        stress --chaos chaos.dylib [options] DIR        or tests/stress/run.sh, which does all of it
 *
 * DIR holds programs and beside each one PROGRAM.want, what it has to print. The name of a program is
 * <feature>.<case>.<which objects of it are ours, as hexadecimal digits, or `stock`>-<level of the stock objects>.
 *   --seeds N      runs of each program, each with another seed (100)
 *   --first N      the first seed (1)
 *   --leaks N      of these seeds, how many are repeated under leaks(1) (2)
 *   --jobs N       programs at once (6)
 *   --timeout N    seconds that a run may take while it is busy (60). One that does nothing at all for 5 s is a hang.
 *   --planted DIR  programs with a planted fault. Their feature is the kind of the fault: wrong, hang or leak. The planted
 *                  fault has to be found in each of them, or nothing that this run says counts.
 *
 * A fault of a program of ours counts as ours only if the stock program of the same case passes the same seeds; a case
 * whose stock program fails is reported as a bad case. One line for each program that failed, one for each case, a sum at
 * the end. The exit status is 0 if nothing failed, 1 if one of ours did, 2 for a bad case or a planted fault not found.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <libproc.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

static struct { const char *chaos, *planted; int seeds, first, leaks, jobs, timeout; } opt =
    {.seeds = 100, .first = 1, .leaks = 2, .jobs = 6, .timeout = 60};

typedef enum { FINE, WRONG, HANG, LEAK, SLOW, UNDISTURBED, KINDS } Kind;
static const char *const KIND_NAME[KINDS] = {"fine", "wrong", "hang", "leak", "slow", "undisturbed"};

typedef struct {
    char *path, *name;             /* name: <feature>.<case>.<objects>-<level> */
    size_t case_len;               /* of `name`, without the objects */
    bool stock, planted;
    Kind plant;                    /* the fault that has to be found */
    char *want;
    size_t want_len;
    int runs, count[KINDS], found_at;
    long came;
    double slowest;
    char first[KINDS][400];        /* how the first fault of each kind looked */
} Program;

static struct { Program *items; size_t count, cap; } programs;
static atomic_size_t next_program;
static char work[] = "/tmp/stress.XXXXXX";

static void die(const char *format, ...) {
    va_list ap;
    va_start(ap, format);
    fputs("stress: ", stderr);
    vfprintf(stderr, format, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(3);
}

static char *join(const char *format, ...) {
    va_list ap;
    char *s;
    va_start(ap, format);
    if (vasprintf(&s, format, ap) < 0) die("out of memory");
    va_end(ap);
    return s;
}

static char *read_file(const char *path, size_t *size) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (fd < 0) return NULL;
    if (fstat(fd, &st) != 0) return close(fd), NULL;
    char *p = malloc((size_t)st.st_size + 1);
    if (!p) die("out of memory");
    size_t n = 0;
    for (ssize_t got; n < (size_t)st.st_size && (got = read(fd, p + n, (size_t)st.st_size - n)) > 0;) n += (size_t)got;
    close(fd);
    p[n] = 0;
    if (size) *size = n;
    return p;
}

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

/* ---- one run ---- */

typedef struct { int status; bool hung, slow; double seconds; char *out, *err; size_t out_len; } Run;

static void free_run(Run *r) { free(r->out), free(r->err); }

/* The time in which a thread of the program ran or waited for a processor. It stands still only if nothing can run. */
static uint64_t busy_time(pid_t pid) {
    struct rusage_info_v4 u;
    return proc_pid_rusage(pid, RUSAGE_INFO_V4, (rusage_info_t *)&u) == 0 ? u.ri_runnable_time + u.ri_user_time + u.ri_system_time : 0;
}

/* Runs `argv` with `extra` in the environment. `watch`: end it when it does nothing for 5 s, and call that a hang. */
static Run run(char *const *argv, char *const *extra, const char *scratch, bool watch) {
    Run r = {.status = -1};
    char *out = join("%s.out", scratch), *err = join("%s.err", scratch);
    size_t have = 0, more = 0;
    while (environ[have]) have++;
    while (extra[more]) more++;
    char **env = calloc(have + more + 1, sizeof *env);
    if (!env) die("out of memory");
    memcpy(env, extra, more * sizeof *env);
    memcpy(env + more, environ, have * sizeof *env);
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attr;
    posix_spawn_file_actions_init(&actions);
    posix_spawnattr_init(&attr);
    posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&actions, 1, out, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_addopen(&actions, 2, err, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_CLOEXEC_DEFAULT);
    posix_spawnattr_setpgroup(&attr, 0);
    pid_t pid;
    int error = posix_spawn(&pid, argv[0], &actions, &attr, argv, env);
    if (error) die("%s: %s", argv[0], strerror(error));
    double start = now(), idle_since = start;
    uint64_t busy = 0, tick = 0;
    mach_timebase_info_data_t base;
    mach_timebase_info(&base);
    const uint64_t some = 5000000ull * base.denom / base.numer;                      /* 5 ms: helpers of the system wake up */
    int status = 0;
    for (useconds_t nap = 500;; nap = nap < 20000 ? nap * 2 : nap) {
        pid_t w = waitpid(pid, &status, WNOHANG);
        if (w == pid) break;
        if (w < 0 && errno != EINTR) die("waitpid: %s", strerror(errno));
        double t = now();
        if (watch && ++tick % 8 == 0) {
            uint64_t b = busy_time(pid);
            if (b > busy + some) busy = b, idle_since = t;
            r.hung = t - idle_since > 5;
        }
        r.slow = !r.hung && t - start > opt.timeout;
        if (r.hung || r.slow) {
            kill(-pid, SIGKILL);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            break;
        }
        usleep(nap);
    }
    r.seconds = now() - start;
    r.status = WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status);
    r.out = read_file(out, &r.out_len);
    r.err = read_file(err, NULL);
    if (!r.out || !r.err) die("cannot read the output in %s", scratch);
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attr);
    unlink(out), unlink(err);
    free(env), free(out), free(err);
    return r;
}

/* ---- one program ---- */

static void note(Program *p, Kind kind, int seed, const char *text) {
    if (!p->count[kind]++) {
        char *to = p->first[kind];
        int n = snprintf(to, sizeof p->first[kind], "seed %d: ", seed);
        for (; *text && n < (int)sizeof p->first[kind] - 1; text++) to[n++] = *text == '\n' ? '|' : *text;
        to[n] = 0;
    }
    if (p->planted && kind == p->plant && !p->found_at) p->found_at = seed;
}

/* What is left of the errors of a program without the line of the scheduler. How many jobs it saw, or -1. */
static long take_report(char *err) {
    char *last = NULL;
    for (char *at = err; (at = strstr(at, "\nchaos: came ")); at++) last = at;
    if (!last) return -1;
    long n = strtol(last + 13, NULL, 10);
    *last = 0;
    return n;
}

static void run_seed(Program *p, int seed, const char *scratch) {
    char *extra[] = {join("DYLD_INSERT_LIBRARIES=%s", opt.chaos), join("CHAOS=%d", seed), "MallocScribble=1", "MallocPreScribble=1", NULL};
    Run r = run((char *[]){p->path, NULL}, extra, scratch, true);
    long came = take_report(r.err);
    p->runs++;
    if (r.seconds > p->slowest) p->slowest = r.seconds;
    if (r.hung || r.slow) {
        char *text = join("printed %zu of %zu bytes in %.0f s", r.out_len, p->want_len, r.seconds);
        note(p, r.hung ? HANG : SLOW, seed, text);
        free(text);
    } else if (r.status != 0 || r.out_len != p->want_len || memcmp(r.out, p->want, r.out_len) != 0) {
        char *text = join("status %d, printed %.150s %.150s", r.status, r.out, r.err);
        note(p, WRONG, seed, text);
        free(text);
    } else if (came < 0) {
        note(p, UNDISTURBED, seed, "the scheduler was not there");
    } else {
        p->came += came;
        p->count[FINE]++;
    }
    free_run(&r);
    free(extra[0]), free(extra[1]);
}

/* leaks(1) may not load the library, so it cannot start the program: the library asks it when the program ends. */
static void look_for_leaks(Program *p, int seed, const char *scratch) {
    char *file = join("%s.leaks", scratch);
    char *extra[] = {join("DYLD_INSERT_LIBRARIES=%s", opt.chaos), join("CHAOS=%d", seed), join("CHAOS_LEAKS=%s", file), "MallocStackLogging=lite", NULL};
    unlink(file);
    Run r = run((char *[]){p->path, NULL}, extra, scratch, false);
    char *said = read_file(file, NULL);
    const char *at = said ? strstr(said, " leaks for ") : NULL;
    if (said && !at) at = strstr(said, " leak for ");
    if (!at) {
        char *text = join("leaks(1) gave no answer, status %d: %.200s %.100s", r.status, said ? said : "", r.err);
        note(p, SLOW, seed, text);
        free(text);
    } else {
        while (at > said && at[-1] != '\n') at--;
        const char *count = strstr(at, ": ");
        if (!count || strtol(count + 2, NULL, 10) != 0) note(p, LEAK, seed, at);
    }
    free_run(&r);
    unlink(file);
    free(extra[0]), free(extra[1]), free(extra[2]), free(file), free(said);
}

static void *worker(void *number) {
    char *scratch = join("%s/%d", work, *(int *)number);
    for (size_t i; (i = atomic_fetch_add(&next_program, 1)) < programs.count;) {
        Program *p = &programs.items[i];
        for (int k = 0; k < opt.seeds && !p->found_at; k++) run_seed(p, opt.first + k, scratch);
        for (int k = 0; k < opt.leaks && !p->found_at; k++) look_for_leaks(p, opt.first + k, scratch);
    }
    free(scratch);
    return NULL;
}

/* ---- all programs ---- */

static int by_program(const void *a, const void *b) {
    const Program *x = a, *y = b;
    if (x->planted != y->planted) return x->planted - y->planted;
    return strcmp(x->name, y->name);
}

static void add_programs(const char *dir, bool planted) {
    DIR *d = opendir(dir);
    if (!d) die("%s: %s", dir, strerror(errno));
    for (struct dirent *e; (e = readdir(d));) {
        size_t n = strlen(e->d_name);
        if (n < 6 || strcmp(e->d_name + n - 5, ".want") != 0) continue;
        Program p = {.name = strndup(e->d_name, n - 5), .planted = planted};
        p.path = join("%s/%s", dir, p.name);
        char *want = join("%s/%s", dir, e->d_name), *objects = strrchr(p.name, '.');
        p.want = read_file(want, &p.want_len);
        free(want);
        if (!p.want || !objects || access(p.path, X_OK) != 0) die("%s is not complete", p.path);
        p.case_len = (size_t)(objects - p.name);
        p.stock = !strncmp(objects, ".stock-", 7);
        if (planted) {
            for (p.plant = WRONG; p.plant <= LEAK; p.plant++)
                if (!strncmp(p.name, KIND_NAME[p.plant], strcspn(p.name, "."))) break;
            if (p.plant > LEAK) die("%s: the kind of a planted fault is wrong, hang or leak", p.name);
        }
        if (programs.count == programs.cap) {
            programs.cap = programs.cap ? programs.cap * 2 : 256;
            programs.items = realloc(programs.items, programs.cap * sizeof *programs.items);
            if (!programs.items) die("out of memory");
        }
        programs.items[programs.count++] = p;
    }
    closedir(d);
}

static int faults(const Program *p) { return p->count[WRONG] + p->count[HANG] + p->count[LEAK]; }

static int report(double seconds) {
    long runs = 0, came = 0, sums[KINDS] = {0};
    int cases = 0, bad_cases = 0, ours_failed = 0, ours = 0, unsure = 0, missed = 0, planted = 0;
    double slowest = 0;
    for (size_t i = 0; i < programs.count;) {
        const Program *first = &programs.items[i];
        long case_runs = 0, case_came = 0;
        int bad = 0, stock_bad = 0, count = 0;
        size_t end = i;
        for (; end < programs.count; end++) {
            const Program *p = &programs.items[end];
            if (p->planted != first->planted || p->case_len != first->case_len || strncmp(p->name, first->name, p->case_len)) break;
            if (p->planted) {
                planted++;
                missed += !p->found_at;
                if (p->found_at) printf("PLANTED %s: found, %s\n", p->name, p->first[p->plant]);
                else printf("MISSED %s: %d runs and the planted fault was not found\n", p->name, p->runs);
                continue;
            }
            count++;
            case_runs += p->runs;
            case_came += p->came;
            if (p->slowest > slowest) slowest = p->slowest;
            unsure += p->count[SLOW] + p->count[UNDISTURBED];
            if (p->stock) stock_bad += faults(p);
            else ours++, bad += faults(p);
            for (int k = WRONG; k < KINDS; k++) {
                sums[k] += p->stock ? 0 : p->count[k];
                if (p->count[k]) printf("%s %s: %d of %d, %s\n", p->stock ? "STOCK" : "FAIL", p->name, p->count[k], p->runs, p->first[k]);
            }
        }
        if (!first->planted) {
            cases++;
            bad_cases += stock_bad > 0;
            ours_failed += bad && !stock_bad;
            printf("%-44.*s programs %2d runs %6ld jobs %9ld  %s\n", (int)first->case_len, first->name, count, case_runs, case_came,
                   stock_bad ? "BAD CASE, stock fails too" : bad ? "FAILED" : "fine");
            runs += case_runs;
            came += case_came;
        }
        i = end;
    }
    printf("\nSTRESS cases=%d ours=%d runs=%ld jobs=%ld failed_cases=%d wrong=%ld hangs=%ld leaks=%ld unsure=%d bad_cases=%d "
           "planted=%d missed=%d\n", cases, ours, runs, came, ours_failed, sums[WRONG], sums[HANG], sums[LEAK], unsure, bad_cases,
           planted, missed);
    printf("time: %.0f s, slowest run %.1f s, seeds %d to %d\n", seconds, slowest, opt.first, opt.first + opt.seeds - 1);
    if (!ours) puts("no program of ours was there: this run says nothing about our compiler");
    return missed || bad_cases || unsure || !ours ? 2 : ours_failed ? 1 : 0;
}

int main(int argc, char **argv) {
    struct { const char *name; const char **text; int *number; } options[] = {
        {"--chaos", &opt.chaos, 0}, {"--planted", &opt.planted, 0}, {"--seeds", 0, &opt.seeds}, {"--first", 0, &opt.first},
        {"--leaks", 0, &opt.leaks}, {"--jobs", 0, &opt.jobs}, {"--timeout", 0, &opt.timeout}};
    const char *dir = NULL;
    for (int i = 1; i < argc; i++) {
        size_t k = 0, n = sizeof options / sizeof *options;
        if (argv[i][0] != '-') {
            if (dir) die("one directory of programs");
            dir = argv[i];
            continue;
        }
        while (k < n && strcmp(argv[i], options[k].name) != 0) k++;
        if (k == n || ++i >= argc) die("bad option %s, see the top of tests/stress.c", argv[i - (k != n)]);
        if (options[k].text) *options[k].text = argv[i];
        else *options[k].number = atoi(argv[i]);
    }
    if (!dir || !opt.chaos) die("--chaos and a directory of programs are required");
    if (opt.seeds < 1 || opt.leaks < 0 || opt.first < 0 || opt.timeout < 1 || opt.jobs < 1 || opt.jobs > 64) die("a number is out of range");
    opt.chaos = realpath(opt.chaos, NULL);
    if (!opt.chaos) die("no such library");
    if (!mkdtemp(work)) die("%s: %s", work, strerror(errno));
    add_programs(dir, false);
    if (opt.planted) add_programs(opt.planted, true);
    if (!programs.count) die("no programs in %s", dir);
    qsort(programs.items, programs.count, sizeof *programs.items, by_program);
    double start = now();
    pthread_t threads[64];
    int number[64];
    for (int i = 0; i < opt.jobs; i++) {
        number[i] = i;
        if (pthread_create(&threads[i], NULL, worker, &number[i]) != 0) die("cannot start a thread");
    }
    for (int i = 0; i < opt.jobs; i++) pthread_join(threads[i], NULL);
    rmdir(work);
    return report(now() - start);
}
