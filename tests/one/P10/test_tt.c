/*
 * test_tt.c: the typed tree, its text form and its verifier.   test_tt [--damage times] [prelude.swift fixtures...]
 *
 * A fixture file is a list of cases:
 *
 *   === decls                          the declarations of all cases that follow, until the next such block
 *   decls { ... }  opaque ...
 *   === e.int c.wrap                   a tree that has to keep all promises. It is read, checked, printed, and has to come out
 *   body ...                           as it stands here, except for white space; and the same again when that is read
 *   ~ <from> => <to> :: <message>      the same tree with the first <from> replaced: reading or checking it has to complain
 *                                      with a text that contains <message>
 *
 * Every node of tt_nodes.def and every pattern needs a case that has it and a broken variant in which it is the node that the
 * message names. For conversions, that is a broken variant of a case whose title names it.
 * Every tree is then read again with random damage, which must not lead to a crash.
 */
#include "tt_priv.h"

#include "prelude_conf.h"

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static uint32_t failures, good_cases, broken_cases;
static bool seen_good[4][256], seen_bad[4][256];
enum { EXPRS, STMTS, CONVS, PATS };

static char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "cannot read %s\n", path);
        exit(2);
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    rewind(f);
    char *text = calloc((size_t)size + 1, 1);
    if (!text || fread(text, 1, (size_t)size, f) != (size_t)size) exit(2);
    fclose(f);
    return text;
}

static char *copy_text(const char *from, size_t len) {
    char *to = calloc(len + 1, 1);
    if (!to) exit(2);
    if (len) memcpy(to, from, len);
    return to;
}

/* ---- One context per tree ---- */


static OneCx *open_world(void) {
    OneCx *cx = one_test_cx("M");
    const char *why = NULL;
    if (!dcl_add_prelude(cx, prelude, strlen(prelude), &why)) {
        fprintf(stderr, "the prelude: %s\n", why ? why : "cannot be read");
        exit(2);
    }
    return cx;
}

typedef struct Result {
    TtFile *file;
    const char *message;                /* NULL: nothing to complain about */
} Result;

/* The declarations are there already. */
static Result check_tree(OneCx *cx, const char *text) {
    Result r = {NULL, NULL};
    uint32_t mark = one_mark(cx);
    r.file = tt_parse(cx, text, &r.message);
    if (!r.file && !r.message) r.message = "tt_parse gives no reason";
    if (!r.file) return r;
    bool ok = tt_verify_file(cx, r.file);
    if (!one_clean_since(cx, mark)) r.message = cx->refusals.items[mark].text;
    if (ok != (r.message == NULL)) r.message = "tt_verify_file and its refusals disagree";
    return r;
}

static const char *printed(OneCx *cx, const TtFile *file) {
    OneText out = {cx->arena, NULL, 0, 0};
    one_text(&out, "%s", "");
    tt_print_file(cx, &out, file);
    return out.items;
}

/* ---- Comparing ---- */

static bool is_space(char c) { return c == ' ' || c == '\n' || c == '\t'; }

/* Space counts where it separates two words, or stands in a string. */
static size_t next_char(const char **p, bool *quoted, char *out) {
    if (*quoted || !is_space(**p)) {
        char c = **p;
        if (c == '\\' && *quoted && (*p)[1]) {
            *out = (char)((*p)[1] ^ 0x80);
            *p += 2;
            return 1;
        }
        if (c == '"') *quoted = !*quoted;
        *out = c;
        if (c) ++*p;
        return 1;
    }
    while (is_space(**p)) ++*p;
    *out = ' ';
    return 1;
}

static const char *difference(const char *a, const char *b) {
    bool in_a = false, in_b = false;
    while (is_space(*a)) a++;
    while (is_space(*b)) b++;
    for (;;) {
        const char *at = b;
        char x, y;
        next_char(&a, &in_a, &x);
        next_char(&b, &in_b, &y);
        if (x == ' ' && !*a) x = 0;
        if (y == ' ' && !*b) y = 0;
        if (x != y) return at;
        if (!x) return NULL;
    }
}

/* ---- Which nodes a case has ---- */

static bool see_expr(void *ctx, const TtExpr *e) {
    (void)ctx;
    seen_good[EXPRS][e->kind] = true;
    if (e->kind == TT_E_CONVERT) seen_good[CONVS][e->as.convert.how] = true;
    return true;
}
static bool see_stmt(void *ctx, const TtStmt *s) {
    (void)ctx;
    seen_good[STMTS][s->kind] = true;
    return true;
}
static bool see_pat(void *ctx, const TtPat *p) {
    (void)ctx;
    seen_good[PATS][p->kind] = true;
    return true;
}

static void note_nodes(const TtFile *file) {
    TtVisit v = {.expr = see_expr, .stmt = see_stmt, .pat = see_pat};
    for (uint32_t i = 0; i < file->bodies.count; i++) tt_walk_body(&v, file->bodies.items[i]);
    for (uint32_t i = 0; i < file->globals.count; i++) {
        tt_walk_pat(&v, file->globals.items[i].pat);
        tt_walk_body(&v, file->globals.items[i].init);
    }
    tt_walk_body(&v, file->main);
}

static bool starts(const char *text, const char *name) {
    size_t n = name ? strlen(name) : 0;
    return n && strncmp(text, name, n) == 0 && text[n] == ':';
}

static bool names(const char *title, const char *word) {
    size_t n = strlen(word);
    for (const char *p = title; (p = strstr(p, word)); p += n)
        if ((p == title || p[-1] == ' ') && (!p[n] || p[n] == ' ')) return true;
    return false;
}

static void note_broken(const char *title, const char *message) {
    for (int i = 1; i < TT_E_COUNT; i++)
        if (starts(message, tt_expr_name((TtExprKind)i))) seen_bad[EXPRS][i] = true;
    for (int i = 1; i < TT_S_COUNT; i++)
        if (starts(message, tt_stmt_name((TtStmtKind)i))) seen_bad[STMTS][i] = true;
    if (strncmp(message, "pattern ", 8) == 0)
        for (int i = 0; i <= TT_P_EXPR; i++)
            if (starts(message + 8, tt_pat_name((TtPatKind)i))) seen_bad[PATS][i] = true;
    if (!starts(message, "convert")) return;
    for (int i = 1; i < TT_C_COUNT; i++) {
        char word[64];
        snprintf(word, sizeof word, "c.%s", tt_conv_name((TtConvKind)i));
        if (names(title, word)) seen_bad[CONVS][i] = true;
    }
}

/* `return` and `expr` are names of statements and also begin a message for nothing else, so this is enough. */
static void require_all(void) {
    static const char *const group[] = {"expression", "statement", "conversion", "pattern"};
    const int first[] = {1, 1, 1, 0}, end[] = {TT_E_COUNT, TT_S_COUNT, TT_C_COUNT, TT_P_EXPR + 1};
    for (int g = 0; g < 4; g++) {
        for (int i = first[g]; i < end[g]; i++) {
            const char *name = g == EXPRS ? tt_expr_name((TtExprKind)i) : g == STMTS ? tt_stmt_name((TtStmtKind)i)
                             : g == CONVS ? tt_conv_name((TtConvKind)i) : tt_pat_name((TtPatKind)i);
            if (seen_good[g][i] && seen_bad[g][i]) continue;
            failures++;
            printf("MISSING %s %s:%s%s\n", group[g], name, seen_good[g][i] ? "" : " no case",
                   seen_bad[g][i] ? "" : " no broken variant");
        }
    }
}

/* ---- Cases ---- */

typedef struct Case {
    const char *file, *title;
    OneCx *cx;                          /* with the declarations before it */
    char *text;                         /* `text` without the lines that begin with ~ */
    const char *variants;               /* these lines, as they stand in the file, up to `end` */
    const char *end;
} Case;

static void failed(const Case *c, const char *what, const char *detail) {
    failures++;
    printf("FAIL %s [%s] %s: %.300s\n", c->file, c->title, what, detail);
}

static char *joined(const char *a, const char *b) {
    char *t = calloc(strlen(a) + strlen(b) + 2, 1);
    if (!t) exit(2);
    strcpy(t, a);
    strcat(t, b);
    return t;
}

static bool run_good(const Case *c) {
    uint32_t before = failures;
    Result one = check_tree(c->cx, c->text);
    good_cases++;
    if (one.message) {
        failed(c, "is refused", one.message);
        return false;
    }
    note_nodes(one.file);
    const char *out = printed(c->cx, one.file), *at = difference(c->text, out);
    if (at) failed(c, "is printed otherwise, from", at);
    Result two = check_tree(c->cx, out);
    if (two.message) failed(c, "is refused after printing", two.message);
    else if (strcmp(printed(c->cx, two.file), out) != 0) failed(c, "changes when printed twice", out);
    return failures == before;
}

static void run_variant(const Case *c, char *line) {
    char *to = strstr(line, " => "), *message = to ? strstr(to, " :: ") : NULL;
    if (!message) {
        failed(c, "has a line that is no variant", line);
        return;
    }
    *to = *message = 0;
    to += 4;
    message += 4;
    const char *at = strstr(c->text, line);
    broken_cases++;
    if (!at) {
        failed(c, "does not contain", line);
        return;
    }
    char *before = copy_text(c->text, (size_t)(at - c->text)), *middle = joined(before, to);
    char *text = joined(middle, at + strlen(line));
    Result r = check_tree(c->cx, text);
    if (!r.message) {
        failed(c, "is accepted with", to);
    } else {
        note_broken(c->title, r.message);
        if (!strstr(r.message, message)) {
            failed(c, message, r.message);
            printf("     with %s\n", to);
        }
    }
    free(before);
    free(middle);
    free(text);
}

static void run_case(const Case *c) {
    if (!run_good(c)) return;            /* its variants would say the same again */
    for (const char *p = c->variants; p < c->end;) {
        const char *line = p, *stop = memchr(p, '\n', (size_t)(c->end - p));
        size_t len = stop ? (size_t)(stop - p) : (size_t)(c->end - p);
        p += len + 1;
        if (len < 2 || line[0] != '~') continue;
        char *text = copy_text(line + 2, len - 2);
        run_variant(c, text);
        free(text);
    }
}

/* ---- Damage ---- */

static uint32_t random_state = 1;
static uint32_t random_below(uint32_t n) {
    random_state = random_state * 1664525u + 1013904223u;
    return n ? (random_state >> 8) % n : 0;
}

static void damage(const Case *c, uint32_t times) {
    static const char chars[] = "(){}\"@=~:#0123 .x";
    uint32_t len = (uint32_t)strlen(c->text);
    for (uint32_t i = 0; len && i < times; i++) {
        char *text = copy_text(c->text, len);
        uint32_t at = random_below(len), how = random_below(4), from = random_below(len);
        if (how == 0) text[at] = 0;
        if (how == 1) text[at] = chars[random_below(sizeof chars - 1)];
        if (how == 2) memmove(text + at, text + at + 1, len - at);
        if (how == 3) memmove(text + at, text + from, (size_t)(len - (at > from ? at : from)) / 4);
        Result r = check_tree(c->cx, text);
        if (r.file) (void)printed(c->cx, r.file);
        free(text);
    }
}

/* ---- Files ---- */

static uint32_t damage_times = 20;

/* A new world with these declarations. */
static OneCx *enter_decls(OneCx *before, const char *path, const char *text) {
    if (before) one_test_cx_free(before);
    OneCx *cx = open_world();
    const char *why = NULL;
    if (tt_parse(cx, text, &why)) return cx;
    failures++;
    printf("FAIL %s: the declarations: %s\n", path, why ? why : "no reason");
    return cx;
}

static void run_file(const char *path) {
    char *all = read_file(path);
    OneCx *cx = NULL;
    for (char *p = strstr(all, "=== "); p;) {
        char *title = p + 4, *line = strchr(title, '\n'), *next = strstr(line, "\n=== ");
        char *end = next ? next + 1 : line + strlen(line);
        *line = 0;
        char *variants = strstr(line + 1, "\n~ ");
        if (!variants || variants > end) variants = end;
        char *text = copy_text(line + 1, (size_t)(variants - line - 1));
        if (strcmp(title, "decls") == 0 || !cx) cx = enter_decls(cx, path, text);
        else {
            Case c = {path, title, cx, text, variants, end};
            run_case(&c);
            damage(&c, damage_times);
        }
        free(text);
        p = next ? next + 1 : NULL;
    }
    if (cx) one_test_cx_free(cx);
    free(all);
}

static double micros_since(const struct timespec *from) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)(now.tv_sec - from->tv_sec) * 1e6 + (double)(now.tv_nsec - from->tv_nsec) / 1e3;
}

/* One body with `lines` statements: reading, checking and printing have to take time in proportion. */
static double micros(uint32_t lines, double *verifying) {
    Arena texts;
    arena_init(&texts, 0);
    OneText t = {&texts, NULL, 0, 0};
    one_text(&t, "main {\n");
    for (uint32_t i = 0; i < lines; i++) {
        one_text(&t, "  (let_var pat=(var ty=\"Swift.Int\" let @\"x");
        if (i) one_text(&t, "~%u", i + 1);
        one_text(&t, "\") init=(int ty=\"Swift.Int\" text=\"%u\" conf=\"Swift.Int: Swift.ExpressibleByIntegerLiteral\""
                     " init=@\"Swift.Int.init(integerLiteral:)\"#\"(Swift.Int) -> Swift.Int\" raw=\"Swift.Int\"))\n", i);
    }
    one_text(&t, "}\n");
    OneCx *cx = open_world();
    const char *why = NULL;
    struct timespec from;
    clock_gettime(CLOCK_MONOTONIC, &from);
    TtFile *file = tt_parse(cx, t.items, &why);
    double reading = micros_since(&from);
    bool ok = file && tt_verify_file(cx, file);
    *verifying = micros_since(&from) - reading;
    OneText out = {cx->arena, NULL, 0, 0};
    if (ok) tt_print_file(cx, &out, file);
    double all = micros_since(&from);
    if (!ok) {
        failures++;
        printf("FAIL speed: %s\n", why ? why : cx->refusals.count ? cx->refusals.items[0].text : "?");
    }
    one_test_cx_free(cx);
    arena_free(&texts);
    return all;
}

/* ---- Depth ---- */

/* `levels` nodes around a number, or as many blocks in each other. */
static bool read_nested(uint32_t levels, bool blocks) {
    static const char *const open[] = {"(copy ty=\"Swift.Int\" ", "(block { "}, *const shut[] = {")", " })"};
    Arena texts;
    arena_init(&texts, 0);
    OneText t = {&texts, NULL, 0, 0};
    one_text(&t, "main {\n%s", blocks ? "" : "(expr ");
    for (uint32_t i = 0; i < levels; i++) one_text(&t, "%s", open[blocks]);
    if (!blocks) one_text(&t, "(int ty=\"Swift.Int\" text=\"1\" conf=\"Swift.Int: Swift.ExpressibleByIntegerLiteral\""
                              " init=@\"Swift.Int.init(integerLiteral:)\"#\"(Swift.Int) -> Swift.Int\" raw=\"Swift.Int\")");
    for (uint32_t i = 0; i < levels; i++) one_text(&t, "%s", shut[blocks]);
    one_text(&t, "%s}\n", blocks ? "" : ")");
    OneCx *cx = open_world();
    Result r = check_tree(cx, t.items);
    if (r.file) (void)printed(cx, r.file);
    one_test_cx_free(cx);
    arena_free(&texts);
    return !r.message;
}

/* A tree that no text was: only the verifier and the printer see how deep it is. */
static bool build_nested(uint32_t levels) {
    OneCx *cx = open_world();
    const Ty *type = ty_builtin(cx, "Int64");
    TtExpr *e = tt_expr(cx, TT_E_INT, type, one_no_loc());
    e->as.lit.text = sv_from_cstr("1");
    for (uint32_t i = 0; i < levels; i++) {
        TtExpr *around = tt_expr(cx, TT_E_COPY, type, one_no_loc());
        around->as.unary = e;
        e = around;
    }
    TtStmt *s = tt_stmt(cx, TT_S_EXPR, one_no_loc());
    s->as.expr = e;
    const char *why = NULL;
    TtFile *file = tt_parse(cx, "main { }", &why);
    file->main->stmts = &s;
    file->main->stmt_count = 1;
    bool ok = tt_verify_file(cx, file);
    if (!ok && !cx->refusals.count) ok = true;      /* refused without a word: reported by the caller */
    (void)printed(cx, file);
    one_test_cx_free(cx);
    return ok;
}

static void check_depth(void) {
    bool fine = read_nested(300, false) && read_nested(300, true) && build_nested(300);
    bool ends = !read_nested(1000000, false) && !read_nested(1000000, true) && !build_nested(1000000);
    if (fine && ends) return;
    failures++;
    printf("FAIL depth: %s\n", fine ? "a million levels are taken" : "300 levels are refused");
}

/* ---- Files that no reader makes ---- */

static void refuses_file(const char *what, OneCx *cx, TtFile *file) {
    uint32_t before = cx->refusals.count;
    if (!tt_verify_file(cx, file) && cx->refusals.count > before) return;
    failures++;
    printf("FAIL a file with %s is accepted, or refused without a reason\n", what);
}

static void check_missing(void) {
    static const char text[] = "global top_level pat=(var ty=\"Swift.Int\" let @\"x\") { }\n";
    OneCx *cx = open_world();
    const char *why = NULL;
    TtFile empty = {0}, no_body = {0}, no_type = {0}, no_pattern = {0};
    TtFile *file = tt_parse(cx, text, &why);
    if (!tt_parse(cx, "", &why) || !tt_verify_file(cx, &empty) || !file || !tt_verify_file(cx, file)) {
        failures++;
        printf("FAIL a file with little in it: %s\n", why ? why : cx->refusals.count ? cx->refusals.items[0].text : "?");
    }
    *ONE_PUSH(cx->arena, &no_body.bodies) = NULL;
    *ONE_PUSH(cx->arena, &no_type.types) = NULL;
    *ONE_PUSH(cx->arena, &no_pattern.globals) = (TtGlobal){.top_level = true};
    refuses_file("a body that is missing", cx, &no_body);
    refuses_file("a type that is missing", cx, &no_type);
    refuses_file("a global without a pattern", cx, &no_pattern);
    if (file) {
        file->globals.items[0].var_count = 0;
        refuses_file("a global that does not name its variables", cx, file);
    }
    one_test_cx_free(cx);
}

/* test_tt [--damage times] [prelude files]: without files, the ones of this folder. */
int main(int argc, char **argv) {
    static const char *const usual[] = {"tests/one/prelude.swift", "tests/one/P10/expr.cases", "tests/one/P10/conv.cases",
                                        "tests/one/P10/stmt.cases", "tests/one/P10/strict.cases"};
    const char *const *files = usual;
    int count = sizeof usual / sizeof *usual, at = 1;
    if (argc > 2 && strcmp(argv[1], "--damage") == 0) {
        damage_times = (uint32_t)strtoul(argv[2], NULL, 10);
        at = 3;
    }
    if (at < argc) {
        files = (const char *const *)(argv + at);
        count = argc - at;
    }
    char *text = read_file(files[0]);
    prelude = text;
    for (int i = 1; i < count; i++) run_file(files[i]);
    require_all();
    check_depth();
    check_missing();
    double checking, small = micros(2000, &checking), large = micros(20000, &checking);
    printf("%u trees, %u broken variants, %u failures; 1000 lines take %.0f us, in a body ten times as long %.0f us, "
           "%.0f of them for the verifier\n",
           good_cases, broken_cases, failures, small / 2, large / 20, checking / 20);
    if (large / 20 > small / 2 * 4) {
        printf("FAIL the time is not in proportion to the length\n");
        failures++;
    }
    free(text);
    return failures ? 1 : 0;
}
