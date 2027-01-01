/*
 * stock_check.c: the verifier and the initialization pass on IR that tools/sil_to_ir.c made of the stock compiler's raw SIL.
 *
 *     stock_check [--count] <prelude.swift> <file.ir>...
 *
 * All of it is right, so whatever ir_verify or ir_init_pass refuses as wrong is a false alarm. Each function is read by
 * itself, together with the declarations of its file, so that one that cannot be read does not hide the others. Not part of
 * `one_test unit`: it needs the parts of the declarations, types and layouts that answer for a whole library.
 *
 * --count writes a line for each good function: its file and name, whether the pass had something to do, and how many
 * stores fill and replace memory at the end. Run on raw and on canonical files, the lines can be compared.
 */
#include "ir.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum End { END_UNREAD = 0, END_VERIFY, END_PASS, END_AFTER, END_GOOD, END_COUNT } End;
static const char *const end_names[END_COUNT] = {"not read", "refused by the verifier", "refused by the pass", "refused after the pass", "good"};

typedef struct Text { char *items; size_t count, cap; } Text;

static void add(Text *t, const char *s, size_t n) {
    if (t->count + n + 1 > t->cap) {
        t->cap = (t->count + n + 1) * 2;
        t->items = realloc(t->items, t->cap);
        if (!t->items) abort();
    }
    memcpy(t->items + t->count, s, n);
    t->count += n;
    t->items[t->count] = 0;
}

static char *read_file(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    Text t = {0};
    char part[65536];
    size_t n;
    if (!f) return NULL;
    add(&t, "", 0);
    while ((n = fread(part, 1, sizeof part, f)) > 0) add(&t, part, n);
    fclose(f);
    *size = t.count;
    return t.items;
}

/* A line that all functions need. What a global says of its addressor and its `once` function is left out: these may be
 * among the functions that could not be converted. */
static void add_shared(Text *rest, const char *line, size_t length) {
    const char *end = line + length;
    if (!strncmp(line, "sil_global ", 11)) {
        for (const char *s; (s = strchr(line, '[')) && s < end; ) {
            const char *close = memchr(s, ']', (size_t)(end - s));
            if (!close) break;
            bool names = !strncmp(s, "[addressor=", 11) || !strncmp(s, "[once=", 6) || !strncmp(s, "[token=", 7);
            add(rest, line, (size_t)((names ? s : close + 1) - line));
            line = close + 1 + (names && close[1] == ' ');
        }
    }
    add(rest, line, (size_t)(end - line));
    add(rest, "\n", 1);
}

/* The next function with a body, from `at`; what stands in front of it goes to `rest`. NULL: no more. */
static const char *next_function(const char *at, const char **end, Text *rest) {
    while (*at) {
        const char *line_end = strchr(at, '\n');
        size_t length = line_end ? (size_t)(line_end - at) : strlen(at);
        bool is_function = !strncmp(at, "sil ", 4) && length > 2 && !strncmp(at + length - 2, " {", 2);
        const char *close = is_function ? strstr(at, "\n}") : NULL;
        if (close) { *end = close + 2; return at; }
        if (rest && strncmp(at, "sil ", 4)) add_shared(rest, at, length);
        at += length + (line_end != NULL);
    }
    return NULL;
}

typedef struct Count { uint32_t raw, fills, replaces, flags; } Count;
static Count counted;

static void count_raw(const IrFunc *f) {
    for (uint32_t b = 0; b < f->blocks.count; b++)
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) counted.raw += (ir_op_info[i->op].flags & IR_OPF_RAW) != 0;
}

static void count_stores(const IrFunc *f) {
    for (uint32_t b = 0; b < f->blocks.count; b++)
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            bool stores = i->op == IR_STORE_OP || i->op == IR_STORE_REF_OP, copies = i->op == IR_COPY_ADDR_OP;
            counted.fills += (stores || copies) && (i->at.flags & IR_F_INIT);
            counted.replaces += (stores && (i->at.flags & IR_F_ASSIGN)) || (copies && !(i->at.flags & IR_F_INIT));
            counted.flags += i->op == IR_INIT_FLAG_GET_OP;
        }
}

static End check(const char *prelude, size_t prelude_size, const char *text, char *why, size_t why_size) {
    OneCx *cx = one_test_cx("M");
    const char *reason = NULL;
    End end = END_UNREAD;
    IrModule *m = NULL;
    if (dcl_add_prelude(cx, prelude, prelude_size, &reason)) m = ir_parse(cx, text, &reason);
    snprintf(why, why_size, "%s", reason ? reason : "");
    if (m && !cx->refusals.count) {
        end = END_VERIFY;
        if (ir_verify(m)) {
            end = END_PASS;
            bool ok = true;
            counted = (Count){0};
            for (uint32_t n = 0; n < m->funcs.count; n++)
                if (m->funcs.items[n]->blocks.count) {
                    count_raw(m->funcs.items[n]);
                    ok &= ir_init_pass(m, m->funcs.items[n]);
                    count_stores(m->funcs.items[n]);
                }
            if (ok) end = ir_verify(m) ? END_GOOD : END_AFTER;
        }
    }
    if (end != END_GOOD && cx->refusals.count) {
        const OneRefusal *r = &cx->refusals.items[0];
        const char *slash = r->place ? strrchr(r->place, '/') : NULL;
        snprintf(why, why_size, "%s: %s at %s", one_why_name(r->why), r->text, slash ? slash + 1 : r->place ? r->place : "?");
    }
    one_test_cx_free(cx);
    return end;
}

int main(int argc, char **argv) {
    uint32_t counts[END_COUNT] = {0};
    size_t prelude_size = 0, size = 0;
    bool count = argc > 1 && !strcmp(argv[1], "--count");
    if (count) { argc--; argv++; }
    char *prelude = argc > 2 ? read_file(argv[1], &prelude_size) : NULL;
    if (!prelude) { fprintf(stderr, "stock_check <prelude.swift> <file.ir>...\n"); return 2; }
    for (int a = 2; a < argc; a++) {
        char *text = read_file(argv[a], &size), why[512];
        if (!text) { fprintf(stderr, "%s cannot be read\n", argv[a]); return 2; }
        const char *end = text, *slash = strrchr(argv[a], '/');
        Text shared = {0}, one = {0};
        for (const char *f = text; (f = next_function(f, &end, &shared)); f = end) {}
        for (const char *f = text; (f = next_function(f, &end, NULL)); f = end) {
            const char *name = strstr(f, " @");
            one.count = 0;
            add(&one, shared.items, shared.count);
            add(&one, f, (size_t)(end - f));
            add(&one, "\n", 1);
            End e = check(prelude, prelude_size, one.items, why, sizeof why);
            counts[e]++;
            const char *file = slash ? slash + 1 : argv[a];
            int length = name ? (int)strcspn(name + 1, " ") : 0;
            if (e == END_GOOD && count)
                printf("%s %.*s raw=%u fills=%u replaces=%u flags=%u\n", file, length, name ? name + 1 : "", counted.raw, counted.fills, counted.replaces, counted.flags);
            if (e != END_GOOD) printf("%s | %s | %s | %.*s\n", end_names[e], why, file, length, name ? name + 1 : "");
        }
        free(text);
        free(shared.items);
        free(one.items);
    }
    for (int e = 0; e < END_COUNT; e++) fprintf(stderr, "%u %s\n", counts[e], end_names[e]);
    free(prelude);
    return counts[END_VERIFY] || counts[END_AFTER];
}
