/*
 * P13: builds the bodies of each case from its source and scripted answers, verifies the trees and prints them.
 *
 *   P13 [--time] prelude.swift case...      `case` without extension: case.swift, case.tq (see one/tq_script.c)
 *
 * --time prints only how long the builder took. What is refused is printed behind the trees, so a case can expect that too. run.sh compares with case.tt.
 */
#include "tb.h"

#include <glob.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "expand.h"
#include "parser.h"

static char *read_text(Arena *arena, const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    ONE_VEC(char) text = {0};
    int c;
    while ((c = fgetc(f)) != EOF) *ONE_PUSH(arena, &text) = (char)c;
    *size = text.count;
    *ONE_PUSH(arena, &text) = 0;
    fclose(f);
    return text.items;
}

static bool complain(const char *path, const char *why) {
    printf("%s: %s\n", path, why ? why : "failed");
    return false;
}

static FILE *shown;             /* where the trees and refusals go */

static void print_refusals(const OneCx *cx) {
    for (uint32_t i = 0; i < cx->refusals.count; i++) {
        const OneRefusal *r = &cx->refusals.items[i];
        fprintf(shown, "refused %u:%u %s: %s\n", r->loc.line, r->loc.col, one_cap_name(r->cap), r->text);
    }
}

static bool add_source(OneCx *cx, const char *path) {
    size_t size;
    char *text = read_text(cx->arena, path, &size);
    if (!text) return complain(path, "cannot be read");
    ParseResult result;
    SourceFile *file = parse_source_file(cx->module->arena, text, (uint32_t)size, &result);
    if (!result.ok) return complain(path, result.first_error.msg);
    cx->source = cx->module->files[0].source = file;
    one_normal_forms(cx, file);
    return (dcl_add_source(cx, file, 0) && dcl_infer_all(cx)) || complain(path, "the declarations cannot be entered");
}

static bool only_time;

static TtFile *build(OneCx *cx, const TqApi *tq) {
    clock_t start = clock();
    TtFile *file = tt_build_file(cx, tq);
    if (only_time) printf("built in %.2f ms\n", 1000.0 * (double)(clock() - start) / CLOCKS_PER_SEC);
    return file;
}

/* Nothing in a script can name the `error` of a `catch` without a pattern: every such name means this variable. */
static struct { const TqRef *(*ref)(void *ctx, const AstExpr *e); TqRef error; } script;

static const TqRef *ref_or_error(void *ctx, const AstExpr *e) {
    const TqRef *known = script.ref(ctx, e);
    if (known || e->kind != EXPR_IDENT || !sv_eq_cstr(e->as.ident.name, "error")) return known;
    return &script.error;
}

static const TqApi *with_error(OneCx *cx, const TqApi *tq) {
    const Dcl *proto = dcl_known(cx, DCL_K_ERROR);
    Dcl like = {.kind = DCL_VAR, .flags = DCL_F_IMPLICIT | DCL_F_LET, .name = sv_from_cstr("error"),
                .parent = dcl_this_module(cx), .file = cx->file};
    if (!proto) return tq;
    const Ty *type = ty_exist(cx, &proto, 1, NULL, false, NULL, 0);
    TqApi *api = ONE_NEW(cx->arena, TqApi);
    *api = *tq;
    script.ref = tq->ref;
    script.error = (TqRef){.decl = dcl_add_fact(cx, &like, type, NULL, NULL, 0, NULL, (DclIso){0}), .direct = true};
    api->ref = ref_or_error;
    return api;
}

static bool run_case(const char *prelude, const char *name) {
    OneCx *cx = one_test_cx("M");
    size_t size;
    const char *why = NULL, *library = read_text(cx->arena, prelude, &size);
    bool ok = library && dcl_add_prelude(cx, library, size, &why);
    if (!ok) complain(prelude, why);
    ok = ok && add_source(cx, one_printf(cx->arena, "%s.swift", name));
    const char *answers_path = one_printf(cx->arena, "%s.tq", name);
    const char *answers = ok ? read_text(cx->arena, answers_path, &size) : NULL;
    const TqApi *tq = answers ? tq_from_script(cx, answers, &why) : NULL;
    if (ok && !tq) ok = complain(answers_path, why);
    if (ok) {
        TtFile *file = build(cx, with_error(cx, tq));
        if (!file) return complain(name, "no tree"), one_test_cx_free(cx), false;
        tt_verify_file(cx, file);
        OneText out = {.arena = cx->arena};
        if (!only_time) tt_print_file(cx, &out, file);
        if (out.items) fwrite(out.items, 1, out.count, shown);
    }
    print_refusals(cx);
    one_test_cx_free(cx);
    return ok;
}

/* Without arguments: every case against its .tt, from the top of the tree. */
static int run_all(void) {
    glob_t found = {0};
    unsigned bad = 0;
    if (glob("tests/one/P13/cases/*.swift", 0, NULL, &found) || !found.gl_pathc) return EXIT_FAILURE;
    for (size_t i = 0; i < found.gl_pathc; i++) {
        Arena arena;
        arena_init(&arena, 0);
        char *name = found.gl_pathv[i], *got = NULL;
        size_t size = 0, expected_size = 0;
        name[strlen(name) - strlen(".swift")] = 0;
        shown = open_memstream(&got, &size);
        if (!shown) return EXIT_FAILURE;
        const bool ok = run_case("tests/one/P13/prelude.swift", name);
        fclose(shown);
        const char *expected = read_text(&arena, one_printf(&arena, "%s.tt", name), &expected_size);
        if (!ok || !expected || expected_size != size || memcmp(got, expected, size)) {
            printf("FAIL %s: %s\n", name, ok ? "another tree than expected" : "not built");
            bad++;
        }
        free(got);
        arena_free(&arena);
    }
    printf("P13: %zu cases, %u failed\n", found.gl_pathc, bad);
    globfree(&found);
    return bad ? EXIT_FAILURE : EXIT_SUCCESS;
}

int main(int argc, char **argv) {
    if (argc == 1) return run_all();
    shown = stdout;
    only_time = argc > 1 && !strcmp(argv[1], "--time");
    argv += only_time;
    argc -= only_time;
    bool ok = argc > 2;
    for (int i = 2; i < argc; i++) ok = run_case(argv[1], argv[i]) && ok;
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
