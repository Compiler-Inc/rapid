/*
 * P12: builds the tree of each case from its source and scripted answers, verifies it and prints it.
 *
 *   P12                            every case against its .tt, from the top of the tree
 *   P12 prelude.swift case...      `case` stands for case.swift and case.tq (one/tq_script.c)
 *
 * What is refused is printed behind the tree, so a case can expect that too. run.sh compares with case.tt. A source
 * whose first line says `// library` has no top-level code.
 */
#include <glob.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "expand.h"
#include "parser.h"
#include "tb.h"

static FILE *shown;                    /* the tree and what was refused; elsewhere a .tt is compared with it */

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

/* The library of these tests is text, so what an SDK image would list is what its types and protocols state. */
static bool states(OneCx *cx, const Dcl *d, const Dcl *proto) {
    if (d == proto) return true;
    if (!d || !d->ast) return false;
    for (uint32_t i = 0; i < d->ast->as.type_decl.inherit_count; i++) {
        const AstType *t = d->ast->as.type_decl.inherits[i];
        if (t->kind != TYPE_NAMED) continue;
        StrView name = t->as.named.name.name;
        if (states(cx, dcl_find_type(cx, "Swift", arena_copy_bytes(cx->arena, name.ptr, name.len)), proto)) return true;
    }
    return false;
}

bool dcl_image_conformance(OneCx *cx, const Dcl *type, const Dcl *proto, const Dcl **where, bool *implied,
                           bool *unavailable) {
    *where = states(cx, type, proto) ? type : NULL;
    *implied = *unavailable = false;
    return true;
}

static bool add_source(OneCx *cx, const char *path) {
    size_t size;
    char *text = read_text(cx->arena, path, &size);
    if (!text) return complain(path, "cannot be read");
    ParseResult result;
    SourceFile *file = parse_source_file(cx->module->arena, text, (uint32_t)size, &result);
    if (!result.ok) return complain(path, result.first_error.msg);
    cx->source = cx->module->files[0].source = file;
    ((OneOptions *)(uintptr_t)cx->options)->parse_as_library = !strncmp(text, "// library", 10);
    one_normal_forms(cx, file);
    return (dcl_add_source(cx, file, 0) && dcl_infer_all(cx)) || complain(path, "the declarations cannot be entered");
}

static void print_result(OneCx *cx, TtFile *file) {
    OneText out = {.arena = cx->arena};
    if (file) {
        (void)tt_verify_file(cx, file);
        tt_print_file(cx, &out, file);
        if (out.count) fwrite(out.items, 1, out.count, shown);
    }
    for (uint32_t i = 0; i < cx->refusals.count; i++) {
        const OneRefusal *r = &cx->refusals.items[i];
        fprintf(shown, "refused %u:%u %s: %s\n", r->loc.line, r->loc.col, one_cap_name(r->cap), r->text);
    }
}

/* What the library could not say, which a script then trips over. */
static void print_reasons(OneCx *cx) {
    static const char *const names[] = {"Int", "String", "Bool", "Hashable", "Equatable", "Array"};
    for (uint32_t i = 0; i < sizeof names / sizeof *names; i++) {
        const Dcl *d = dcl_find_type(cx, "Swift", names[i]);
        const char *why = d ? dcl_why(cx, d) : "there is no such type";
        if (*why) printf("  %s: %s\n", names[i], why);
    }
}

static bool run_case(const char *prelude, const char *name) {
    OneCx *cx = one_test_cx("M");
    size_t size;
    const char *why = NULL, *library = read_text(cx->arena, prelude, &size);
    bool ok = library && dcl_add_prelude(cx, library, size, &why);
    if (!ok) complain(prelude, why);
    ok = ok && add_source(cx, one_printf(cx->arena, "%s.swift", name));
    const char *path = one_printf(cx->arena, "%s.tq", name);
    const char *answers = ok ? read_text(cx->arena, path, &size) : NULL;
    const TqApi *tq = answers ? tq_from_script(cx, answers, &why) : NULL;
    if (ok && !tq) {
        ok = complain(path, why);
        print_reasons(cx);
    }
    print_result(cx, tq ? tt_build_file(cx, tq) : NULL);
    one_test_cx_free(cx);
    return ok;
}

/* The first line that differs, as it should be and as it is. */
static void show_first_difference(const char *want, size_t want_size, const char *got, size_t size) {
    size_t at = 0, line = 0, number = 1;
    for (; at < want_size && at < size && want[at] == got[at]; at++)
        if (want[at] == '\n') { line = at + 1; number++; }
    const char *want_end = memchr(want + line, '\n', want_size - line), *got_end = memchr(got + line, '\n', size - line);
    printf("  line %zu\n  - %.*s\n  + %.*s\n", number,
           (int)(want_end ? (size_t)(want_end - want) - line : want_size - line), want + line,
           (int)(got_end ? (size_t)(got_end - got) - line : size - line), got + line);
}

static int run_all(void) {
    glob_t found = {0};
    unsigned bad = 0;
    if (glob("tests/one/P12/cases/*.swift", 0, NULL, &found) || !found.gl_pathc) {
        printf("P12: no cases; run it from the top of the tree\n");
        return EXIT_FAILURE;
    }
    for (size_t i = 0; i < found.gl_pathc; i++) {
        Arena arena;
        arena_init(&arena, 0);
        char *name = found.gl_pathv[i], *got = NULL;
        size_t size = 0, expected_size = 0;
        name[strlen(name) - strlen(".swift")] = 0;
        shown = open_memstream(&got, &size);
        if (!shown) return EXIT_FAILURE;
        const bool ok = run_case("tests/one/P12/prelude.swift", name);
        fclose(shown);
        const char *expected = read_text(&arena, one_printf(&arena, "%s.tt", name), &expected_size);
        if (!ok || !expected || expected_size != size || memcmp(got, expected, size)) {
            printf("FAIL %s: %s\n", name, ok ? "another tree than expected" : "not built");
            if (ok && expected) show_first_difference(expected, expected_size, got, size);
            bad++;
        }
        free(got);
        arena_free(&arena);
    }
    printf("P12: %zu cases, %u failed\n", (size_t)found.gl_pathc, bad);
    globfree(&found);
    return bad ? EXIT_FAILURE : EXIT_SUCCESS;
}

int main(int argc, char **argv) {
    if (argc == 1) return run_all();
    shown = stdout;
    bool ok = argc > 2;
    for (int i = 2; i < argc; i++) ok = run_case(argv[1], argv[i]) && ok;
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
