/*
 * compare_test.c: the cases of tt_compare.   compare_test <tt_compare> <compare.cases>
 * Works in the current directory, where it writes A.tt and B.tt. A case is a title, the two files and the whole output.
 */
#define _POSIX_C_SOURCE 200809L
#include "one.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum Part { TITLE, A, B, OUT, PARTS } Part;

typedef struct Case { Arena *arena; const char *tool, *args; OneText parts[PARTS]; } Case;

static void write_file(const char *path, const OneText *text) {
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(text->items, 1, text->count, f) != text->count || fclose(f)) {
        fprintf(stderr, "cannot write %s\n", path);
        exit(2);
    }
}

static bool run(const Case *c) {
    write_file("A.tt", &c->parts[A]);
    write_file("B.tt", &c->parts[B]);
    FILE *p = popen(one_printf(c->arena, "'%s' %s A.tt B.tt 2>&1", c->tool, c->args), "r");
    if (!p) return false;
    OneText got = {c->arena, NULL, 0, 0};
    one_text(&got, "%s", "");
    char line[4096];
    while (fgets(line, sizeof line, p)) one_text(&got, "%s", line);
    int status = pclose(p);
    const char *want = c->parts[OUT].items;
    bool equal = strncmp(want, "tt_compare:", 11) != 0 && strstr(want, " 0 different, 0 only in A, 0 only in B, 0 not");
    bool ok = strcmp(got.items, want) == 0 && (status == 0) == equal;
    if (!ok) printf("FAILED %s, status %d\n%s", c->parts[TITLE].items, status, got.items);
    return ok;
}

static void clear(Case *c) {
    c->args = "";
    for (int i = 0; i < PARTS; i++) {
        c->parts[i].count = 0;
        one_text(&c->parts[i], "%s", "");
    }
}

int main(int argc, char **argv) {
    FILE *f = argc == 3 ? fopen(argv[2], "rb") : NULL;
    if (!f) {
        fprintf(stderr, "usage: compare_test <tt_compare> <compare.cases>\n");
        return 2;
    }
    Arena arena;
    arena_init(&arena, 1 << 16);
    Case c = {.arena = &arena, .tool = argv[1], .args = ""};
    for (int i = 0; i < PARTS; i++) c.parts[i].arena = &arena;
    clear(&c);
    uint32_t cases = 0, failed = 0;
    Part part = TITLE;
    char *line = NULL;
    size_t room = 0;
    while (getline(&line, &room, f) > 0) {
        if (strncmp(line, "=== ", 4) == 0) {
            if (cases++) failed += !run(&c);
            clear(&c);
            part = TITLE;
            one_text(&c.parts[TITLE], "%.*s", (int)strcspn(line + 4, "\n"), line + 4);
        } else if (strncmp(line, "--- args ", 9) == 0) {
            c.args = one_printf(&arena, "%.*s", (int)strcspn(line + 9, "\n"), line + 9);
        } else if (strncmp(line, "--- ", 4) == 0) {
            part = line[4] == 'A' ? A : line[4] == 'B' ? B : OUT;
        } else {
            one_text(&c.parts[part], "%s", line);
        }
    }
    if (cases) failed += !run(&c);
    printf("%u cases, %u failed\n", cases, failed);
    free(line);
    fclose(f);
    arena_free(&arena);
    return failed != 0 || !cases;
}
