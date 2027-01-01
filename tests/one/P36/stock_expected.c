/*
 * stock_expected.c: compares the promises of gate_expected.c with what the stock compiler exports. Built by hand, since
 * it needs the declaration and symbol packages and a stock object for each file:
 *
 *     stock_expected [-t] [-l] <prelude or -> <a.swift> <a.o> [<b.swift> <b.o> ...]
 *
 * -t: the objects were made with -enable-testing. -l: with -parse-as-library.
 */
#include "gate_expected.h"
#include "expand.h"
#include "parser.h"

#include <stdio.h>

static char *read_whole(Arena *arena, const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *text = NULL;
    if (!fseek(f, 0, SEEK_END)) {
        long n = ftell(f);
        rewind(f);
        text = one_alloc(arena, (size_t)n + 1u);
        *size = fread(text, 1, (size_t)n, f);
    }
    fclose(f);
    return text;
}

static void print_refusals(OneCx *cx, const char *path) {
    for (uint32_t i = 0; i < cx->refusals.count; i++) {
        const OneRefusal *r = &cx->refusals.items[i];
        printf("  %s:%u: %s %s\n", path, r->loc.line, r->text, r->symbol ? r->symbol : "");
    }
    cx->refusals.count = 0;
}

static bool enter(OneCx *cx, const char *prelude, const StrView *sources, uint32_t count) {
    const char *why = NULL;
    size_t size = 0;
    const char *text = read_whole(cx->module->arena, prelude, &size);
    if (!text || !dcl_add_prelude(cx, text, size, &why)) {
        printf("  prelude: %s\n", why ? why : "cannot be read");
        return false;
    }
    const OperatorTable *operators = parse_operator_table(cx->module->arena, sources, count);
    bool ok = true;
    for (uint32_t i = 0; i < count; i++) {
        ParseResult result = {0};
        OneFile *f = &cx->module->files[i];
        f->source = parse_source_file_with(cx->module->arena, sources[i].ptr, sources[i].len, operators, &result);
        if (!f->source || !result.ok || !one_choose_branches(cx, f->source)) return false;
        one_normal_forms(cx, f->source);
    }
    for (uint32_t i = 0; i < count; i++) ok = dcl_add_names(cx, cx->module->files[i].source, i) && ok;
    for (uint32_t i = 0; i < count; i++) (void)one_expand_decls(cx, cx->module->files[i].source, i);
    cx->refusals.count = 0;        /* what is not expanded yet shows up as a difference */
    for (uint32_t i = 0; i < count; i++) ok = dcl_add_members(cx, cx->module->files[i].source, i) && ok;
    return dcl_infer_all(cx) && ok;
}

int main(int argc, char **argv) {
    bool testable = false, library = false;
    int at = 1;
    for (; at < argc && argv[at][0] == '-' && argv[at][1]; at++) {
        testable |= argv[at][1] == 't';
        library |= argv[at][1] == 'l';
    }
    if (argc - at < 3) return 2;
    const char *prelude = argv[at++];
    uint32_t count = (uint32_t)(argc - at) / 2u;
    OneCx *cx = one_test_cx("M");
    OneOptions *options = (OneOptions *)(uintptr_t)cx->options;
    options->shadow = true;
    options->testable = testable;
    options->parse_as_library = library;
    Arena *arena = cx->module->arena;
    OneFile *files = ONE_NEW_N(arena, OneFile, count);
    StrView *sources = ONE_NEW_N(arena, StrView, count);
    for (uint32_t i = 0; i < count; i++) {
        size_t size = 0;
        files[i].path = argv[at + (int)i * 2];
        const char *text = read_whole(arena, files[i].path, &size);
        if (!text) return 2;
        sources[i] = sv_make(text, (uint32_t)size);
    }
    cx->module->files = files;
    cx->module->file_count = count;
    bool ok = enter(cx, prelude, sources, count);
    print_refusals(cx, files[0].path);
    for (uint32_t i = 0; i < count; i++) {
        size_t size = 0;
        const char *object = argv[at + (int)i * 2 + 1];
        const uint8_t *bytes = (const uint8_t *)read_whole(cx->arena, object, &size);
        cx->file = i;
        ok = bytes && gate_check_promises(cx, bytes, size) && ok;
        print_refusals(cx, files[i].path);
    }
    printf("%s %s\n", ok ? "PASS" : "FAIL", files[0].path);
    one_test_cx_free(cx);
    return !ok;
}
