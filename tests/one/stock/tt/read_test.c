/*
 * read_test.c: do converted trees pass the parser and the verifier of typed trees?
 *
 *   read_test <prelude.swift> <file.tt> ...
 *
 * Every body, global and main is read alone, after the declarations of its file, so one mistake does not hide the next.
 * One line for each:   ok|unread|unsound|refused <tab> why <tab> head
 *   unread: tt_parse does not take it, which is also so if the prelude lacks a declaration;   unsound: tt_verify complains;
 *   refused: the converter had written no tree.
 * A tree that passes is printed and read again, and has to print the same.
 */
#include "prelude_conf.h"         /* tests/one/P10 */
#include "tt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f || fseek(f, 0, SEEK_END)) {
        fprintf(stderr, "cannot read %s\n", path);
        exit(2);
    }
    size_t size = (size_t)ftell(f);
    rewind(f);
    char *text = calloc(size + 1, 1);
    if (!text || fread(text, 1, size, f) != size) exit(2);
    fclose(f);
    return text;
}

static OneCx *open_world(void) {
    OneCx *cx = one_test_cx("M");
    const char *why = NULL;
    if (dcl_add_prelude(cx, prelude, strlen(prelude), &why)) return cx;
    fprintf(stderr, "the prelude: %s\n", why ? why : "cannot be read");
    exit(2);
}

typedef struct Result { const char *kind, *why; } Result;

static const char *print_tree(OneCx *cx, const TtFile *file) {
    OneText o = {cx->arena, NULL, 0, 0};
    one_text(&o, "%s", "");
    tt_print_file(cx, &o, file);
    return o.items;
}

/* Below what the parser says there is often a fact that no package answers yet. */
static const char *with_reason(OneCx *cx, const char *why) {
    uint32_t n = cx->refusals.count;
    return n ? one_printf(cx->arena, "%s [%s]", why, cx->refusals.items[n - 1].text) : why;
}

static Result check(OneCx *cx, OneCx *again, const char *decls, const char *text) {
    const char *why = NULL;
    TtFile *file = tt_parse(cx, text, &why);
    if (!file) return (Result){"unread", with_reason(cx, why ? why : "no reason")};
    if (!tt_verify_file(cx, file))
        return (Result){"unsound", cx->refusals.count ? cx->refusals.items[0].text : "no reason"};
    const char *first = print_tree(cx, file);
    TtFile *second = tt_parse(again, one_printf(again->arena, "%s%s", decls, first), &why);
    if (!second) return (Result){"unread", one_printf(cx->arena, "printed: %s", why ? why : "no reason")};
    return (Result){strcmp(first, print_tree(again, second)) ? "unsound" : "ok", "prints something else the second time"};
}

static bool starts_item(const char *line) {
    return strncmp(line, "body @\"", 7) == 0 || strncmp(line, "global ", 7) == 0 || strncmp(line, "main ", 5) == 0;
}

static const char *next_line(const char *p) {
    p += strcspn(p, "\n");
    return *p ? p + 1 : p;
}

/* Items begin at the start of a line and are indented inside. In front of them stand the declarations. */
static const char *next_item(const char *p) {
    while (*p && !starts_item(p)) p = next_line(p);
    return p;
}

static void check_file(const char *path) {
    char *text = read_file(path);
    const char *item = next_item(text);
    size_t decls_len = (size_t)(item - text);
    while (*item) {
        const char *end = next_item(next_line(item));
        OneCx *cx = open_world(), *again = open_world();
        const char *decls = one_printf(cx->arena, "%.*s", (int)decls_len, text);
        const char *whole = one_printf(cx->arena, "%s%.*s", decls, (int)(end - item), item);
        int head = (int)strcspn(item, "{");
        const char *mark = strstr(item, " refused=\"");
        bool refused = mark && mark < item + strcspn(item, "\n");
        Result r = refused ? (Result){"refused", ""} : check(cx, again, decls, whole);
        printf("%s\t%s\t%s: %.*s\n", r.kind, strcmp(r.kind, "ok") ? r.why : "", path, head, item);
        one_test_cx_free(again);
        one_test_cx_free(cx);
        item = end;
    }
    free(text);
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: read_test <prelude.swift> <file.tt> ...\n");
        return 2;
    }
    char *library = read_file(argv[1]);
    prelude = library;
    for (int i = 2; i < argc; i++) check_file(argv[i]);
    free(library);
    return 0;
}
