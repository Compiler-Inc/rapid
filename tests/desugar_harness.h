#ifndef DESUGAR_HARNESS_H
#define DESUGAR_HARNESS_H

/* Tests a desugaring pass by meaning: the program before and after the pass must both compile with the reference
 * compiler, print the same and exit alike.
 *
 *     static const DsCase k_cases[] = {
 *         { .name = "optional", .src = "...print(x)\n", .has = { "buildOptional" }, .hasnt = { "if " } },
 *         { .name = "unknown builder", .src = "...", .refuse = "not known" },
 *     };
 *     int main(int argc, char **argv) { return ds_run_cases("builder", k_cases, DS_COUNT(k_cases), pass, argc, argv); }
 *
 * Arguments select cases by a part of their name; `-v` prints the desugared text of each. Every case runs in a process
 * of its own, several at a time, so a crash or an endless loop fails that case only. What the reference compiler made of
 * a program is kept in ./ds_cache, by the program's text and flags; DS_NO_CACHE=1 ignores that. */

#include "desugar.h"
#include "parser.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define DS_COUNT(a) ((uint32_t)(sizeof(a) / sizeof((a)[0])))
#define DS_MAX_MARKS 12

typedef bool (*DsPass)(DsCtx *c, SourceFile *sf);

/* Fields that are left out mean what most cases need. */
typedef struct DsCase {
    const char *name;
    const char *src;                    /* a complete program that prints; with `@main` it is built as a library */
    const char *refuse;                 /* a part of the reason, if the pass must refuse something */
    const char *has[DS_MAX_MARKS];      /* the desugared text must contain these ... */
    const char *hasnt[DS_MAX_MARKS];    /* ... and none of these */
    int mode;                           /* language mode: 6 if left out, 5, or 56 for both, one after the other */
    bool opt;                           /* compare a build with -O as well */
    bool untouched;                     /* the pass must not rewrite anything */
    bool run_refused;                   /* compile and compare also though something is refused */
    bool skip_original;                 /* a refused program that does not compile by itself */
    const char *flags[4];               /* more arguments for the reference compiler */
    const char *exit_with;              /* "crash": both must be killed by a signal. Default: exit code 0 */
    /* More checks of the desugared tree. False, with *why set, fails the case. */
    bool (*check)(DsCtx *c, SourceFile *sf, const char *text, const char **why);
} DsCase;

/* ---- Files and processes ---- */

typedef struct DsText {
    char *ptr;
    size_t len;
} DsText;

static DsText ds_read_all(const char *path) {
    DsText t = { NULL, 0 };
    FILE *f = fopen(path, "rb");
    size_t cap = 4096;
    t.ptr = (char *)malloc(cap + 1);
    if (!t.ptr) abort();
    for (size_t n; f && (n = fread(t.ptr + t.len, 1, cap - t.len, f)) > 0;) {
        t.len += n;
        if (t.len < cap) continue;
        cap *= 2;
        t.ptr = (char *)realloc(t.ptr, cap + 1);
        if (!t.ptr) abort();
    }
    if (f) fclose(f);
    t.ptr[t.len] = '\0';
    return t;
}

static bool ds_write_all(const char *path, const char *text, size_t len) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    bool ok = fwrite(text, 1, len, f) == len;
    return fclose(f) == 0 && ok;
}

/* Runs a program with its output in files, at most `seconds` long. Returns the wait status, or -1. */
static int ds_run_program(const char *const *argv, const char *out, const char *err, unsigned seconds) {
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        setpgid(0, 0); /* so that helpers it starts can be ended with it */
        int in = open("/dev/null", O_RDONLY);
        int o = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0600), e = open(err, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (in < 0 || o < 0 || e < 0) _exit(126);
        dup2(in, 0);
        dup2(o, 1);
        dup2(e, 2);
        alarm(seconds);
        union { const char *const *from; char *const *to; } args = { argv };
        execvp(argv[0], args.to);
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    kill(-pid, SIGKILL);
    return status;
}

/* ---- What the reference compiler makes of a program ---- */

typedef struct DsBuild {
    const char *text;
    int mode;
    bool optimize;
    const char *const *flags;
} DsBuild;

typedef struct DsOutcome {
    bool built;
    int status;         /* of the program: exit code, or 1000 + signal */
    DsText output;      /* of the program, or the errors of the compiler */
} DsOutcome;

static uint64_t ds_hash(uint64_t h, const char *s) {
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 1099511628211u;
    return (h ^ 0xFFu) * 1099511628211u;
}

static bool ds_cached(const char *path, DsOutcome *o) {
    if (getenv("DS_NO_CACHE") || access(path, R_OK) != 0) return false;
    DsText t = ds_read_all(path);
    int used = 0;
    if (sscanf(t.ptr, "%d\n%n", &o->status, &used) != 1 || used == 0) return false;
    o->built = true;
    o->output.len = t.len - (size_t)used;
    memmove(t.ptr, t.ptr + used, o->output.len + 1);
    o->output.ptr = t.ptr;
    return true;
}

static void ds_store(const char *path, const char *dir, const DsOutcome *o) {
    char tmp[1200];
    snprintf(tmp, sizeof(tmp), "%s/outcome", dir);
    FILE *f = fopen(tmp, "wb");
    if (!f) return;
    fprintf(f, "%d\n", o->status);
    fwrite(o->output.ptr, 1, o->output.len, f);
    if (fclose(f) == 0) {
        mkdir("ds_cache", 0700);
        (void)rename(tmp, path);
    }
}

/* Builds `b` in `dir` and runs it. With `only_check` it is type checked and not run. */
static DsOutcome ds_build_and_run(const char *dir, const DsBuild *b, bool only_check) {
    DsOutcome o = { false, 0, { NULL, 0 } };
    char main_path[1100], exe[1100], out[1100], err[1100], cache[64], mode[8];
    bool is_library = strstr(b->text, "@main") != NULL; /* `@MainActor` does not contain it */
    uint64_t key = ds_hash(14695981039346656037u, b->text);
    snprintf(mode, sizeof(mode), "%d", b->mode);
    key = ds_hash(ds_hash(key, mode), b->optimize ? "-O" : "-Onone");
    key = ds_hash(key, only_check ? "check" : "run");
    for (int i = 0; i < 4 && b->flags && b->flags[i]; i++) key = ds_hash(key, b->flags[i]);
    snprintf(cache, sizeof(cache), "ds_cache/%016llx", (unsigned long long)key);
    if (ds_cached(cache, &o)) return o;

    snprintf(main_path, sizeof(main_path), "%s/%s.swift", dir, is_library ? "program" : "main");
    snprintf(exe, sizeof(exe), "%s/program", dir);
    snprintf(out, sizeof(out), "%s/out", dir);
    snprintf(err, sizeof(err), "%s/err", dir);
    ds_write_all(main_path, b->text, strlen(b->text));
    const char *argv[24];
    int n = 0;
    argv[n++] = "swiftc";
    argv[n++] = "-swift-version";
    argv[n++] = mode;
    argv[n++] = "-suppress-warnings";
    argv[n++] = "-module-name";
    argv[n++] = "Program";
    argv[n++] = b->optimize ? "-O" : "-Onone";
    if (is_library) argv[n++] = "-parse-as-library";
    for (int i = 0; i < 4 && b->flags && b->flags[i]; i++) argv[n++] = b->flags[i];
    if (only_check) argv[n++] = "-typecheck";
    argv[n++] = main_path;
    if (!only_check) {
        argv[n++] = "-o";
        argv[n++] = exe;
    }
    argv[n] = NULL;
    int status = ds_run_program(argv, out, err, 90);
    if (status != 0) {
        o.output = ds_read_all(err);
        o.status = WIFSIGNALED(status) ? 1000 + WTERMSIG(status) : WEXITSTATUS(status);
        return o;
    }
    o.built = true;
    if (!only_check) {
        const char *run[] = { exe, NULL };
        status = ds_run_program(run, out, err, 10);
        o.status = WIFSIGNALED(status) ? 1000 + WTERMSIG(status) : WEXITSTATUS(status);
    }
    o.output = ds_read_all(out);
    if (o.status != 1000 + SIGALRM) ds_store(cache, dir, &o);
    return o;
}

/* ---- One case, in its own process; what it prints is the report ---- */

static void ds_print_lines(const char *text, int max_lines) {
    int line = 1;
    while (*text && line <= max_lines) {
        const char *end = strchr(text, '\n');
        int len = end ? (int)(end - text) : (int)strlen(text);
        printf("    %3d| %.*s\n", line++, len, text);
        text += len + (end ? 1 : 0);
    }
    if (*text) printf("       | ...\n");
}

static bool ds_fail(const char *what, const char *detail, int max_lines) {
    printf("  %s\n", what);
    if (detail && *detail) ds_print_lines(detail, max_lines);
    return false;
}

static const char *ds_line_after(const char *s) {
    const char *end = strchr(s, '\n');
    return end ? end + 1 : s + strlen(s);
}

/* The first line where two outputs differ, with the rest of both, cut short. */
static void ds_print_difference(const char *want, const char *got) {
    int line = 1;
    while (*want && *got) {
        const char *w = ds_line_after(want), *g = ds_line_after(got);
        if (w - want != g - got || memcmp(want, got, (size_t)(w - want)) != 0) break;
        want = w;
        got = g;
        line++;
    }
    printf("  outputs differ from line %d on; the original prints\n", line);
    ds_print_lines(*want ? want : "(nothing more)", 6);
    printf("  and the desugared program\n");
    ds_print_lines(*got ? got : "(nothing more)", 6);
}

static bool ds_same_meaning(const DsCase *t, const char *dir, const char *text, int mode, bool optimize) {
    DsBuild a = { t->src, mode, optimize, t->flags }, b = { text, mode, optimize, t->flags };
    DsOutcome x = ds_build_and_run(dir, &a, false);
    if (!x.built) return ds_fail("the original does not compile:", x.output.ptr, 16);
    bool crashed = x.status > 1000 && x.status != 1000 + SIGALRM;
    bool as_expected = t->exit_with ? strcmp(t->exit_with, "crash") == 0 && crashed : x.status == 0;
    if (!as_expected) {
        printf("  the original ends with status %d (1000 + a signal)\n", x.status);
        return ds_fail("it prints", x.output.ptr, 12);
    }
    if (!t->exit_with && x.output.len == 0) return ds_fail("the original prints nothing, so this proves nothing", "", 0);
    DsOutcome y = ds_build_and_run(dir, &b, false);
    if (!y.built) return ds_fail("the desugared program does not compile:", y.output.ptr, 24);
    bool same = x.output.len == y.output.len && memcmp(x.output.ptr, y.output.ptr, x.output.len) == 0;
    if (!same) ds_print_difference(x.output.ptr, y.output.ptr);
    if (x.status != y.status) printf("  the original ends with status %d, the desugared program with %d\n", x.status, y.status);
    if (optimize && !(same && x.status == y.status)) printf("  (built with -O)\n");
    return same && x.status == y.status;
}

static bool ds_check_refusals(const DsCase *t, const DsCtx *c, bool returned) {
    bool found = false;
    for (uint32_t i = 0; i < c->refusal_count; i++) {
        found |= t->refuse && strstr(c->refusals[i].why, t->refuse) != NULL;
    }
    bool ok = t->refuse ? found : c->refusal_count == 0;
    if (returned != (c->refusal_count == 0)) {
        ok = ds_fail("the pass returned true after a refusal, or false without one", "", 0);
    }
    if (ok) return true;
    if (t->refuse) printf("  expected to be refused: %s\n", t->refuse);
    for (uint32_t i = 0; i < c->refusal_count; i++) {
        const DsRefusal *r = &c->refusals[i];
        printf("  refused at line %u:%u by %s: %s\n", r->loc.line, r->loc.col, r->pass ? r->pass : "?", r->why);
    }
    if (c->refusal_count == 0) printf("  nothing was refused\n");
    return false;
}

static bool ds_check_marks(const DsCase *t, const char *text) {
    bool ok = true;
    for (int i = 0; i < DS_MAX_MARKS && t->has[i]; i++) {
        if (strstr(text, t->has[i])) continue;
        printf("  the desugared text lacks: %s\n", t->has[i]);
        ok = false;
    }
    for (int i = 0; i < DS_MAX_MARKS && t->hasnt[i]; i++) {
        if (!strstr(text, t->hasnt[i])) continue;
        printf("  the desugared text still has: %s\n", t->hasnt[i]);
        ok = false;
    }
    return ok;
}

static SourceFile *ds_parse_or_report(Arena *a, const char *src, const char *what) {
    ParseResult pr;
    SourceFile *sf = parse_source_file(a, src, (uint32_t)strlen(src), &pr);
    if (sf && pr.ok) return sf;
    printf("  %s does not parse: line %u:%u: %s\n", what, pr.first_error.loc.line, pr.first_error.loc.col,
           pr.first_error.msg ? pr.first_error.msg : "?");
    return NULL;
}

/* The same pass over its own result must find nothing to do. */
static bool ds_check_idempotent(const DsCase *t, DsPass pass, Arena *a, const DsCtx *first, SourceFile *sf,
                                const char *text) {
    DsCtx again;
    ds_init(&again, a, first->facts);
    again.swift_major = first->swift_major;
    again.next_id = first->next_id;
    pass(&again, sf);
    const char *why = NULL;
    const char *second = ds_print_file(a, sf, NULL, &why);
    if (!second) return ds_fail("after a second run the tree cannot be printed:", why, 4);
    if (strcmp(text, second) != 0) {
        ds_print_difference(text, second);
        return ds_fail("the second run of the pass changed something", "", 0);
    }
    if (again.rewrites != 0) return ds_fail("the second run of the pass counted rewrites", "", 0);
    if (!t->refuse && again.refusal_count > 0) return ds_fail("the second run refused:", again.refusals[0].why, 4);
    return true;
}

static bool ds_run_case(const DsCase *t, DsPass pass, const char *dir, int mode, bool verbose) {
    Arena arena;
    arena_init(&arena, 1 << 20);
    SourceFile *sf = ds_parse_or_report(&arena, t->src, "the program");
    if (!sf) return false;
    DsCtx c;
    ds_init(&c, &arena, ds_facts_from_files(&arena, &sf, 1));
    c.swift_major = mode;
    bool returned = pass(&c, sf);
    bool ok = ds_check_refusals(t, &c, returned);
    const char *why = NULL;
    const char *text = ds_print_file(&arena, sf, NULL, &why);
    if (!text) return ds_fail("the desugared tree cannot be printed:", why ? why : "no reason given", 4);
    if (t->untouched && c.rewrites != 0) ok = ds_fail("something was rewritten", "", 0);
    ok &= ds_check_marks(t, text);
    if (t->check && !t->check(&c, sf, text, &why)) ok = ds_fail("the check of this case failed:", why, 8);
    ok &= ds_check_idempotent(t, pass, &arena, &c, sf, text);
    if (c.refusal_count > 0 && !t->run_refused) {
        if (!t->skip_original) {
            DsBuild a = { t->src, mode, false, t->flags };
            DsOutcome x = ds_build_and_run(dir, &a, true);
            if (!x.built) ok = ds_fail("the original does not compile:", x.output.ptr, 16);
        }
    } else {
        ok &= ds_parse_or_report(&arena, text, "the desugared text") != NULL;
        ok &= ds_same_meaning(t, dir, text, mode, false);
        if (ok && t->opt) ok = ds_same_meaning(t, dir, text, mode, true);
    }
    if (!ok || verbose) {
        printf("  desugared text:\n");
        ds_print_lines(text, 160);
    }
    arena_free(&arena);
    return ok;
}

/* ---- All cases ---- */

typedef struct DsJob {
    const DsCase *test;
    int mode;
    pid_t pid;
    bool done, ok;
    char dir[64];
} DsJob;

#define DS_PARALLEL 5

static void ds_start_job(DsJob *j, DsPass pass, bool verbose) {
    snprintf(j->dir, sizeof(j->dir), "/tmp/ds_case.XXXXXX");
    if (!mkdtemp(j->dir)) abort();
    fflush(NULL);
    j->pid = fork();
    if (j->pid < 0) abort();
    if (j->pid > 0) return;
    char report[96];
    snprintf(report, sizeof(report), "%s/report", j->dir);
    int fd = open(report, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND, 0600);
    if (fd < 0) _exit(3);
    dup2(fd, 1);
    dup2(fd, 2); /* reports of the sanitizers too */
    alarm(110);
    bool ok = ds_run_case(j->test, pass, j->dir, j->mode, verbose);
    fflush(NULL);
    _exit(ok ? 0 : 1);
}

static void ds_finish_job(DsJob *j, int status) {
    j->done = true;
    j->ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    char path[96];
    snprintf(path, sizeof(path), "%s/report", j->dir);
    DsText report = ds_read_all(path);
    if (!j->ok) printf("FAIL %s (mode %d)\n", j->test->name, j->mode);
    else if (report.len > 0) printf("ok   %s (mode %d)\n", j->test->name, j->mode);
    if (WIFSIGNALED(status)) printf("  killed by signal %d\n", WTERMSIG(status));
    fwrite(report.ptr, 1, report.len, stdout);
    fflush(stdout);
    free(report.ptr);
    const char *rm[] = { "rm", "-rf", j->dir, NULL };
    (void)ds_run_program(rm, "/dev/null", "/dev/null", 20);
}

static bool ds_selected(const DsCase *t, int argc, char **argv) {
    bool any = false;
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] == '-') continue;
        any = true;
        if (strstr(t->name, argv[i])) return true;
    }
    return !any;
}

/* The exit code for main: 0 if every selected case passed. Not every test has cases of this kind. */
__attribute__((unused)) static int ds_run_cases(const char *name, const DsCase *cases, uint32_t count, DsPass pass, int argc, char **argv) {
    DsJob *jobs = (DsJob *)calloc((size_t)count * 2 + 1, sizeof(DsJob));
    if (!jobs) abort();
    bool verbose = false;
    for (int i = 1; i < argc; i++) verbose |= strcmp(argv[i], "-v") == 0;
    uint32_t job_count = 0, selected = 0, failed = 0, started = 0, running = 0, finished = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (!ds_selected(&cases[i], argc, argv)) continue;
        selected++;
        int mode = cases[i].mode ? cases[i].mode : 6;
        jobs[job_count++] = (DsJob){ .test = &cases[i], .mode = mode == 56 ? 5 : mode };
        if (mode == 56) jobs[job_count++] = (DsJob){ .test = &cases[i], .mode = 6 };
    }
    while (finished < job_count) {
        while (started < job_count && running < DS_PARALLEL) {
            ds_start_job(&jobs[started++], pass, verbose);
            running++;
        }
        int status = 0;
        pid_t pid = waitpid(-1, &status, 0);
        if (pid < 0 && errno != EINTR) break;
        for (uint32_t i = 0; pid > 0 && i < started; i++) {
            if (jobs[i].pid != pid || jobs[i].done) continue;
            ds_finish_job(&jobs[i], status);
            running--;
            finished++;
        }
    }
    for (uint32_t i = 0; i < job_count; i++) failed += !jobs[i].ok;
    printf("SUMMARY %s: %u cases, %u runs, %u passed, %u failed\n", name, selected, job_count, job_count - failed,
           failed);
    free(jobs);
    return failed == 0 && selected > 0 ? 0 : 1;
}

#endif /* DESUGAR_HARNESS_H */
