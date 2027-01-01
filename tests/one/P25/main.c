/*
 * Key paths from the typed tree to a program.
 *
 *     test_all                       all steps, tests/one/P25/<step>/
 *     test_all <step>...             these steps
 *     test_all --show <step>         the IR of the step
 *     test_all --object <step> <o>   our object of the step alone
 *     test_all --verify <step>       checks its tree first, as the pipeline does
 *     test_all --descriptors         the property descriptors of descriptors/types.swift against those of stock
 *     test_all --broken <step> <n>   n damaged copies of its tree: each gives an object or a reason, never a crash
 *     test_all --large <n> <parts>   times n functions, each with a key path of that many parts
 *
 * A step is a module of three files: types.swift, ours.swift and main.swift. ours.tt is the typed tree of ours.swift; its
 * object, made by us, is linked with the stock objects of the other two. The program must print what the all-stock
 * program prints. main.swift compares our key paths with those that the stock compiler makes of the same source.
 */
#include "descriptors.h"
#include "em.h"
#include "lw.h"
#include "keypath.h"
#include "rq.h"
#include "sym.h"

#include <glob.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define FOLDER "tests/one/P25"
#define SWIFTC "xcrun swiftc -target arm64-apple-macosx26.0"

extern char **environ;

/* The object of a step is that of ours.swift: the records of the types are in the stock object of types.swift. */
bool lw_records_of_file(OneCx *cx, const TtFile *file) {
    return cx && file;
}
bool lw_records_of_types(OneCx *cx, const TtFile *file) {
    return cx && file;
}

/* ---- Files and programs ---- */

static bool add_file(Arena *arena, OneText *out, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        perror(path);
        return false;
    }
    for (int c; (c = getc(f)) != EOF;) *ONE_PUSH(arena, out) = (char)c;
    fclose(f);
    return true;
}

static void add_text(Arena *arena, OneText *out, const char *text) {
    while (*text) *ONE_PUSH(arena, out) = *text++;
}

static bool shell(const char *command) {
    char *argv[] = {(char *)(uintptr_t)"/bin/sh", (char *)(uintptr_t)"-c", (char *)(uintptr_t)command, NULL};
    pid_t pid;
    int status = 0;
    fflush(NULL);
    if (posix_spawn(&pid, argv[0], NULL, NULL, argv, environ) || waitpid(pid, &status, 0) < 0) return false;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

/* ---- What to compile ---- */

typedef struct {
    const char *step;
    uint32_t damage;            /* 0: the tree as it is; else the number of a damaged copy */
    uint32_t large, parts;      /* without a step: a generated module */
    bool verify;                /* the tree has to keep the promises of tt.h */
    bool no_tree;               /* declarations alone */
} Input;

static uint32_t next_random(uint32_t *seed) { return (*seed = *seed * 1664525u + 1013904223u) >> 7; }

static bool in_word(char c) { return c && !strchr(" \n()\"", c); }

static void copy_range(Arena *arena, OneText *out, const OneText *text, size_t from, size_t to) {
    for (size_t i = from; i < to && i < text->count; i++) *ONE_PUSH(arena, out) = text->items[i];
}

/* Puts a word from another place where one was, takes some text away, or cuts off the rest. */
static void damage(Arena *arena, OneText *text, uint32_t number) {
    uint32_t seed = number * 2654435761u;
    OneText out = {.arena = arena};
    size_t at = next_random(&seed) % text->count, from = next_random(&seed) % text->count, end = at, stop;
    const uint32_t kind = next_random(&seed) % 8;
    while (at && in_word(text->items[at - 1])) at--;
    while (end < text->count && in_word(text->items[end])) end++;
    while (from && in_word(text->items[from - 1])) from--;
    for (stop = from; stop < text->count && in_word(text->items[stop]); stop++) {}
    copy_range(arena, &out, text, 0, at);
    if (kind > 2) copy_range(arena, &out, text, from, stop);
    if (kind == 1) end = at + next_random(&seed) % 40;
    if (kind) copy_range(arena, &out, text, end, text->count);
    *text = out;
}

/* Every part but the last is computed, so that each has functions and a record of its own. */
static void generate(Arena *arena, OneText *out, const Input *in) {
    add_text(arena, out, "decls {\npublic final class S {\npublic init() {}\npublic final var r: S { get { self } set {} }\n"
                         "public final var v: Int = 1\n}\n");
    for (uint32_t i = 0; i < in->large; i++) {
        add_text(arena, out, one_printf(arena, "public func f%u() -> ReferenceWritableKeyPath<S, Int> {}\n", i));
    }
    add_text(arena, out, "}\n");
    for (uint32_t i = 0; i < in->large; i++) {
        add_text(arena, out, one_printf(arena, "body @\"M.f%u()\" { (return (keypath ty=\"Swift.ReferenceWritableKeyPath<M.S, Swift.Int>\""
                                               " root=\"M.S\" value=\"Swift.Int\"", i));
        for (uint32_t k = 1; k < in->parts; k++) add_text(arena, out, " (computed ty=\"M.S\" ref=@\"M.S.r\" direct)");
        add_text(arena, out, " (stored ty=\"Swift.Int\" ref=@\"M.S.v\" direct))) }\n");
    }
}

static bool read_step(Arena *arena, OneText *text, const Input *in) {
    OneText tree = {.arena = arena};
    add_text(arena, text, "decls {\n");
    if (!add_file(arena, text, one_printf(arena, FOLDER "/%s/types.swift", in->step)) ||
        !add_file(arena, text, one_printf(arena, FOLDER "/%s/ours.swift", in->step))) return false;
    if (!in->no_tree && !add_file(arena, &tree, one_printf(arena, FOLDER "/%s/ours.tt", in->step))) return false;
    add_text(arena, text, "}\n");
    if (in->damage) damage(arena, &tree, in->damage);
    if (in->damage && getenv("P25_TREE")) fwrite(tree.items, 1, tree.count, stderr);
    copy_range(arena, text, &tree, 0, tree.count);
    return true;
}

/* ---- Our object ---- */

static IrModule *lower(OneCx *cx, const Input *in) {
    Arena *arena = cx->module->arena;
    OneText prelude = {.arena = arena}, text = {.arena = arena};
    const char *why = NULL;
    if (!add_file(arena, &prelude, "tests/one/prelude.swift")) return NULL;
    *ONE_PUSH(arena, &prelude) = '\0';
    if (!dcl_add_prelude(cx, prelude.items, prelude.count - 1, &why)) {
        fprintf(stderr, "prelude: %s\n", why ? why : "wrong");
        return NULL;
    }
    if (!in->step) generate(arena, &text, in);
    else if (!read_step(arena, &text, in)) return NULL;
    *ONE_PUSH(arena, &text) = '\0';
    const TtFile *file = tt_parse(cx, text.items, &why);
    if (!file) {
        fprintf(stderr, "%s\n", why ? why : "the tree cannot be read and nothing says why");
        return NULL;
    }
    if (in->verify && !tt_verify_file(cx, (TtFile *)(uintptr_t)file)) return NULL;
    IrModule *m = ir_module_new(cx);
    if (lw_file(m, file)) return m;
    if (!cx->refusals.count) fprintf(stderr, "the tree is not lowered and nothing says why\n");
    return NULL;
}

/* Functions come up while others are made and emitted. With `em` NULL they are checked only. */
static bool finish(IrModule *m, EmModule *em) {
    uint32_t next = 0, requests;
    bool ok = true;
    do {
        requests = rq_count(m->cx->requests);
        ok = rq_run_ir(m) && ok;
        for (; next < m->funcs.count; next++) {
            IrFunc *f = m->funcs.items[next];
            if (f->is_declaration) continue;
            m->cx->symbol = f->symbol;
            bool good = !f->refused && ir_verify_func(m, f);
            if (good && f->stage == IR_RAW) good = ir_init_pass(m, f) && ir_verify_func(m, f);
            if (good && em) good = em_function(em, f);
            if (!good) fprintf(stderr, "not emitted: %s\n", f->symbol);
            ok = good && ok;
        }
        m->cx->symbol = NULL;
        bool more = false;
        if (em) ok = rq_run_write(em, &more) && ok;
    } while (ok && (next < m->funcs.count || requests != rq_count(m->cx->requests)));
    return ok;
}

static bool make_object(const Input *in, const char *object, bool show) {
    OneCx *cx = one_test_cx("M");
    CgModule *cg = calloc(1, sizeof *cg);
    if (!cg) abort();
    cg_mod_init(cg, "M");
    IrModule *m = lower(cx, in);
    EmModule *em = m && !show ? em_module_new(cx, m, cg) : NULL;
    bool ok = m && finish(m, em);
    if (show && m) {
        OneText out = {.arena = cx->arena};
        ir_print(&out, m);
        fwrite(out.items, 1, out.count, stdout);
    } else if (ok) {
        ok = em_finish(em) && cg_mod_write_obj(cg, object, CG_PLAT_MACOS);
    }
    for (uint32_t i = 0; i < cx->refusals.count; i++) {
        const OneRefusal *r = &cx->refusals.items[i];
        fprintf(stderr, "%s: refused: %s (%s)\n", r->symbol ? r->symbol : "-", r->text ? r->text : "", r->place ? r->place : "");
    }
    if (!ok && m && !cx->refusals.count) fprintf(stderr, "%s: no object: %s\n", in->step ? in->step : "generated", cg->me.error ? cg->me.error : "no reason given");
    ok = ok && !cx->refusals.count;
    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok;
}

/* ---- Steps ---- */

static bool run_step(const char *step) {
    char build[] = "/tmp/keypaths.XXXXXX", command[4096], object[64];
    if (!mkdtemp(build)) return false;
    snprintf(command, sizeof command,
             "B=%s; cd " FOLDER "/%s && " SWIFTC " -c -module-name M -module-cache-path $B/cache types.swift ours.swift main.swift"
             " -output-file-map /dev/stdin <<E\n"
             "{\"types.swift\":{\"object\":\"%s/types.o\"},\"ours.swift\":{\"object\":\"%s/stock.o\"},"
             "\"main.swift\":{\"object\":\"%s/main.o\"}}\nE\n"
             "[ $? = 0 ] && cd $B && " SWIFTC " types.o stock.o main.o -o all_stock && ./all_stock > expected.txt",
             build, step, build, build, build);
    const char *result = "the stock program does not run";
    snprintf(object, sizeof object, "%s/ours.o", build);
    if (shell(command)) {
        snprintf(command, sizeof command, "cd %s && " SWIFTC " types.o ours.o main.o -o mixed && ./mixed > out.txt; diff expected.txt out.txt", build);
        result = !make_object(&(Input){.step = step}, object, false) ? "refused" : shell(command) ? "right" : "WRONG";
    }
    printf("%s: %s\n", step, result);
    if (getenv("P25_KEEP")) printf("kept: %s\n", build);
    snprintf(command, sizeof command, "rm -rf %s", build);
    if (!getenv("P25_KEEP")) shell(command);
    return !strcmp(result, "right");
}

/* ---- Property descriptors ---- */

typedef ONE_VEC(const char *) Names;

static bool write_descriptors(EmModule *em, Names *names) {
    OneCx *cx = em->cx;
    DclList types, members;
    if (!dcl_top_level(cx, cx->file, &types)) return false;
    for (uint32_t i = 0; i < types.count; i++) {
        if (!dcl_is_type(types.items[i]) || !dcl_members(cx, types.items[i], &members)) continue;
        for (uint32_t k = 0; k < members.count; k++) {
            const Dcl *d = members.items[k];
            if (d->kind != DCL_VAR || d->access < DCL_PUBLIC) continue;
            if (!rec_property_descriptor(em, d, d->loc)) return false;
            *ONE_PUSH(cx->arena, names) = one_printf(cx->arena, "_%sMV", sym_global(cx, d));
        }
    }
    return true;
}

/* Ours against those of stock, by their first words. */
static int descriptors(void) {
    char build[] = "/tmp/keypaths.XXXXXX", command[1024];
    if (!mkdtemp(build)) return 1;
    snprintf(command, sizeof command, SWIFTC " -c -parse-as-library -module-name M " FOLDER "/descriptors/types.swift -o %s/stock.o", build);
    bool ok = shell(command);
    OneCx *cx = one_test_cx("M");
    CgModule *cg = calloc(1, sizeof *cg);
    if (!cg) abort();
    cg_mod_init(cg, "M");
    IrModule *m = lower(cx, &(Input){.step = "descriptors", .no_tree = true});
    EmModule *em = m ? em_module_new(cx, m, cg) : NULL;
    Names names = {0};
    const char *object = one_printf(cx->arena, "%s/ours.o", build);
    ok = ok && em && write_descriptors(em, &names) && finish(m, em) && em_finish(em) && cg_mod_write_obj(cg, object, CG_PLAT_MACOS);
    OneText ours = {.arena = cx->arena}, stock = ours;
    ok = ok && add_file(cx->arena, &ours, object) && add_file(cx->arena, &stock, one_printf(cx->arena, "%s/stock.o", build));
    for (uint32_t i = 0; ok && i < names.count; i++) {
        const char *a = descriptor_text(cx->arena, ours.items, names.items[i]), *b = descriptor_text(cx->arena, stock.items, names.items[i]);
        if (a && b && !strcmp(a, b)) continue;
        printf("%s\n  ours: %s\n  stock:%s\n", names.items[i], a ? a : " none", b ? b : " none");
        ok = false;
    }
    printf("descriptors: %u, %s\n", names.count, ok ? "right" : "WRONG");
    snprintf(command, sizeof command, "rm -rf %s", build);
    shell(command);
    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok ? 0 : 1;
}

static int broken(const char *step, uint32_t count) {
    uint32_t made = 0;
    for (uint32_t i = 1; i <= count; i++) {
        fprintf(stderr, "damaged copy %u\n", i);
        if (!make_object(&(Input){.step = step, .damage = i, .verify = true}, "/dev/null", false)) continue;
        fprintf(stderr, "copy %u gives an object\n", i);
        made++;
    }
    printf("%s: %u damaged trees, %u still give an object\n", step, count, made);
    return 0;
}

static int large(uint32_t count, uint32_t parts) {
    struct timespec from, to;
    clock_gettime(CLOCK_MONOTONIC, &from);
    const bool ok = make_object(&(Input){.large = count, .parts = parts}, "/dev/null", false);
    clock_gettime(CLOCK_MONOTONIC, &to);
    const double ms = (double)(to.tv_sec - from.tv_sec) * 1e3 + (double)(to.tv_nsec - from.tv_nsec) / 1e6;
    printf("%u key paths of %u parts: %.1f ms\n", count, parts, ms);
    return ok ? 0 : 1;
}

static uint32_t number_of(const char *text) { return (uint32_t)strtoul(text, NULL, 10); }

int main(int argc, char **argv) {
    if (argc == 3 && !strcmp(argv[1], "--show")) return make_object(&(Input){.step = argv[2]}, NULL, true) ? 0 : 1;
    if (argc == 4 && !strcmp(argv[1], "--object")) return make_object(&(Input){.step = argv[2]}, argv[3], false) ? 0 : 1;
    if (argc == 2 && !strcmp(argv[1], "--descriptors")) return descriptors();
    if (argc == 3 && !strcmp(argv[1], "--verify")) return make_object(&(Input){.step = argv[2], .verify = true}, "/dev/null", false) ? 0 : 1;
    if (argc == 4 && !strcmp(argv[1], "--broken")) return broken(argv[2], number_of(argv[3]));
    if (argc == 4 && !strcmp(argv[1], "--large")) return large(number_of(argv[2]), number_of(argv[3]));
    glob_t all = {0};
    size_t count = argc > 1 ? (size_t)argc - 1 : 0, right = 0;
    if (argc < 2) {
        if (glob(FOLDER "/*/ours.tt", 0, NULL, &all)) return 1;
        count = all.gl_pathc;
    }
    for (size_t i = 0; i < count; i++) {
        char step[256];
        if (argc > 1) snprintf(step, sizeof step, "%s", argv[i + 1]);
        else snprintf(step, sizeof step, "%.*s", (int)(strlen(all.gl_pathv[i]) - strlen(FOLDER "//ours.tt")), all.gl_pathv[i] + strlen(FOLDER "/"));
        right += run_step(step);
    }
    printf("%zu of %zu steps right\n", right, count);
    if (argc < 2) globfree(&all);
    return right == count ? 0 : 1;
}
