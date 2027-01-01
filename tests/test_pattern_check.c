/*
 * Tests of pattern_check.c. Jobs are written as text, one item per line, words separated by blanks:
 *   type ID other|bool | type ID optional ID | type ID tuple N (LABEL ID)*
 *   type ID enum OPEN ANY_RAW N (NAME UNAVAILABLE N (LABEL ID)*)*
 *   name ID TEXT                  the name for messages
 *   casts ID ID                   a cast from the first to the second type always works
 *   job switch|if|for|catch ID SWIFT6 LINE COL
 *   clause LINE COL PATTERN_COL FLAGS PATTERN     flags: d default, u unknown, w where, - none
 *   end                           check the job and print its messages
 * A pattern: _ ID | b ID 0|1 | t ID N PATTERN* | c ID CASE N PATTERN* | e ID LITERAL | i ID CAST_ID PATTERN
 *   | q ID PATTERN     (`p?`)
 * LABEL `-` is none; LITERAL `?` is no literal. IDs are below MAX_TYPES.
 * With a file name as argument the jobs in it are run, for pattern_check_diff.py.
 */
#include "pattern.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define MAX_TYPES 4096

typedef struct Type {
    PmTypeInfo info;
    char *name;
    uint32_t casts[64];
    uint32_t cast_count;
} Type;

typedef struct World {
    Arena arena;
    Type *types;
    const char *at;
    bool no_cast_info;
} World;

typedef struct Out {
    char *data;
    size_t len, cap;
} Out;

static int failures;

__attribute__((format(printf, 2, 3))) static void put(Out *out, const char *fmt, ...) {
    va_list args, again;
    va_start(args, fmt);
    va_copy(again, args);
    size_t need = (size_t)vsnprintf(NULL, 0, fmt, args) + 1;
    if (out->len + need > out->cap) {
        out->cap = (out->len + need) * 2;
        out->data = realloc(out->data, out->cap);
        if (!out->data) abort();
    }
    vsnprintf(out->data + out->len, need, fmt, again);
    out->len += need - 1;
    va_end(args);
    va_end(again);
}

/* ---- Reading ---- */

static void bad_input(const World *w) {
    fprintf(stderr, "bad test input at: %.60s\n", w->at);
    exit(2);
}

static StrView word(World *w) {
    while (*w->at == ' ' || *w->at == '\n') w->at++;
    const char *start = w->at;
    while (*w->at && *w->at != ' ' && *w->at != '\n') w->at++;
    return sv_make(start, (uint32_t)(w->at - start));
}

static uint32_t number(World *w) {
    StrView text = word(w);
    uint32_t value = 0;
    if (!text.len) bad_input(w);
    for (uint32_t i = 0; i < text.len; i++) {
        if (text.ptr[i] < '0' || text.ptr[i] > '9') bad_input(w);
        value = value * 10 + (uint32_t)(text.ptr[i] - '0');
    }
    return value;
}

static Type *type_ref(World *w) {
    uint32_t id = number(w);
    if (id >= MAX_TYPES) bad_input(w);
    return &w->types[id];
}

static PmElem *read_elems(World *w, uint32_t count) {
    PmElem *elems = ARENA_ALLOC_N(&w->arena, PmElem, count);
    for (uint32_t i = 0; i < count; i++) {
        StrView label = word(w);
        if (!sv_eq_cstr(label, "-")) elems[i].label = label;
        elems[i].type = type_ref(w);
    }
    return elems;
}

static void read_type(World *w) {
    PmTypeInfo *info = &type_ref(w)->info;
    StrView shape = word(w);
    if (sv_eq_cstr(shape, "bool")) {
        info->shape = PM_SHAPE_BOOL;
    } else if (sv_eq_cstr(shape, "optional")) {
        info->shape = PM_SHAPE_OPTIONAL;
        info->wrapped = type_ref(w);
    } else if (sv_eq_cstr(shape, "tuple")) {
        info->shape = PM_SHAPE_TUPLE;
        info->elem_count = number(w);
        info->elems = read_elems(w, info->elem_count);
    } else if (sv_eq_cstr(shape, "enum")) {
        info->shape = PM_SHAPE_ENUM;
        info->open = number(w) != 0;
        info->any_raw = number(w) != 0;
        info->case_count = number(w);
        PmCase *cases = ARENA_ALLOC_N(&w->arena, PmCase, info->case_count);
        for (uint32_t i = 0; i < info->case_count; i++) {
            cases[i].name = word(w);
            cases[i].unavailable = number(w) != 0;
            cases[i].payload_count = number(w);
            cases[i].payload = read_elems(w, cases[i].payload_count);
        }
        info->cases = cases;
    } else if (!sv_eq_cstr(shape, "other")) {
        bad_input(w);
    }
}

static void read_name(World *w) {
    Type *type = type_ref(w);
    while (*w->at == ' ') w->at++;
    size_t len = strcspn(w->at, "\n");
    type->name = arena_copy_bytes(&w->arena, w->at, len);
    w->at += len;
}

static const AstExpr *read_literal(World *w) {
    StrView text = word(w);
    AstExpr *expr = ARENA_ALLOC(&w->arena, AstExpr);
    AstExpr *whole = expr;
    if (text.len > 1 && text.ptr[0] == '-') {
        whole = ARENA_ALLOC(&w->arena, AstExpr);
        whole->kind = EXPR_PREFIX;
        whole->as.op_expr.op = sv_from_cstr("-");
        whole->as.op_expr.rhs = expr;
        text = sv_make(text.ptr + 1, text.len - 1);
    }
    bool hex = sv_starts_with_cstr(text, "0x");
    bool is_float = false;
    for (uint32_t i = 0; i < text.len; i++) {
        is_float |= text.ptr[i] == '.' || text.ptr[i] == 'p' || (!hex && text.ptr[i] == 'e');
    }
    if (text.ptr[0] == '"' || text.ptr[0] == '#') expr->kind = EXPR_STRING;
    else if (text.ptr[0] < '0' || text.ptr[0] > '9') expr->kind = EXPR_IDENT;
    else expr->kind = is_float ? EXPR_FLOAT : EXPR_INT;
    if (expr->kind != EXPR_IDENT) expr->as.lit = text;
    return whole;
}

static AstPatternKind ast_kind(char kind) {
    return kind == 'e' ? PAT_EXPR : kind == 'q' ? PAT_OPTIONAL : kind == 'c' ? PAT_ENUM_CASE : PAT_WILDCARD;
}

static PmPat *read_pattern(World *w, PmJob *job) {
    StrView kind = word(w);
    PmPat *pat = ARENA_ALLOC(&w->arena, PmPat);
    AstPattern *ast = ARENA_ALLOC(&w->arena, AstPattern);
    if (kind.len != 1) bad_input(w);
    ast->kind = ast_kind(kind.ptr[0]);
    pat->ast = ast;
    pat->type = type_ref(w);
    switch (kind.ptr[0]) {
        case '_': return pat;
        case 'b':
            pat->kind = PM_PAT_BOOL;
            pat->case_index = number(w);
            return pat;
        case 'e':
            pat->kind = PM_PAT_EXPR;
            pat->expr = read_literal(w);
            pat->test_id = job->next_test++;
            return pat;
        case 'i':
            pat->kind = PM_PAT_IS;
            pat->cast_type = type_ref(w);
            pat->test_id = job->next_test++;
            pat->sub_count = 1;
            break;
        case 't':
            pat->kind = PM_PAT_TUPLE;
            pat->sub_count = number(w);
            break;
        case 'q':
            pat->kind = PM_PAT_CASE;
            pat->case_index = 1;
            pat->sub_count = 1;
            break;
        case 'c':
            pat->kind = PM_PAT_CASE;
            pat->case_index = number(w);
            pat->sub_count = number(w);
            break;
        default: bad_input(w);
    }
    pat->subs = ARENA_ALLOC_N(&w->arena, PmPat *, pat->sub_count);
    for (uint32_t i = 0; i < pat->sub_count; i++) pat->subs[i] = read_pattern(w, job);
    return pat;
}

static void read_clause(World *w, PmJob *job) {
    PmClause *clause = pm_add_clause(job);
    SrcLoc loc = {0};
    clause->loc.line = loc.line = number(w);
    clause->loc.col = number(w);
    loc.col = number(w);
    StrView flags = word(w);
    for (uint32_t i = 0; i < flags.len; i++) {
        if (flags.ptr[i] == 'd') clause->is_default = true;
        if (flags.ptr[i] == 'u') clause->is_unknown = true;
        if (flags.ptr[i] == 'w') clause->where = ARENA_ALLOC(&w->arena, AstExpr);
    }
    if (job->clause_count > 1) {
        const PmClause *last = clause - 1;
        bool same = last->loc.line == clause->loc.line && last->loc.col == clause->loc.col;
        clause->body = last->body + !same;
        clause->pattern = same ? last->pattern + 1 : 0;
    }
    clause->pat = read_pattern(w, job);
    AstPattern *ast = ARENA_ALLOC(&w->arena, AstPattern);
    ast->kind = clause->pat->ast->kind;
    ast->loc = loc;
    clause->pat->ast = ast;
}

/* ---- Types for the module ---- */

static bool type_info(void *user, PmType type, PmTypeInfo *out) {
    (void)user;
    *out = ((const Type *)type)->info;
    return true;
}

static bool type_same(void *user, PmType a, PmType b) {
    (void)user;
    return a == b;
}

static const char *type_name(void *user, PmType type) {
    (void)user;
    return ((const Type *)type)->name;
}

static bool type_casts(void *user, PmType from, PmType to) {
    const World *w = user;
    const Type *type = from;
    for (uint32_t i = 0; i < type->cast_count; i++) {
        if (&w->types[type->casts[i]] == (const Type *)to) return true;
    }
    return false;
}

/* ---- Running ---- */

static void print_result(const PmJob *job, bool ok, Out *out) {
    bool has_error = job->error != NULL;
    for (size_t i = 0; i < job->diag_count; i++) {
        const PmDiag *diag = &job->diags[i];
        has_error |= diag->is_error;
        put(out, "%s%u:%u: %s: %s\n", diag->is_late ? "late " : "", diag->loc.line, diag->loc.col,
            diag->is_error ? "error" : diag->is_note ? "note" : "warning", diag->message);
    }
    if (job->error) put(out, "refused: %s\n", job->error);
    if (ok == has_error) put(out, "wrong result of pm_check\n");
    if (job->form != PM_FORM_SWITCH) put(out, "%s\n", job->exhaustive ? "exhaustive" : "not exhaustive");
}

static void run_text(const char *text, Out *out, bool no_cast_info) {
    World w = {.at = text, .no_cast_info = no_cast_info};
    arena_init(&w.arena, 0);
    w.types = calloc(MAX_TYPES, sizeof(Type));
    if (!w.types) abort();
    PmTypes types = {.user = &w, .info = type_info, .same = type_same, .name = type_name,
                     .always_casts = no_cast_info ? NULL : type_casts};
    PmJob job = {0};
    for (StrView item = word(&w); item.len; item = word(&w)) {
        if (sv_eq_cstr(item, "type")) {
            read_type(&w);
        } else if (sv_eq_cstr(item, "name")) {
            read_name(&w);
        } else if (sv_eq_cstr(item, "casts")) {
            Type *from = type_ref(&w);
            if (from->cast_count == 64) bad_input(&w);
            from->casts[from->cast_count++] = number(&w);
        } else if (sv_eq_cstr(item, "job")) {
            StrView form = word(&w);
            pm_job_init(&job, &w.arena, &types,
                        sv_eq_cstr(form, "switch") ? PM_FORM_SWITCH
                        : sv_eq_cstr(form, "if")   ? PM_FORM_CONDITION
                        : sv_eq_cstr(form, "for")  ? PM_FORM_FOR_CASE
                                                   : PM_FORM_CATCH,
                        type_ref(&w));
            job.swift6 = number(&w) != 0;
            job.loc.line = number(&w);
            job.loc.col = number(&w);
        } else if (sv_eq_cstr(item, "clause")) {
            read_clause(&w, &job);
        } else if (sv_eq_cstr(item, "end")) {
            bool ok = pm_check(&job);
            print_result(&job, ok, out);
        } else {
            bad_input(&w);
        }
    }
    free(w.types);
    arena_free(&w.arena);
}

/* ---- Cases; the expected text is what the stock compiler printed ---- */

/* 0 Int, 1 Bool, 2 enum E, 3 E?, 4 (E, Bool), 5 enum with payloads, 6 an open enum, 7 class C, 8 class D: C,
   9 D?, 10 empty enum, 11 enum with a payload without values, 12 enum with an unavailable case, 13 (),
   14 (Bool, Bool), 15 @objc enum, 16 (a: Int, b: Int), 17 Int?, 18 (open, Bool), 19 (E, E), 20 (empty, Int),
   21 recursive enum, 22 open?, 23 Any */
static const char prelude[] =
    "type 0 other\ntype 1 bool\ntype 2 enum 0 0 3 p 0 0 q 0 0 r 0 0\ntype 3 optional 2\ntype 4 tuple 2 - 2 - 1\n"
    "type 5 enum 0 0 5 a 0 0 b 0 1 - 0 c 0 2 x 0 y 1 t 0 1 - 14 u 0 1 - 13\n"
    "type 6 enum 1 0 2 m 0 0 n 0 0\nname 6 Lib.Mode\ntype 7 other\ntype 8 other\ncasts 8 7\ntype 9 optional 8\n"
    "type 10 enum 0 0 0\ntype 11 enum 0 0 3 a 0 1 - 10 b 0 0 c 0 2 - 0 - 10\n"
    "type 12 enum 0 0 3 a 0 0 b 1 0 c 0 0\ntype 13 tuple 0\ntype 14 tuple 2 - 1 - 1\n"
    "type 15 enum 0 1 2 p 0 0 q 0 0\ntype 16 tuple 2 a 0 b 0\ntype 17 optional 0\ntype 18 tuple 2 - 6 - 1\n"
    "name 18 (Lib.Mode, Bool)\ntype 19 tuple 2 - 2 - 2\ntype 20 tuple 2 - 10 - 0\n"
    "type 21 enum 0 0 2 leaf 0 0 node 0 2 - 21 - 21\ntype 22 optional 6\nname 22 Lib.Mode?\ntype 23 other\n";

#define ERROR "1:1: error: switch must be exhaustive\n"
#define WARNING "1:1: warning: switch must be exhaustive\n"
#define MISSING(text) "1:1: note: add missing case: '" text "'\n"
#define SEVERAL "1:1: note: add missing cases\n"
#define ADD_DEFAULT "1:1: note: add a default clause\n"
#define REDUNDANT(at) at ": warning: case is already handled by previous patterns; consider removing it\n"
#define SAME_LITERAL(at, first)                                                                                  \
    at ": warning: literal value is already handled by previous pattern; consider removing it\n" first           \
       ": note: first occurrence of identical literal pattern is here\n"
#define NO_DEFAULT(at) "late " at ": warning: default will never be executed\n"
#define NO_RUN(at) "late " at ": warning: case will never be executed\n"

static const struct {
    const char *name, *job, *expected;
} cases[] = {
    {"empty body lists all cases", "job switch 5 0 1 1\n",
     ERROR MISSING(".a") MISSING(".b(_)") MISSING(".c(x: let x, y: let y)") MISSING(".t((_, _))") MISSING(".u()") SEVERAL},
    {"empty body, no cases to list", "job switch 0 0 1 1\n",
     "1:1: error: 'switch' statement body must have at least one 'case' or 'default' block; add a default case\n"},
    {"one missing case", "job switch 2 0 1 1\nclause 2 1 6 - c 2 0 0\nclause 3 1 6 - c 2 1 0\n", ERROR MISSING(".r")},
    {"other type", "job switch 0 0 1 1\nclause 2 1 6 - e 0 1\n", ERROR ADD_DEFAULT},
    {"Bool", "job switch 1 0 1 1\nclause 2 1 6 - b 1 1\n", ERROR MISSING("false")},
    {"Optional", "job switch 3 0 1 1\nclause 2 1 6 - c 3 1 1 c 2 0 0\n",
     ERROR MISSING(".none") MISSING(".some(.q)") MISSING(".some(.r)") SEVERAL},
    {"tuple", "job switch 4 0 1 1\nclause 2 1 6 - t 4 2 c 2 0 0 b 1 1\nclause 3 1 6 - t 4 2 _ 2 b 1 0\n",
     ERROR MISSING("(.q, true)") MISSING("(.r, true)") SEVERAL},
    {"first part changes fastest",
     "job switch 19 0 1 1\nclause 2 1 6 - t 19 2 c 2 0 0 _ 2\nclause 3 1 6 - t 19 2 _ 2 c 2 0 0\n",
     ERROR MISSING("(.q, .q)") MISSING("(.r, .q)") MISSING("(.q, .r)") MISSING("(.r, .r)") SEVERAL},
    {"labels of a tuple", "job switch 16 0 1 1\nclause 2 1 6 - t 16 2 e 0 1 _ 0\n", ERROR MISSING("(let a, let b)")},
    {"labels of a case", "job switch 5 0 1 1\nclause 2 1 6 - c 5 2 2 _ 0 b 1 1\nclause 3 1 6 - c 5 0 0\n"
     "clause 4 1 6 - c 5 1 1 _ 0\nclause 5 1 6 - c 5 3 1 t 14 2 b 1 1 _ 1\nclause 6 1 6 - c 5 4 1 t 13 0\n",
     ERROR MISSING(".c(x: let x, y: false)") MISSING(".t((false, _))") SEVERAL},
    {"recursive enum", "job switch 21 0 1 1\nclause 2 1 6 - c 21 0 0\nclause 3 1 6 - c 21 1 2 c 21 0 0 c 21 0 0\n",
     ERROR MISSING(".node(.node(_, _), _)") MISSING(".node(_, .node(_, _))") SEVERAL},
    {"Void", "job switch 13 0 1 1\nclause 2 1 6 w t 13 0\n", ERROR MISSING("")},
    {"where does not cover", "job switch 1 0 1 1\nclause 2 1 6 w b 1 1\nclause 3 1 6 - b 1 0\n", ERROR MISSING("true")},
    {"empty enum", "job switch 10 0 1 1\n", ""},
    {"tuple with an empty enum", "job switch 20 0 1 1\nclause 2 1 6 - t 20 2 _ 10 e 0 3\n", ""},
    {"payload without values", "job switch 11 0 1 1\nclause 2 1 6 - c 11 1 0\n", ""},
    {"unavailable case", "job switch 12 0 1 1\nclause 2 1 6 - c 12 0 0\nclause 3 1 6 - c 12 2 0\n", ""},
    {"repeated case", "job switch 2 0 1 1\nclause 2 1 6 - c 2 0 0\nclause 3 1 6 - c 2 0 0\nclause 4 1 1 d _ 2\n",
     REDUNDANT("3:6")},
    {"repeated literals", "job switch 0 0 1 1\nclause 2 1 6 - e 0 0x1F\nclause 3 1 6 - e 0 3_1\nclause 4 1 6 - e 0 -31\n"
     "clause 5 1 6 w e 0 31\nclause 6 1 6 - e 0 0o37\nclause 7 1 6 - e 0 ?\nclause 8 1 6 - e 0 ?\nclause 9 1 1 d _ 0\n",
     SAME_LITERAL("3:6", "2:6") SAME_LITERAL("6:6", "2:6")},
    {"repeated floats", "job switch 0 0 1 1\nclause 2 1 6 - e 0 0x1p3\nclause 3 1 6 - e 0 8.0\nclause 4 1 6 - e 0 8\n"
     "clause 5 1 6 - e 0 80e-1\nclause 6 1 6 - e 0 0.0\nclause 7 1 6 - e 0 -0.0\nclause 8 1 6 - e 0 1e5000\n"
     "clause 9 1 6 - e 0 1e5001\nclause 10 1 1 d _ 0\n",
     SAME_LITERAL("3:6", "2:6") SAME_LITERAL("5:6", "2:6") SAME_LITERAL("9:6", "8:6")},
    {"repeated strings", "job switch 0 0 1 1\nclause 2 1 6 - e 0 \"a\\u{41}\"\nclause 3 1 6 - e 0 \"aA\"\n"
     "clause 4 1 6 - e 0 #\"a\\n\"#\nclause 5 1 6 - e 0 \"a\\\\n\"\nclause 6 1 6 - e 0 \"a\\n\"\nclause 7 1 1 d _ 0\n",
     SAME_LITERAL("3:6", "2:6") SAME_LITERAL("5:6", "4:6")},
    {"whole tuple after its parts", "type 30 optional 14\njob switch 30 0 1 1\nclause 2 1 6 - c 30 1 1 t 14 2 _ 1 _ 1\n"
     "clause 3 1 6 - c 30 1 1 _ 14\nclause 4 1 6 - q 30 _ 14\nclause 5 1 6 - c 30 0 0\n", REDUNDANT("4:6")},
    {"larger missing case replaces smaller ones", "job switch 5 0 1 1\nclause 2 1 6 - c 5 2 2 _ 0 b 1 1\n",
     ERROR MISSING(".a") MISSING(".b(_)") MISSING(".c(x: let x, y: false)") MISSING(".t((_, _))") MISSING(".u()") SEVERAL},
    {"cast to a superclass", "job switch 8 0 1 1\nclause 2 1 6 - i 8 7 _ 7\n", ""},
    {"cast to a subclass", "job switch 7 0 1 1\nclause 2 1 6 - i 7 8 _ 8\n", ERROR ADD_DEFAULT},
    {"cast to the same type", "job switch 1 0 1 1\nclause 2 1 6 - i 1 1 _ 1\nclause 3 1 6 - b 1 1\n", REDUNDANT("3:6")},
    {"cast looks through Optional", "job switch 9 0 1 1\nclause 2 1 6 - c 9 0 0\nclause 3 1 6 - i 9 7 _ 7\n", ""},
    {"cast before nil", "job switch 9 0 1 1\nclause 2 1 6 - i 9 7 _ 7\nclause 3 1 6 - c 9 0 0\n",
     REDUNDANT("3:6") ERROR MISSING(".none") MISSING(".some(_)") SEVERAL},
    {"open enum", "job switch 6 0 1 1\nclause 2 1 6 - c 6 0 0\nclause 3 1 6 - c 6 1 0\n",
     "1:1: warning: switch covers known cases, but 'Lib.Mode' may have additional unknown values, possibly added in "
     "future versions; this is an error in the Swift 6 language mode\n"
     "1:1: note: handle unknown values using \"@unknown default\"\n"},
    {"open enum in Swift 6", "job switch 18 1 1 1\nclause 2 1 6 - t 18 2 c 6 0 0 _ 1\nclause 3 1 6 - t 18 2 c 6 1 0 _ 1\n",
     "1:1: error: switch covers known cases, but '(Lib.Mode, Bool)' may have additional unknown values\n"
     MISSING("(_, _)")},
    {"open enum, case missing", "job switch 6 0 1 1\nclause 2 1 6 - c 6 0 0\n",
     ERROR MISSING(".n") "1:1: note: handle unknown values using \"@unknown default\"\n" SEVERAL},
    {"@unknown default", "job switch 6 0 1 1\nclause 2 1 6 - c 6 0 0\nclause 3 10 10 du _ 6\n", WARNING MISSING(".n")},
    {"@unknown default covers", "job switch 22 0 1 1\nclause 2 1 6 - c 22 0 0\nclause 3 1 6 - c 22 1 1 c 6 0 0\n"
     "clause 4 1 6 - c 22 1 1 c 6 1 0\nclause 5 10 10 du _ 22\n", ""},
    {"@unknown default for other types", "job switch 0 0 1 1\nclause 2 10 10 du _ 0\n",
     ERROR "2:10: note: remove '@unknown' to handle remaining values\n"},
    {"default never runs", "job switch 2 0 1 1\nclause 2 1 6 - c 2 0 0\nclause 2 1 9 - c 2 1 0\nclause 3 1 6 - c 2 2 0\n"
     "clause 4 1 1 d _ 2\n", NO_DEFAULT("4:1")},
    {"default after a literal in a case", "job switch 17 0 1 1\nclause 2 1 6 - c 17 1 1 _ 0\nclause 3 1 6 - c 17 1 1 e 0 3\n"
     "clause 4 1 6 - c 17 0 0\nclause 5 1 1 d _ 17\n", ""},
    {"literal never runs", "job switch 0 0 1 1\nclause 2 1 6 - e 0 1\nclause 3 1 6 - _ 0\nclause 4 1 6 - e 0 2\n"
     "clause 5 1 1 d _ 0\n", NO_RUN("4:1")},
    {"two patterns of a case never run", "job switch 0 0 1 1\nclause 2 1 6 - _ 0\nclause 3 1 6 w _ 0\nclause 3 1 20 - _ 0\n"
     "clause 3 1 23 - e 0 1\n", REDUNDANT("3:20") NO_RUN("3:1") NO_RUN("3:1")},
    {"default of an enum of C", "job switch 15 0 1 1\nclause 2 1 6 - c 15 0 0\nclause 3 1 6 - c 15 1 0\nclause 4 1 1 d _ 15\n",
     ""},
    {"catch", "job catch 23 0 1 1\nclause 2 1 7 - i 23 2 c 2 0 0\nclause 3 1 7 - i 23 2 c 2 0 0\nclause 4 1 1 d _ 23\n",
     NO_RUN("3:1") "exhaustive\n"},
    {"catch that rethrows", "job catch 23 0 1 1\nclause 2 1 7 - i 23 2 _ 2\nclause 3 1 7 w _ 23\n", "not exhaustive\n"},
    {"catch after catch", "job catch 23 0 1 1\nclause 2 1 1 d _ 23\nclause 3 1 1 d _ 23\nclause 4 1 1 d _ 23\n",
     NO_RUN("3:1") NO_RUN("4:1") "exhaustive\n"},
    {"catch lists all cases", "job catch 2 0 1 1\nclause 2 1 7 - c 2 0 0\nclause 3 1 7 - c 2 1 0\nclause 4 1 7 - c 2 2 0\n",
     "not exhaustive\n"},
    {"if case", "job if 4 0 1 1\nclause 2 1 7 - t 4 2 _ 2 _ 1\n", "exhaustive\n"},
    {"if case that may fail", "job if 4 0 1 1\nclause 2 1 7 - t 4 2 _ 2 b 1 1\n", "not exhaustive\n"},
};

static void expect(const char *name, const char *expected, Out *out) {
    if (!out->data) put(out, "%s", "");
    if (strcmp(out->data, expected) != 0) {
        failures++;
        printf("FAIL %s\nexpected:\n%sgot:\n%s", name, expected, out->data);
    }
    out->len = 0;
    out->data[0] = '\0';
}

static void test_cases(Out *out) {
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        Out text = {0};
        put(&text, "%s%send\n", prelude, cases[i].job);
        run_text(text.data, out, false);
        expect(cases[i].name, cases[i].expected, out);
        free(text.data);
    }
}

static void test_unknown_cast(Out *out) {
    Out text = {0};
    put(&text, "%sjob switch 8 0 1 1\nclause 2 1 6 - i 8 7 _ 7\nend\n", prelude);
    run_text(text.data, out, true);
    expect("cast of unknown result", "refused: it is not known whether a cast in the switch always works\n", out);
    text.len = 0;
    put(&text, "%sjob switch 8 0 1 1\nclause 2 1 6 - i 8 7 _ 7\nclause 3 1 1 d _ 8\nend\n", prelude);
    run_text(text.data, out, true);
    expect("cast of unknown result with default", "", out);
    free(text.data);
}

/* A tuple of six values: Bool (type 1) or an enum with ten cases (type 0). */
static void put_six(Out *text, bool is_bool) {
    put(text, "type 1 bool\ntype 0 enum 0 0 10");
    for (int i = 0; i < 10; i++) put(text, " c%d 0 0", i);
    put(text, "\ntype 2 tuple 6");
    for (int i = 0; i < 6; i++) put(text, " - %d", is_bool);
    put(text, "\njob switch 2 0 1 1\n");
}

/* `expected`: text that must be in the result; empty if there must be none. */
static void run_timed(const char *name, Out *text, const char *expected, Out *out) {
    put(text, "end\n");
    clock_t start = clock();
    run_text(text->data, out, false);
    double seconds = (double)(clock() - start) / CLOCKS_PER_SEC;
    if (!out->data) put(out, "%s", "");
    if (!strstr(out->data, expected) || (!*expected && out->len)) {
        failures++;
        printf("FAIL %s\ngot:\n%.500s", name, out->data);
    }
    printf("%s: %.3f s\n", name, seconds);
    if (seconds > 10) {
        failures++;
        printf("FAIL %s takes too long\n", name);
    }
    out->len = text->len = 0;
    out->data[0] = '\0';
}

static void test_big(Out *out) {
    Out text = {0};
    put_six(&text, true);
    for (int row = 0; row < 64; row++) {
        put(&text, "clause %d 1 6 - t 2 6", row + 2);
        for (int i = 0; i < 6; i++) put(&text, " b 1 %d", row >> i & 1);
        put(&text, "\n");
    }
    run_timed("six Bools, all 64 rows", &text, "", out);

    put_six(&text, false);
    for (int row = 0; row < 10; row++) {
        put(&text, "clause %d 1 6 - t 2 6", row + 2);
        for (int i = 0; i < 6; i++) put(&text, " c 0 %d 0", row);
        put(&text, "\n");
    }
    run_timed("six enums, diagonal", &text, "1:1: error: ", out);

    put_six(&text, false);
    srand(7);
    for (int row = 0; row < 400; row++) {
        put(&text, "clause %d 1 6 - t 2 6", row + 2);
        for (int i = 0; i < 6; i++) {
            if (rand() % 3) put(&text, " c 0 %d 0", rand() % 10);
            else put(&text, " _ 0");
        }
        put(&text, "\n");
    }
    run_timed("six enums, 400 random rows", &text, "1:1: error: ", out);

    put_six(&text, false);
    for (int i = 0; i < 6; i++) {
        put(&text, "clause %d 1 6 - t 2 6", i + 2);
        for (int j = 0; j < 6; j++) put(&text, i == j ? " c 0 0 0" : " _ 0");
        put(&text, "\n");
    }
    run_timed("six enums, too many missing cases to list", &text, ERROR SEVERAL, out);
    free(text.data);
}

/* Optionals in Optionals: `x????`. */
static void test_deep(Out *out, int depth, const char *expected) {
    Out text = {0};
    put(&text, "type 0 bool\n");
    for (int i = 1; i <= depth; i++) put(&text, "type %d optional %d\n", i, i - 1);
    put(&text, "job switch %d 0 1 1\nclause 2 1 6 -", depth);
    for (int i = depth; i > 0; i--) put(&text, " c %d 1 1", i);
    put(&text, " b 0 1\nclause 3 1 1 d _ %d\nend\n", depth);
    run_text(text.data, out, false);
    expect("deep nesting", expected, out);
    free(text.data);
}

static char *read_file(const char *path) {
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    Out text = {0};
    char buffer[8192];
    size_t got;
    while ((got = fread(buffer, 1, sizeof(buffer), file)) > 0) put(&text, "%.*s", (int)got, buffer);
    fclose(file);
    return text.data;
}

int main(int argc, char **argv) {
    Out out = {0};
    if (argc > 1) {
        char *text = read_file(argv[1]);
        if (!text) return 2;
        run_text(text, &out, false);
        if (out.data) fputs(out.data, stdout);
        free(text);
        free(out.data);
        return 0;
    }
    test_cases(&out);
    test_unknown_cast(&out);
    test_big(&out);
    test_deep(&out, 400, "");
    test_deep(&out, 3000, "refused: patterns or types are nested too deeply\n");
    free(out.data);
    if (failures) printf("%d failures\n", failures);
    else printf("all pattern check tests passed\n");
    return failures != 0;
}
