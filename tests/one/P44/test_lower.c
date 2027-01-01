/*
 * test_lower.c: lowers the typed trees in tests/one/P44/tt and compares the IR of each function with the .ir file beside
 * it. Every function has to pass the verifier before and after the initialization pass.
 *
 *     test_lower [--print] [file.tt ...]        from the top of the repository; --print shows the IR instead of comparing
 *     test_lower --damage <n> <file.tt ...>     lowers n spoiled copies of each: anything but a crash is right
 *     test_lower --time <file.tt ...>           says how long each step takes
 *
 * Files in tests/one/P44/waiting need changes of other packages (REVIEW_BUILDERS.md, P44). They are run too, but do not
 * fail the test; one that passes belongs into tt/.
 */
#include "damage.h"
#include "lw.h"
#include "sym.h"

#include <glob.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define PRELUDE "tests/one/prelude.swift"
#define STAND_IN __attribute__((weak))

STAND_IN bool sym_link(OneCx *cx, TlFuncRef f, SymLink *out) {
    const bool here = dcl_reach(cx, f.decl) == DCL_HERE;
    *out = (SymLink){.linkage = here ? IR_HIDDEN : IR_EXTERNAL, .defined_here = here};
    return true;
}

/* The fixtures ask for one conformance of the library, by the words of the prelude. */
static const char *library_text;

STAND_IN bool dcl_image_conformance(OneCx *cx, const Dcl *type, const Dcl *proto, const Dcl **where, bool *implied,
                                    bool *unavailable) {
    const char *head = one_printf(cx->scratch, "extension %.*s: %.*s {", (int)type->name.len, type->name.ptr,
                                  (int)proto->name.len, proto->name.ptr);
    *where = library_text && strstr(library_text, head) ? type : NULL;
    *implied = *unavailable = false;
    return true;
}

static char *read_whole(Arena *arena, const char *path) {
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    ONE_VEC(char) bytes = {0};
    int c;
    while ((c = getc(file)) != EOF) *ONE_PUSH(arena, &bytes) = (char)c;
    *ONE_PUSH(arena, &bytes) = '\0';
    fclose(file);
    return bytes.items;
}

typedef enum Outcome { FAILED, WAITS, LOWERED } Outcome;

static Outcome print_refusals(const OneCx *cx, uint32_t mark, OneText *out) {
    Outcome all = LOWERED;
    for (uint32_t i = mark; i < cx->refusals.count; i++) {
        const OneRefusal *r = &cx->refusals.items[i];
        one_text(out, "// refused: %s, %s: %s\n", one_why_name(r->why), one_cap_name(r->cap), r->text ? r->text : "");
        if (r->why != ONE_WHY_TODO) all = FAILED;
        else if (all == LOWERED) all = WAITS;
    }
    return all;
}

static bool check_func(IrModule *m, IrFunc *f, OneText *out) {
    if (f->is_declaration || f->refused || f->stage != IR_RAW) return true;
    ir_print_func(out, f);
    return ir_verify_func(m, f) && ir_init_pass(m, f) && ir_verify_func(m, f);
}

static Outcome lower(IrModule *m, const TtBody *body, OneText *out) {
    OneCx *cx = m->cx;
    const uint32_t mark = one_mark(cx), before = m->funcs.count;
    if (!lw_body(m, body, (TlFuncRef){.decl = body->decl})) {
        one_text(out, "// %.*s\n", (int)body->decl->name.len, body->decl->name.ptr);
        const Outcome why = print_refusals(cx, mark, out);
        return why == LOWERED ? FAILED : why;
    }
    /* The function may be known from a call before; those of its closures are new. */
    const char *symbol = sym_func(cx, (TlFuncRef){.decl = body->decl});
    IrFunc *own = symbol ? ir_find_func(m, symbol) : NULL;
    bool ok = own && check_func(m, own, out);
    for (uint32_t i = before; i < m->funcs.count; i++) if (m->funcs.items[i] != own) ok &= check_func(m, m->funcs.items[i], out);
    const Outcome why = print_refusals(cx, mark, out);
    return ok ? why : FAILED;
}

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

static Outcome lower_text(OneCx *cx, const char *text, OneText *out, double times[3]) {
    const char *why = NULL;
    char *prelude = read_whole(cx->module->arena, PRELUDE);
    library_text = prelude;
    times[0] = now();
    if (!prelude) { one_text(out, "// " PRELUDE " is not there\n"); return WAITS; }
    TtFile *file = text && dcl_add_prelude(cx, prelude, strlen(prelude), &why) ? tt_parse(cx, text, &why) : NULL;
    if (!file || !tt_verify_file(cx, file)) {
        one_text(out, "// %s\n", why ? why : "the tree is wrong");
        const Outcome refused = print_refusals(cx, 0, out);
        return refused == WAITS && !why ? WAITS : FAILED;
    }
    times[1] = now();
    IrModule *m = ir_module_new(cx);
    Outcome all = LOWERED;
    for (uint32_t i = 0; i < file->bodies.count; i++) {
        const Outcome one = lower(m, file->bodies.items[i], out);
        if (one < all) all = one;
    }
    times[2] = now();
    return all;
}

static Outcome lower_file(OneCx *cx, const char *path, OneText *out) {
    double times[3];
    return lower_text(cx, read_whole(cx->arena, path), out, times);
}

static void lower_damaged(const char *path, uint32_t count) {
    uint32_t outcomes[3] = {0};
    for (uint32_t i = 0; i < count; i++) {
        OneCx *cx = one_test_cx("M");
        OneText out = {.arena = cx->arena};
        double times[3];
        const char *text = read_whole(cx->arena, path);
        if (text) outcomes[lower_text(cx, damage(cx->arena, text, i), &out, times)]++;
        one_test_cx_free(cx);
    }
    printf("%s: %u spoiled copies, %u lower\n", path, count, outcomes[LOWERED]);
}

static void measure(const char *path) {
    OneCx *cx = one_test_cx("M");
    OneText out = {.arena = cx->arena};
    double times[3] = {0};
    const char *text = read_whole(cx->arena, path);
    const Outcome how = text ? lower_text(cx, text, &out, times) : FAILED;
    printf("%s: %s, tree %.1f ms, lowering, printing and checks %.1f ms\n", path, how == LOWERED ? "lowered" : "refused",
           times[1] - times[0], times[2] - times[1]);
    if (how != LOWERED) printf("%.300s\n", out.items ? out.items : "");
    one_test_cx_free(cx);
}

static bool as_expected(OneCx *cx, const char *path, const char *got) {
    const char *name = one_printf(cx->arena, "%.*s.ir", (int)(strlen(path) - 3), path);
    const char *wanted = read_whole(cx->arena, name);
    if (wanted && !strcmp(wanted, got)) return true;
    uint32_t line = 1;
    for (const char *a = wanted, *b = got; a && *a && *a == *b; a++, b++) line += *a == '\n';
    fprintf(stderr, "%s: %s, line %u\n", name, wanted ? "the IR is another one" : "missing", line);
    return false;
}

static Outcome one_file(const char *path, bool print) {
    OneCx *cx = one_test_cx("M");
    OneText out = {.arena = cx->arena};
    Outcome how = lower_file(cx, path, &out);
    const char *got = out.items ? out.items : "";
    if (print) printf("%s", got);
    else if (strstr(path, "/refused.tt")) how = as_expected(cx, path, got) ? LOWERED : FAILED;     /* the reasons are what is expected */
    else if (how == WAITS) printf("P44: %s waits:\n%s", path, got);
    else if (how == FAILED) fprintf(stderr, "%s: failed\n%s", path, got);
    else if (!as_expected(cx, path, got)) how = FAILED;
    one_test_cx_free(cx);
    return how;
}

static void one_folder(const char *pattern, bool print, size_t outcomes[3]) {
    glob_t found = {0};
    if (glob(pattern, 0, NULL, &found)) return;
    for (size_t i = 0; i < found.gl_pathc; i++) outcomes[one_file(found.gl_pathv[i], print)]++;
    globfree(&found);
}

int main(int argc, char **argv) {
    if (argc > 3 && !strcmp(argv[1], "--damage")) {
        for (int i = 3; i < argc; i++) lower_damaged(argv[i], (uint32_t)strtoul(argv[2], NULL, 10));
        return 0;
    }
    if (argc > 2 && !strcmp(argv[1], "--time")) {
        for (int i = 2; i < argc; i++) measure(argv[i]);
        return 0;
    }
    const bool print = argc > 1 && !strcmp(argv[1], "--print");
    const int first = print ? 2 : 1;
    size_t own[3] = {0}, others[3] = {0};
    for (int i = first; i < argc; i++) own[one_file(argv[i], print)]++;
    if (argc == first) {
        one_folder("tests/one/P44/tt/*.tt", print, own);
        one_folder("tests/one/P44/waiting/*.tt", print, others);
    }
    if (print) return 0;
    printf("P44: %zu files of trees lower as expected, %zu wait, %zu fail\n", own[LOWERED], own[WAITS], own[FAILED]);
    if (argc == first) printf("P44: of %zu that need changes of others, %zu lower as expected\n",
                              others[FAILED] + others[WAITS] + others[LOWERED], others[LOWERED]);
    return own[FAILED] ? 1 : 0;
}
