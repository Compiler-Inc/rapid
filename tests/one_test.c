/*
 * one_test.c: the runner for the tests of one/.
 *
 *     one_test tt <file.tt>            read, verify, print; the printed text is read and printed again and has to be equal
 *     one_test ir <file.ir>            the same for IR
 *     one_test tt-to-ir <file.tt>      lower and print; --raw: before the initialization pass
 *     one_test abi <file.ir>           the call record of each function
 *     one_test ir-to-obj <file> -o <object> [--run [more input for the linker]]      also from a .tt
 *     one_test obj <object>            the checks of gate.h that need nothing but the object
 *     one_test same <file.swift>...    each file compiled together with the others, in both orders, and alone in a new
 *                                      process: the objects have to be equal
 *     one_test unit [package]...       runs tests/one/<package>/test_*.c, which `make one_test` has built
 *     one_test stubs                   the functions that nobody has written yet
 *
 * Options: -m <module name>, --image <SDK image>, --prelude <file>. Results go to stdout, reasons to stderr. Exit status:
 * 0 done, 1 refused or failed, 2 wrong use.
 * ONE_LINK and ONE_RUN replace the commands that link and that start a program.
 */
#include "open_stubs.h"

#include "gate.h"
#include "lw.h"
#include "pipe.h"
#include "tt.h"

#include <errno.h>
#include <glob.h>
#include <libgen.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

typedef struct Args {
    const char *self;                  /* argv[0] */
    const char *module_name, *image, *prelude, *output;
    bool raw, run;
    char **inputs;
    int input_count;
    char **link;                       /* what follows --run */
    int link_count;
} Args;

static int wrong_use(const char *what) {
    fprintf(stderr, "one_test: %s; the commands are at the top of tests/one_test.c\n", what);
    return 2;
}

/* ---- Files ---- */

/* The bytes and a NUL behind them. NULL after a message. */
static char *read_whole(Arena *arena, const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "one_test: %s: %s\n", path, strerror(errno));
        return NULL;
    }
    ONE_VEC(char) bytes = {0};
    int c;
    while ((c = getc(f)) != EOF) *ONE_PUSH(arena, &bytes) = (char)c;
    *size = bytes.count;
    *ONE_PUSH(arena, &bytes) = '\0';
    bool ok = !ferror(f);
    fclose(f);
    if (!ok) fprintf(stderr, "one_test: %s cannot be read\n", path);
    return ok ? bytes.items : NULL;
}

/* The readers of text stop at the first NUL: what stands behind it would pass unseen. */
static const char *read_text(Arena *arena, const char *path) {
    size_t size = 0;
    const char *text = read_whole(arena, path, &size);
    if (!text || strlen(text) == size) return text;
    fprintf(stderr, "one_test: %s: byte %zu is NUL\n", path, strlen(text));
    return NULL;
}

static const char *place_of(const OneRefusal *r) {
    const char *slash = r->place ? strrchr(r->place, '/') : NULL;
    return slash ? slash + 1 : r->place ? r->place : "?";
}

static void print_refusals(const OneCx *cx, const char *path) {
    for (uint32_t i = 0; i < cx->refusals.count; i++) {
        const OneRefusal *r = &cx->refusals.items[i];
        fprintf(stderr, "%s:%u:%u: %s, %s, %s: %s [%s]%s%s\n", path, r->loc.line, r->loc.col, one_stage_name(r->stage),
                one_why_name(r->why), one_cap_name(r->cap), r->text ? r->text : "", place_of(r),
                r->symbol ? " in " : "", r->symbol ? r->symbol : "");
    }
}

/* ---- One text fixture ---- */

typedef struct Job {
    const Args *args;
    const char *path;
    OneCx *cx;
    const char *text;
} Job;

static const char *prelude_path(const Args *args) {
    if (args->prelude) return args->prelude;
    return access("tests/one/prelude.swift", R_OK) ? NULL : "tests/one/prelude.swift";
}

static bool add_library(Job *job) {
    OneCx *cx = job->cx;
    if (job->args->image) return dcl_open_images(cx);
    const char *path = prelude_path(job->args), *why = NULL;
    if (!path) return true;            /* a fixture may do without a library */
    size_t size = 0;
    const char *text = read_whole(cx->module->arena, path, &size);
    if (!text) return false;
    if (dcl_add_prelude(cx, text, size, &why)) return true;
    fprintf(stderr, "%s: %s\n", path, why ? why : "cannot be read");
    return false;
}

static bool cannot_read(const Job *job, const char *why) {
    fprintf(stderr, "%s: %s\n", job->path, why ? why : "cannot be read");
    return false;
}

typedef bool (*ReadPrint)(Job *job, const char *text, OneText *out);

static bool print_tree(Job *job, const char *text, OneText *out) {
    const char *why = NULL;
    TtFile *file = tt_parse(job->cx, text, &why);
    if (!file) return cannot_read(job, why);
    bool ok = tt_verify_file(job->cx, file);
    tt_print_file(job->cx, out, file);
    return ok;
}

static bool print_ir(Job *job, const char *text, OneText *out) {
    const char *why = NULL;
    IrModule *m = ir_parse(job->cx, text, &why);
    if (!m) return cannot_read(job, why);
    bool ok = ir_verify(m);
    ir_print(out, m);
    return ok;
}

/* A context of its own, still without the library. */
static void open_job(Job *job, const Args *args) {
    job->args = args;
    job->cx = one_test_cx(args->module_name);
    ((OneOptions *)(uintptr_t)job->cx->options)->sdk_image_path = args->image;
}

/* The last character of the comment or string that begins at `at`, or `at` itself. NULL: it has no end. */
static const char *skip_quoted(const char *at) {
    if (at[0] == '/' && at[1] == '/') return strchr(at, '\n');
    if (at[0] == '/' && at[1] == '*') {
        const char *end = strstr(at + 2, "*/");
        return end ? end + 1 : NULL;
    }
    if (*at != '"') return at;
    for (at++; *at && *at != '"'; at++)
        if (at[0] == '\\' && at[1]) at++;
    return *at ? at : NULL;
}

/* Behind the `}` that closes the first `{`. NULL: it is not closed. */
static const char *end_of_braces(const char *at) {
    uint32_t open = 0;
    for (; *at; at++) {
        if (!(at = skip_quoted(at))) return NULL;
        if (*at == '{') open++;
        else if (*at == '}' && open && !--open) return at + 1;
    }
    return NULL;
}

static const char *decls_in(const char *text) {
    if (!strncmp(text, "decls {", 7)) return text;
    const char *at = strstr(text, "\ndecls {");
    return at ? at + 1 : NULL;
}

/* `printed`, and in front of it the declarations of `source` if the printer left them out. */
static const char *with_decls(Arena *arena, const char *printed, const char *source) {
    const char *from = decls_in(source), *end = from ? end_of_braces(from) : NULL;
    if (!end || decls_in(printed)) return printed;
    return one_printf(arena, "%.*s\n%s", (int)(end - from), from, printed);
}

static void show_difference(const char *path, const char *a, const char *b) {
    uint32_t line = 1;
    const char *start_a = a, *start_b = b;
    for (; *a && *a == *b; a++, b++)
        if (*a == '\n') {
            line++;
            start_a = a + 1;
            start_b = b + 1;
        }
    fprintf(stderr, "%s: printed again, line %u is another one:\n  %.*s\n  %.*s\n", path, line,
            (int)strcspn(start_a, "\n"), start_a, (int)strcspn(start_b, "\n"), start_b);
}

/* What is printed can be read by somebody who knows nothing else, and then prints the same. */
static bool same_again(const Job *job, ReadPrint form, const OneText *first) {
    Job again = {.path = job->path};
    open_job(&again, job->args);
    bool ok = add_library(&again);
    OneText second = {.arena = again.cx->arena};
    one_text(&second, "%s", "");
    ok = ok && form(&again, with_decls(again.cx->arena, first->items, job->text), &second);
    if (!ok) {
        print_refusals(again.cx, job->path);
        fprintf(stderr, "%s: the printed text does not pass\n", job->path);
    } else if (strcmp(first->items, second.items)) {
        show_difference(job->path, first->items, second.items);
        ok = false;
    }
    one_test_cx_free(again.cx);
    return ok;
}

static bool print_twice(Job *job, ReadPrint form) {
    OneText first = {.arena = job->cx->arena};
    one_text(&first, "%s", "");        /* nothing but declarations: nothing is printed */
    bool ok = form(job, job->text, &first);
    fputs(first.items, stdout);
    return ok && same_again(job, form, &first);
}

static bool do_tt(Job *job) { return print_twice(job, print_tree); }
static bool do_ir(Job *job) { return print_twice(job, print_ir); }

static bool finish_funcs(IrModule *m) {
    bool ok = true;
    for (uint32_t i = 0; i < m->funcs.count; i++) {
        IrFunc *f = m->funcs.items[i];
        if (f->blocks.count && f->stage == IR_RAW) ok &= ir_init_pass(m, f);
    }
    return ok && ir_verify(m);
}

static bool do_lower(Job *job) {
    OneCx *cx = job->cx;
    const char *why = NULL;
    TtFile *file = tt_parse(cx, job->text, &why);
    if (!file) return cannot_read(job, why);
    if (!tt_verify_file(cx, file)) return false;
    IrModule *m = ir_module_new(cx);
    if (!m) return false;
    bool ok = lw_file(m, file);
    ok &= rq_run_ir(m);
    if (ok) ok = ir_verify(m);
    if (ok && !job->args->raw) ok = finish_funcs(m);
    OneText out = {.arena = cx->arena};
    ir_print(&out, m);
    if (out.items) fputs(out.items, stdout);
    return ok;
}

static bool do_abi(Job *job) {
    OneCx *cx = job->cx;
    const char *why = NULL;
    IrModule *m = ir_parse(cx, job->text, &why);
    if (!m) return cannot_read(job, why);
    OneText out = {.arena = cx->arena};
    bool ok = true;
    for (uint32_t i = 0; i < m->funcs.count; i++) {
        const AbiCall *call = abi_call(cx, m->funcs.items[i]->sig);
        one_text(&out, "%s\n", m->funcs.items[i]->symbol);
        if (call) abi_print(&out, call);
        else ok = false;
    }
    if (out.items) fputs(out.items, stdout);
    return ok;
}

static bool do_obj(Job *job) {
    size_t size = 0;
    const char *bytes = read_whole(job->cx->arena, job->path, &size);
    return bytes && gate_check_object(job->cx, NULL, (const uint8_t *)bytes, size);
}

/* Each input gets a context of its own. */
static int each_input(const Args *args, bool (*work)(Job *), bool is_text) {
    if (!args->input_count) return wrong_use("no input");
    bool ok = true;
    for (int i = 0; i < args->input_count; i++) {
        Job job = {.path = args->inputs[i]};
        open_job(&job, args);
        bool done = !is_text || (add_library(&job) && (job.text = read_text(job.cx->arena, job.path)));
        done = done && work(&job) && !job.cx->refusals.count;
        fflush(stdout);
        print_refusals(job.cx, job.path);
        if (!done && !job.cx->refusals.count) fprintf(stderr, "%s: failed\n", job.path);
        ok &= done;
        one_test_cx_free(job.cx);
    }
    return ok ? 0 : 1;
}

/* ---- Programs ---- */

/* The exit status; 127 if it did not start, 128 and more for a signal. */
static int run_program(char *const *argv) {
    pid_t pid;
    fflush(NULL);
    if (posix_spawnp(&pid, argv[0], NULL, NULL, argv, environ)) return 127;
    int status = 0;
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR) return 127;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

/* `command` may be several words; the arguments behind it are passed on as they are. */
static int run_command(const char *command, char *const *more, int count) {
    char **argv = calloc((size_t)count + 5u, sizeof(char *));
    if (!argv) return 127;
    size_t length = strlen(command) + 16u;
    char *script = malloc(length);
    if (!script) {
        free(argv);
        return 127;
    }
    snprintf(script, length, "exec %s \"$@\"", command);
    argv[0] = (char *)(uintptr_t)"/bin/sh";
    argv[1] = (char *)(uintptr_t)"-c";
    argv[2] = script;
    argv[3] = (char *)(uintptr_t)"sh";
    for (int i = 0; i < count; i++) argv[4 + i] = more[i];
    int status = run_program(argv);
    free(script);
    free(argv);
    return status;
}

static const char *env_or(const char *name, const char *otherwise) {
    const char *value = getenv(name);
    return value && *value ? value : otherwise;
}

static int link_and_run(const Args *args, Arena *arena) {
    char *program = one_printf(arena, "%s.out", args->output);
    char **argv = ONE_NEW_N(arena, char *, (size_t)args->link_count + 3u);
    int n = 0;
    argv[n++] = (char *)(uintptr_t)args->output;
    for (int i = 0; i < args->link_count; i++) argv[n++] = args->link[i];
    argv[n++] = (char *)(uintptr_t)"-o";
    argv[n++] = program;
    const char *link = "xcrun --sdk iphonesimulator swiftc -target arm64-apple-ios26.0-simulator";
    int status = run_command(env_or("ONE_LINK", link), argv, n);
    if (status) {
        fprintf(stderr, "one_test: linking failed with %d\n", status);
        return 1;
    }
    char *full = realpath(program, NULL);
    status = full ? run_command(env_or("ONE_RUN", "xcrun simctl spawn booted"), &full, 1) : 127;
    free(full);
    if (status) fprintf(stderr, "one_test: the program ended with %d\n", status);
    return status ? 1 : 0;
}

/* ---- Objects ---- */

static OneOptions options_of(const Args *args, const OneCx *cx) {
    static const char *const all[] = {"all"};
    OneOptions o = *cx->options;
    o.sdk_image_path = args->image;
    o.open_caps = all;
    o.open_cap_count = 1;
    return o;
}

static int do_object(const Args *args) {
    if (args->input_count != 1 || !args->output) return wrong_use("ir-to-obj wants one file and -o <object>");
    const char *path = args->inputs[0], *dot = strrchr(path, '.');
    OneCx *cx = one_test_cx(args->module_name);
    OneOptions options = options_of(args, cx);
    const char *text = read_text(cx->arena, path);
    char why[4096] = "";
    int status = 1;
    if (text && pipe_from_text(&options, dot && !strcmp(dot, ".tt") ? "tt" : "ir", text, args->output, why,
                               sizeof(why)) == PIPE_WRITTEN)
        status = args->run ? link_and_run(args, cx->arena) : 0;
    else if (text) fprintf(stderr, "%s: %s\n", path, why[0] ? why : "refused without a reason");
    one_test_cx_free(cx);
    return status;
}

/* ---- The same bytes, whatever else the process has compiled ---- */

static bool emit(OneModule *m, uint32_t file, const char *out) {
    char why[4096] = "";
    if (pipe_emit_file(m, file, out, why, sizeof(why)) == PIPE_WRITTEN) return true;
    fprintf(stderr, "%s: %s\n", m->files[file].path, why[0] ? why : "refused without a reason");
    return false;
}

static bool equal_files(Arena *arena, const char *a, const char *b) {
    size_t x = 0, y = 0;
    const char *p = read_whole(arena, a, &x), *q = read_whole(arena, b, &y);
    return p && q && x == y && !memcmp(p, q, x);
}

/* Emits file `only`, or all of them in the order given by `backwards`, to <folder>/<tag>.<number>.o. */
static bool emit_round(const Args *args, OneCx *cx, const char *folder, const char *tag, int only, bool backwards) {
    OneOptions options = options_of(args, cx);
    OneInput *inputs = ONE_NEW_N(cx->arena, OneInput, (size_t)args->input_count);
    for (int i = 0; i < args->input_count; i++) {
        inputs[i].path = args->inputs[i];
        inputs[i].text = read_whole(cx->arena, args->inputs[i], &inputs[i].length);
        if (!inputs[i].text) return false;
    }
    const char *why = NULL;
    OneModule *m = pipe_open(&options, inputs, (uint32_t)args->input_count, &why);
    if (!m) {
        fprintf(stderr, "one_test: %s\n", why ? why : "the module cannot be opened");
        return false;
    }
    bool ok = true;
    for (int i = 0; i < args->input_count; i++) {
        int file = backwards ? args->input_count - 1 - i : i;
        if (only < 0 || only == file)
            ok &= emit(m, (uint32_t)file, one_printf(cx->arena, "%s/%s.%d.o", folder, tag, file));
    }
    pipe_close(m);
    return ok;
}

/* A process of its own, so that nothing left over from another file can hide. */
static bool emit_alone(const Args *args, OneCx *cx, const char *folder, int file) {
    fflush(NULL);
    pid_t pid = fork();
    if (pid == 0) {
        bool ok = emit_round(args, cx, folder, "alone", file, false);
        fflush(NULL);
        _exit(ok ? 0 : 1);
    }
    int status = 1;
    return pid > 0 && waitpid(pid, &status, 0) == pid && status == 0;
}

static bool compare_rounds(const Args *args, OneCx *cx, const char *folder) {
    for (int i = 0; i < args->input_count; i++)
        if (!emit_alone(args, cx, folder, i)) return false;
    if (!emit_round(args, cx, folder, "forth", -1, false) || !emit_round(args, cx, folder, "back", -1, true)) return false;
    bool ok = true;
    for (int i = 0; i < args->input_count; i++) {
        const char *alone = one_printf(cx->arena, "%s/alone.%d.o", folder, i);
        bool same = equal_files(cx->arena, alone, one_printf(cx->arena, "%s/forth.%d.o", folder, i)) &&
                    equal_files(cx->arena, alone, one_printf(cx->arena, "%s/back.%d.o", folder, i));
        printf("%s %s\n", same ? "same " : "OTHER", args->inputs[i]);
        ok &= same;
    }
    return ok;
}

static void remove_rounds(const Args *args, OneCx *cx, const char *folder) {
    static const char *const tags[] = {"alone", "forth", "back"};
    for (int i = 0; i < args->input_count; i++)
        for (size_t t = 0; t < sizeof(tags) / sizeof(tags[0]); t++)
            unlink(one_printf(cx->arena, "%s/%s.%d.o", folder, tags[t], i));
    rmdir(folder);
}

static int do_same(const Args *args) {
    if (args->input_count < 2) return wrong_use("same wants two files or more");
    OneCx *cx = one_test_cx(args->module_name);
    char *folder = one_printf(cx->arena, "%s/one_same.XXXXXX", env_or("TMPDIR", "/tmp"));
    bool ok = mkdtemp(folder) != NULL;
    if (ok) {
        ok = compare_rounds(args, cx, folder);
        remove_rounds(args, cx, folder);
    }
    one_test_cx_free(cx);
    return ok ? 0 : 1;
}

/* ---- Unit tests ---- */

/* Programs of a package run side by side. What each one prints goes to a file of its own and is shown in order. */
enum { UNIT_JOBS = 4 };

typedef struct UnitRun {
    const char *path;
    FILE *output;
    pid_t pid;
    int status;
} UnitRun;

static void start_unit(UnitRun *run) {
    run->status = 127;
    run->output = tmpfile();
    fflush(NULL);
    posix_spawn_file_actions_t actions;
    if (!run->output || posix_spawn_file_actions_init(&actions)) return;
    posix_spawn_file_actions_adddup2(&actions, fileno(run->output), STDOUT_FILENO);
    posix_spawn_file_actions_adddup2(&actions, fileno(run->output), STDERR_FILENO);
    char *const argv[] = {strdup(run->path), NULL};
    if (!argv[0] || posix_spawn(&run->pid, run->path, &actions, NULL, argv, environ)) run->pid = 0;
    free(argv[0]);
    posix_spawn_file_actions_destroy(&actions);
}

static void finish_unit(UnitRun *runs, size_t count) {
    int status = 0;
    pid_t pid;
    while ((pid = wait(&status)) < 0)
        if (errno != EINTR) return;
    for (size_t i = 0; i < count; i++) {
        if (runs[i].pid != pid) continue;
        runs[i].status = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
        runs[i].pid = 0;
    }
}

static size_t units_running(const UnitRun *runs, size_t count) {
    size_t running = 0;
    for (size_t i = 0; i < count; i++) running += runs[i].pid != 0;
    return running;
}

static void show_unit(UnitRun *run) {
    char text[4096];
    if (run->output) {
        rewind(run->output);
        for (size_t got; (got = fread(text, 1, sizeof text, run->output)) > 0;) fwrite(text, 1, got, stdout);
        fclose(run->output);
    }
    if (run->status) printf("FAIL %s ended with %d\n", run->path, run->status);
}

static int run_package(const char *folder, const char *package) {
    Arena arena;
    arena_init(&arena, 0);
    const char *pattern = one_printf(&arena, "%s/tests/one/%s/test_*", folder, package);
    glob_t found = {0};
    int failed = 0;
    size_t count = 0;
    if (!glob(pattern, 0, NULL, &found)) {
        UnitRun *runs = ONE_NEW_N(&arena, UnitRun, found.gl_pathc);
        for (size_t i = 0; i < found.gl_pathc; i++) {
            char *path = found.gl_pathv[i];
            if (strchr(strrchr(path, '/'), '.')) continue;             /* objects and what lies beside them */
            while (units_running(runs, count) >= UNIT_JOBS) finish_unit(runs, count);
            runs[count].path = path;
            start_unit(&runs[count++]);
        }
        while (units_running(runs, count)) finish_unit(runs, count);
        for (size_t i = 0; i < count; i++) {
            failed += runs[i].status != 0;
            show_unit(&runs[i]);
        }
    }
    globfree(&found);
    arena_free(&arena);
    printf("%s: %zu programs, %d failed\n", package, count, failed);
    return failed || !count;
}

static int do_unit(const Args *args) {
    char *self = strdup(args->self);
    if (!self) return 1;
    const char *folder = dirname(self);
    int failed = 0;
    for (int i = 0; i < args->input_count; i++) failed |= run_package(folder, args->inputs[i]);
    if (!args->input_count) failed = run_package(folder, "*");
    free(self);
    return failed;
}

static int do_stubs(void) {
    size_t count = 0, open = 0;
    const OneStub *list = stub_list(&count);
    for (size_t i = 0; i < count; i++) {
        if (!stub_is_open(list[i].func)) continue;
        open++;
        puts(list[i].name);
    }
    printf("open: %zu of %zu functions\n", open, count);
    return 0;
}

/* ---- */

static const char *value_of(char **argv, int argc, int *i) { return *i + 1 < argc ? argv[++*i] : NULL; }

static bool read_args(Args *args, int argc, char **argv) {
    args->inputs = argv + 2;
    for (int i = 2; i < argc; i++) {
        const char **value = NULL;
        if (!strcmp(argv[i], "-m")) value = &args->module_name;
        else if (!strcmp(argv[i], "-o")) value = &args->output;
        else if (!strcmp(argv[i], "--image")) value = &args->image;
        else if (!strcmp(argv[i], "--prelude")) value = &args->prelude;
        if (value) {
            if (!(*value = value_of(argv, argc, &i))) return false;
        } else if (!strcmp(argv[i], "--raw")) {
            args->raw = true;
        } else if (!strcmp(argv[i], "--run")) {
            args->run = true;
            args->link = argv + i + 1;
            args->link_count = argc - i - 1;
            return true;
        } else if (argv[i][0] == '-') {
            return false;
        } else {
            args->inputs[args->input_count++] = argv[i];
        }
    }
    return true;
}

int main(int argc, char **argv) {
    Args args = {.self = argv[0], .module_name = "M"};
    if (argc < 2) return wrong_use("no command");
    if (!read_args(&args, argc, argv)) return wrong_use("an option is not known or has no value");
    const char *command = argv[1];
    if (!strcmp(command, "tt")) return each_input(&args, do_tt, true);
    if (!strcmp(command, "ir")) return each_input(&args, do_ir, true);
    if (!strcmp(command, "tt-to-ir")) return each_input(&args, do_lower, true);
    if (!strcmp(command, "abi")) return each_input(&args, do_abi, true);
    if (!strcmp(command, "obj")) return each_input(&args, do_obj, false);
    if (!strcmp(command, "ir-to-obj")) return do_object(&args);
    if (!strcmp(command, "same")) return do_same(&args);
    if (!strcmp(command, "unit")) return do_unit(&args);
    if (!strcmp(command, "stubs")) return do_stubs();
    return wrong_use("no such command");
}
