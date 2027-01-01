/* Operators and calls chosen among the declarations of an SDK image, against answers of the stock compiler
 * in tests/checker_image. For each program X.swift:
 *     X.expected     the type of every global variable, or the lines that must have an error
 *     X.operators    line:column of an operator and the declaration that it refers to
 *     X.module       the source of a module `Other` that it imports
 *     X.calls        line:column of a called name, its type arguments, and "opened" where one of them is
 *                    the type of a box whose value is passed on with its own type
 *
 *     test_ext_typecheck_image_ops <image> [folder] [-v] */
#define _POSIX_C_SOURCE 200809L

#include "../compiler/parser.h"
#include "../compiler/typecheck_image.h"

#include <stdlib.h>
#include <string.h>

static unsigned checks, failures;
static bool verbose;

static void expect(const char *program, const char *where, const char *want, const char *have) {
    ++checks;
    if (!strcmp(want, have)) {
        if (verbose) printf("ok   %s %s: %s\n", program, where, have);
        return;
    }
    ++failures;
    printf("FAIL %s %s: want %s, have %s\n", program, where, want, have);
}

static char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    (void)fseek(f, 0, SEEK_END);
    long size = ftell(f);
    rewind(f);
    char *text = size < 0 ? NULL : malloc((size_t)size + 1u);
    if (!text || fread(text, 1, (size_t)size, f) != (size_t)size) abort();
    text[size] = '\0';
    (void)fclose(f);
    return text;
}

static char *next_line(char **at) {
    char *line = *at;
    if (!*line) return NULL;
    char *end = strchr(line, '\n');
    if (end) *end = '\0';
    *at = end ? end + 1 : line + strlen(line);
    return line;
}

typedef struct Program {
    const char *folder, *name;
    Arena arena;
    char *source, *other;
    const SourceFile *file, *module;
    TcContext *ctx;
} Program;

static char *read_part(const Program *p, const char *extension) {
    char path[512];
    (void)snprintf(path, sizeof(path), "%s/%s.%s", p->folder, p->name, extension);
    return read_file(path);
}

static bool open_program(Program *p, SdkImage *image, const char *folder, const char *name) {
    memset(p, 0, sizeof(*p));
    p->folder = folder;
    p->name = name;
    p->source = read_part(p, "swift");
    if (!p->source) {
        fprintf(stderr, "no program %s in %s\n", name, folder);
        return false;
    }
    arena_init(&p->arena, 65536);
    ParseResult parsed = {0}, also = {.ok = true};
    p->file = parse_source_file(&p->arena, p->source, strlen(p->source), &parsed);
    p->other = read_part(p, "module");
    if (p->other) p->module = parse_source_file(&p->arena, p->other, strlen(p->other), &also);
    if (!p->file || !parsed.ok || !also.ok) {
        fprintf(stderr, "%s does not parse\n", name);
        arena_free(&p->arena);
        free(p->source);
        free(p->other);
        return false;
    }
    TcOptions options = {.image = image, .max_errors = 100000, .module_name = "Whole"};
    p->ctx = tc_create(&options);
    TcSourceModule other = {.name = sv_from_cstr("Other"), .files = &p->module, .file_count = 1};
    if (p->module && !tc_add_source_module(p->ctx, &other)) abort();
    TcResult result = {0};
    (void)tc_check_files(p->ctx, &p->file, 1, &result);
    tc_find_facts(p->ctx, &p->file, 1);
    return true;
}

static void close_program(Program *p) {
    tc_destroy(p->ctx);
    arena_free(&p->arena);
    free(p->source);
    free(p->other);
}

/* ---- Types of the variables, and lines with an error ---- */

static void check_types(Program *p, char *answers) {
    for (char *line; (line = next_line(&answers));) {
        char *type = strchr(line, ' ');
        if (!type) continue;
        *type++ = '\0';
        TcType *t = tc_lookup_global_type(p->ctx, line);
        expect(p->name, line, type, t ? tc_ty_str(p->ctx, t) : "nothing");
    }
}

static bool has_error(const TcContext *ctx, uint32_t line) {
    const TcDiag *d;
    for (uint32_t i = 0; (d = tc_diag_at(ctx, i)); ++i)
        if (d->severity == TC_DIAG_ERROR && d->line == line) return true;
    return false;
}

static void check_errors(Program *p, char *answers) {
    uint32_t lines = 1;
    for (const char *at = p->source; *at; ++at) lines += *at == '\n';
    bool *wrong = calloc((size_t)lines + 1u, sizeof(*wrong));
    if (!wrong) abort();
    for (char *line; answers && (line = next_line(&answers));) {
        unsigned long n = strtoul(line, NULL, 10);
        if (n && n <= lines) wrong[n] = true;
    }
    for (uint32_t i = 1; i <= lines; ++i) {
        char where[32];
        (void)snprintf(where, sizeof(where), "line %u", i);
        expect(p->name, where, wrong[i] ? "an error" : "no error", has_error(p->ctx, i) ? "an error" : "no error");
    }
    free(wrong);
}

/* ---- The declaration of every operator ---- */

typedef struct Search {
    uint32_t line, col;
    const AstExpr *found;
} Search;

static bool look_at(void *data, const AstExpr *e) {
    Search *s = data;
    bool is_op = e->kind == EXPR_BINARY || e->kind == EXPR_ASSIGN || e->kind == EXPR_PREFIX ||
                 e->kind == EXPR_POSTFIX;
    if (is_op && e->loc.line == s->line && e->loc.col == s->col) s->found = e;
    return true;
}

static void describe(Program *p, const AstExpr *e, char *out, size_t size) {
    const TcDeclRef *ref = e ? tc_expr_decl(p->ctx, e) : NULL;
    if (!ref || ref->kind == TC_REF_NONE) {
        (void)snprintf(out, size, "%s", e ? "no declaration" : "no operator here");
        return;
    }
    bool library = ref->origin == TC_ORIGIN_IMAGE, extension = false;
    if (library) {
        SdkDecl d, around;
        if (sdk_decl(p->ctx->opts.image, sdk_decl_of_ast(p->ctx->opts.image, ref->declaration), &d) &&
            d.parent != SDK_NONE && sdk_decl(p->ctx->opts.image, d.parent, &around))
            extension = around.kind == DECL_EXTENSION;
    }
    int n = snprintf(out, size, "%s.%.*s%s%s%.*s", library ? "Swift" : "own", (int)ref->owner_name.len,
                     ref->owner_name.ptr ? ref->owner_name.ptr : "", extension ? " extension" : "",
                     ref->owner_name.len ? "." : "", (int)ref->name.len, ref->name.ptr);
    for (uint32_t i = 0; i < ref->use.substitution_count && n > 0 && (size_t)n < size; ++i)
        n += snprintf(out + n, size - (size_t)n, " %.*s=%s", (int)ref->use.substitutions[i].name.len,
                      ref->use.substitutions[i].name.ptr, tc_ty_str(p->ctx, ref->use.substitutions[i].type));
}

static void check_operators(Program *p, char *answers) {
    for (char *line; (line = next_line(&answers));) {
        char *want = strchr(line, ' ');
        Search s = {0};
        if (!want || sscanf(line, "%u:%u", &s.line, &s.col) != 2) continue;
        *want++ = '\0';
        TcWalker w = {.data = &s, .enter_expr = look_at};
        for (uint32_t i = 0; i < p->file->decl_count; ++i) tc_walk_decl(&w, p->file->decls[i]);
        char have[512];
        describe(p, s.found, have, sizeof(have));
        expect(p->name, line, want, have);
    }
}

/* ---- The type arguments of calls ---- */

static bool look_at_call(void *data, const AstExpr *e) {
    Search *s = data;
    const AstExpr *callee = e->kind == EXPR_CALL ? e->as.call.callee : NULL;
    if (callee && callee->kind == EXPR_IDENT && callee->loc.line == s->line && callee->loc.col == s->col) s->found = e;
    return true;
}

static void check_calls(Program *p, char *answers) {
    for (char *line; (line = next_line(&answers));) {
        char *want = strchr(line, ' ');
        Search s = {0};
        if (!want || sscanf(line, "%u:%u", &s.line, &s.col) != 2) continue;
        *want++ = '\0';
        TcWalker w = {.data = &s, .enter_expr = look_at_call};
        for (uint32_t i = 0; i < p->file->decl_count; ++i) tc_walk_decl(&w, p->file->decls[i]);
        const TcCallResolution *call = s.found ? tc_resolved_call(p->ctx, s.found) : NULL;
        char have[512] = "no call";
        int n = call ? snprintf(have, sizeof(have), "%.*s", (int)s.found->as.call.callee->as.ident.name.len,
                                s.found->as.call.callee->as.ident.name.ptr) : -1;
        bool opened = false;
        for (uint32_t i = 0; call && i < call->substitution_count && n > 0 && (size_t)n < sizeof(have); ++i) {
            const TcGenericBinding *b = &call->substitutions[i];
            n += snprintf(have + n, sizeof(have) - (size_t)n, " %.*s=%s", (int)b->name.len, b->name.ptr, tc_ty_str(p->ctx, b->type));
            opened |= b->opened;
        }
        if (opened && n > 0 && (size_t)n < sizeof(have)) (void)snprintf(have + n, sizeof(have) - (size_t)n, " opened");
        expect(p->name, line, want, have);
    }
}

static void check_program(SdkImage *image, const char *folder, const char *name) {
    Program p;
    if (!open_program(&p, image, folder, name)) {
        ++failures;
        return;
    }
    if (verbose) tc_print_diags(p.ctx, stdout);
    char *expected = read_part(&p, "expected"), *operators = read_part(&p, "operators"), *calls = read_part(&p, "calls");
    bool valid = strncmp(name, "wrong", 5) != 0;
    if (valid && expected) check_types(&p, expected);
    check_errors(&p, valid ? NULL : expected);
    if (operators) check_operators(&p, operators);
    if (calls) check_calls(&p, calls);
    free(expected);
    free(operators);
    free(calls);
    close_program(&p);
}

/* Images made before the facts had it do not say which C class is which Objective-C class. */
static bool states_bridges(const SdkImage *image) {
    SdkIds ids = sdk_by_c_name(image, sv_from_cstr("CFStringRef"));
    SdkForeign foreign;
    for (uint32_t i = 0; i < ids.count; ++i)
        if (sdk_foreign(image, ids.ids[i], &foreign) && foreign.kind == SDK_FOREIGN_CF_CLASS && *foreign.selector) return true;
    return false;
}

int main(int argc, char **argv) {
    static const char *const programs[] = {"actors", "bounds", "box_members", "boxes", "calls", "characters",
                                           "class_assoc", "classes", "clocks", "equal_members", "floats", "forced", "hidden",
                                           "joined", "literals", "loaded", "members", "numbers", "objc", "opening",
                                           "operator_values", "optionals", "orders", "own", "own_int", "own_name",
                                           "own_plus", "partial_members", "paths", "pointers", "ranges", "scopes",
                                           "settled", "styles", "trials", "unwrapped", "uses_of_results", "wide_generics",
                                           "wrappers", "wrong",
                                           "wrong_actors", "wrong_bounds", "wrong_box_members", "wrong_calls",
                                           "wrong_characters", "wrong_classes", "wrong_clocks", "wrong_deinit",
                                           "wrong_equal_members", "wrong_forced", "wrong_hidden", "wrong_hidden_types",
                                           "wrong_joined", "wrong_loaded", "wrong_names", "wrong_objc", "wrong_opening",
                                           "wrong_operator_values", "wrong_optionals", "wrong_orders", "wrong_own",
                                           "wrong_pointers", "wrong_scopes", "wrong_styles", "wrong_unwrapped",
                                           "wrong_uses_of_results", "wrong_wrappers"};
    const char *folder = "tests/checker_image";
    if (argc < 2) {
        fprintf(stderr, "usage: %s <image> [folder] [-v]\n", argv[0]);
        return 2;
    }
    for (int i = 2; i < argc; ++i) {
        if (!strcmp(argv[i], "-v")) verbose = true;
        else folder = argv[i];
    }
    char why[256] = "";
    SdkImage *image = sdk_image_open(argv[1], why, sizeof(why));
    if (!image) {
        fprintf(stderr, "cannot open %s: %s\n", argv[1], why);
        return 2;
    }
    for (size_t i = 0; i < sizeof(programs) / sizeof(*programs); ++i) check_program(image, folder, programs[i]);
    if (states_bridges(image)) {
        check_program(image, folder, "bridged");
        check_program(image, folder, "wrong_bridged");
    } else {
        printf("bridged classes: not in this image, not checked\n");
    }
    sdk_image_close(image);
    printf("%u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
