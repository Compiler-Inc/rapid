/* Library types read from an SDK image against answers of the stock compiler, which are in
 * tests/library_members: conform.swift asks what a type conforms to and what its member types
 * are. added.swift has programs, right and wrong ones, that use the members which the language adds
 * to a type. Then every member of the image is looked up by its name.
 *
 *     test_ext_typecheck_image_members <image> [-v] */
#define _POSIX_C_SOURCE 200809L

#include "../compiler/parser.h"
#include "../compiler/typecheck_image.h"

#include <stdlib.h>
#include <string.h>

static unsigned checks, failures, unknowns, shown;
static bool verbose;

static void fail(const char *where, const char *want, const char *have) {
    ++failures;
    if (verbose || shown++ < 40) printf("FAIL %s: want %s, have %s\n", where, want, have);
}

/* ---- Files ---- */

static char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "cannot open %s\n", path);
        exit(2);
    }
    (void)fseek(f, 0, SEEK_END);
    long size = ftell(f);
    rewind(f);
    char *text = size < 0 ? NULL : malloc((size_t)size + 1u);
    if (!text || fread(text, 1, (size_t)size, f) != (size_t)size) abort();
    text[size] = '\0';
    (void)fclose(f);
    return text;
}

/* The next line, cut off in place; NULL after the last. */
static char *next_line(char **at) {
    char *line = *at;
    if (!*line) return NULL;
    char *end = strchr(line, '\n');
    if (end) *end = '\0';
    *at = end ? end + 1 : line + strlen(line);
    return line;
}

/* ---- Spelling, as String(reflecting:) does it ---- */

typedef struct Text {
    char *at;
    size_t len, cap;
} Text;

static void put(Text *t, const char *s, size_t n) {
    if (t->len + n + 1u > t->cap) {
        t->cap = (t->len + n + 1u) * 2u;
        t->at = realloc(t->at, t->cap);
        if (!t->at) abort();
    }
    memcpy(t->at + t->len, s, n);
    t->len += n;
    t->at[t->len] = '\0';
}

static void puts_to(Text *t, const char *s) { put(t, s, strlen(s)); }

static void spell(TcContext *ctx, TcType *type, Text *out);

static unsigned nested; /* how many types are around the one being spelled */

static void spell_list(TcContext *ctx, TcType *const *types, uint32_t count, Text *out) {
    for (uint32_t i = 0; i < count; ++i) {
        if (i) puts_to(out, ", ");
        ++nested;
        spell(ctx, types[i], out);
        --nested;
    }
}

/* A class or protocol from a header goes by its name at run time, without a module or
 * arguments. */
static bool spell_foreign(TcContext *ctx, uint32_t tid, Text *out) {
    SdkForeign foreign;
    SdkDeclId id = tc_image_id(ctx, tid);
    if (id == SDK_NONE || !sdk_foreign(ctx->opts.image, id, &foreign) ||
        (foreign.kind != SDK_FOREIGN_OBJC_CLASS && foreign.kind != SDK_FOREIGN_OBJC_PROTOCOL)) return false;
    if (nested || foreign.kind == SDK_FOREIGN_OBJC_PROTOCOL) puts_to(out, "__C.");
    puts_to(out, foreign.c_name);
    return true;
}

/* A type inside an extension that has conditions is spelled with it. */
static bool in_bounded_extension(TcContext *ctx, uint32_t tid) {
    SdkDecl d;
    SdkDeclId id = tc_image_id(ctx, tid);
    if (id == SDK_NONE || !sdk_decl(ctx->opts.image, id, &d) || d.parent == SDK_NONE) return false;
    const AstDecl *around = sdk_ast(ctx->opts.image, d.parent);
    return around && around->kind == DECL_EXTENSION && around->as.type_decl.where_clause.req_count;
}

static void spell_nominal(TcContext *ctx, TcType *type, Text *out) {
    uint32_t tid = tc_get_type_def_for_type(ctx, type);
    if (tid >= ctx->typedef_count) {
        puts_to(out, "?");
        return;
    }
    if (spell_foreign(ctx, tid, out)) return;
    const TcTypeDef *td = &ctx->typedefs[tid];
    TcTypeArgs args;
    tc_extract_type_args(ctx, type, &args);
    uint32_t count = args.count;
    if (in_bounded_extension(ctx, tid)) {
        puts_to(out, "(extension in ");
        put(out, td->module.ptr, td->module.len);
        puts_to(out, "):");
    }
    /* The concurrency library goes by the name of the standard library. */
    if (sv_eq_cstr(td->module, "_Concurrency")) puts_to(out, "Swift");
    else put(out, td->module.ptr, td->module.len);
    puts_to(out, ".");
    uint32_t outer = td->outer_gens < count ? td->outer_gens : count;
    size_t split = outer ? td->outer_name_len : 0;
    if (split) {
        put(out, td->name.ptr, split);
        puts_to(out, "<");
        spell_list(ctx, args.items, outer, out);
        puts_to(out, ">");
    }
    put(out, td->name.ptr + split, td->name.len - split);
    if (split ? count > outer : count > 0) {
        puts_to(out, "<");
        spell_list(ctx, args.items + (split ? outer : 0), count - (split ? outer : 0), out);
        puts_to(out, ">");
    }
}

static void spell_function(TcContext *ctx, const TcType *type, Text *out) {
    if (type->as.func.is_main_actor) puts_to(out, "@Swift.MainActor ");
    if (type->as.func.is_sendable) puts_to(out, "@Sendable ");
    puts_to(out, "(");
    for (uint32_t i = 0; i < type->as.func.param_count; ++i) {
        if (i) puts_to(out, ", ");
        if (type->as.func.params[i].is_inout) puts_to(out, "inout ");
        spell(ctx, type->as.func.params[i].type, out);
    }
    puts_to(out, ")");
    if (type->as.func.is_async) puts_to(out, " async");
    if (type->as.func.is_throws) puts_to(out, " throws");
    puts_to(out, " -> ");
    spell(ctx, type->as.func.ret, out);
}

static void spell(TcContext *ctx, TcType *type, Text *out) {
    type = type ? tc_unwrap_alias(ctx, tc_resolve(ctx, type)) : NULL;
    if (!type) {
        puts_to(out, "none");
        return;
    }
    switch (type->kind) {
        case TC_TY_ERROR: puts_to(out, "not known"); break;
        case TC_TY_VAR: puts_to(out, "open"); break;
        case TC_TY_ANY: puts_to(out, type->exist & TC_EXIST_ANY_OBJECT ? "Swift.AnyObject" : "Any"); break;
        case TC_TY_GEN_PARAM: put(out, type->as.gen_param.name.ptr, type->as.gen_param.name.len); break;
        case TC_TY_METATYPE:
            spell(ctx, type->as.inner, out);
            puts_to(out, ".Type");
            break;
        case TC_TY_FUNC: spell_function(ctx, type, out); break;
        case TC_TY_TUPLE:
            puts_to(out, "(");
            for (uint32_t i = 0; i < type->as.tuple.count; ++i) {
                StrView label = type->as.tuple.elems[i].label;
                if (i) puts_to(out, ", ");
                if (label.len) put(out, label.ptr, label.len);
                if (label.len) puts_to(out, ": ");
                spell(ctx, type->as.tuple.elems[i].type, out);
            }
            puts_to(out, ")");
            break;
        case TC_TY_PRIM:
            if (type->as.prim == TC_PRIM_VOID) {
                puts_to(out, "()");
                break;
            }
            /* fall through */
        default: spell_nominal(ctx, type, out); break;
    }
}

/* ---- Conformances and member types ---- */

typedef struct Program {
    Arena arena;
    char *source;
    TcContext *ctx;
} Program;

static void open_program(Program *p, SdkImage *image, const char *path) {
    memset(p, 0, sizeof(*p));
    arena_init(&p->arena, 65536);
    p->source = read_file(path);
    ParseResult parsed = {0};
    const SourceFile *file = parse_source_file(&p->arena, p->source, strlen(p->source), &parsed);
    if (!file || !parsed.ok) {
        fprintf(stderr, "%s does not parse\n", path);
        exit(2);
    }
    TcOptions options = {.image = image, .max_errors = 100000};
    p->ctx = tc_create(&options);
    TcResult result = {0};
    (void)tc_check_files(p->ctx, &file, 1, &result);
}

static void close_program(Program *p) {
    tc_destroy(p->ctx);
    arena_free(&p->arena);
    free(p->source);
}

/* Whether the word is one of those in the list. */
static bool listed(const char *list, const char *word, size_t len) {
    for (const char *at = list; (at = strstr(at, word)); ++at)
        if ((at == list || at[-1] == ' ') && (!at[len] || at[len] == ' ')) return true;
    return false;
}

static void check_protocols(TcContext *ctx, const char *name, TcType *type, char *protocols, const char *want) {
    for (char *word = protocols, *end; word; word = end) {
        end = strchr(word, ' ');
        size_t len = end ? (size_t)(end - word) : strlen(word);
        char protocol[128], where[192];
        if (len >= sizeof(protocol)) abort();
        memcpy(protocol, word, len);
        protocol[len] = '\0';
        if (end) ++end;
        SdkDeclId id = sdk_find_nominal(ctx->opts.image, sv_from_cstr("Swift"), sv_from_cstr(protocol));
        if (id == SDK_NONE) id = sdk_find_nominal(ctx->opts.image, sv_from_cstr("_Concurrency"), sv_from_cstr(protocol));
        TcImageAnswer have = id != SDK_NONE ? tc_image_conforms(ctx, type, id)
                             : tc_image_conforms_to(ctx, type, sv_from_cstr(protocol)) ? TC_IMAGE_YES : TC_IMAGE_NO;
        bool yes = listed(want, protocol, len);
        ++checks;
        (void)snprintf(where, sizeof(where), "%s: %s", name, protocol);
        if (have == TC_IMAGE_UNKNOWN) {
            ++unknowns;
            if (verbose) printf("NOT KNOWN %s, should be %s\n", where, yes ? "yes" : "no");
        } else if ((have == TC_IMAGE_YES) != yes) {
            fail(where, yes ? "yes" : "no", have == TC_IMAGE_YES ? "yes" : "no");
        }
    }
}

static void check_conformances(SdkImage *image) {
    Program p;
    open_program(&p, image, "tests/library_members/conform.swift");
    char *answers = read_file("tests/library_members/conform.answers"), *at = answers;
    char *line = next_line(&at), *protocols = line ? strchr(line, '|') + 1 : NULL;
    while ((line = next_line(&at))) {
        char *want = strchr(line, '|');
        if (!want) abort();
        *want++ = '\0';
        char *list = strchr(want, '|');
        if (list) *list++ = '\0';
        uint32_t tid = tc_find_typedef_idx(p.ctx, sv_from_cstr(line));
        TcType *type = tid == TC_NO_INDEX ? NULL : tc_alias_target(p.ctx, tid);
        Text have = {0};
        spell(p.ctx, type, &have);
        ++checks;
        if (!strcmp(have.at, "not known")) {
            ++unknowns;
            if (verbose) printf("NOT KNOWN %s, should be %s\n", line, want);
        } else if (strcmp(have.at, want)) {
            fail(line, want, have.at);
        }
        if (list && type) check_protocols(p.ctx, line, type, protocols, list);
        free(have.at);
    }
    free(answers);
    close_program(&p);
}

/* ---- Programs ---- */

/* Whether the program is accepted in a language mode. */
static bool accepted(SdkImage *image, const char *source, size_t len, const char *name, int major) {
    Arena arena;
    arena_init(&arena, 65536);
    ParseResult parsed = {0};
    const SourceFile *file = parse_source_file(&arena, source, (uint32_t)len, &parsed);
    TcOptions options = {.image = image, .language_mode = major};
    TcContext *ctx = tc_create(&options);
    TcResult result = {0};
    bool ok = file && parsed.ok && tc_check_files(ctx, &file, 1, &result);
    if (verbose && !ok) {
        printf("%s, mode %d\n", name, major);
        (void)fflush(stdout);
        tc_print_diags(ctx, stdout);
    }
    tc_destroy(ctx);
    arena_free(&arena);
    return ok;
}

static void check_program(SdkImage *image, const char *text, size_t len, const char *name, int major, const char *want) {
    char title[256];
    ++checks;
    bool ok = accepted(image, text, len, name, major);
    if (ok == !strcmp(want, "ok")) return;
    (void)snprintf(title, sizeof(title), "%s, mode %d", name, major);
    fail(title, want, ok ? "ok" : "error");
}

/* Each program starts with a line of its name, and the answers have a line `name|ok` or `name|error` for mode 5.
 * A second answer is that of mode 6; `later` is an error that needs more than types. */
static void check_programs(SdkImage *image, const char *path) {
    char file[256];
    (void)snprintf(file, sizeof(file), "%s.swift", path);
    char *source = read_file(file);
    (void)snprintf(file, sizeof(file), "%s.answers", path);
    char *answers = read_file(file);
    char *line, *lines = answers, *at = strstr(source, "//# ");
    while (at && (line = next_line(&lines))) {
        char *text = strchr(at, '\n') + 1, *next = strstr(text, "\n//# "), *bar = strchr(line, '|');
        size_t len = next ? (size_t)(next + 1 - text) : strlen(text), name = (size_t)(text - 1 - (at + 4));
        if (!bar || (size_t)(bar - line) != name || memcmp(line, at + 4, name)) {
            fail(line, "the same program in both files", "another one");
            break;
        }
        *bar = '\0';
        char *six = strchr(bar + 1, '|');
        if (six) *six++ = '\0';
        check_program(image, text, len, line, 5, bar + 1);
        if (six) check_program(image, text, len, line, 6, strcmp(six, "later") ? six : "ok");
        at = next ? next + 1 : NULL;
    }
    if (at || next_line(&lines)) fail(path, "as many answers as programs", "another number");
    free(source);
    free(answers);
}

/* ---- Members ---- */

typedef struct Tally {
    unsigned members, found, overridden, unknown;
} Tally;

static bool in_ids(SdkIds ids, SdkDeclId id) {
    for (uint32_t i = 0; i < ids.count; ++i)
        if (ids.ids[i] == id) return true;
    return false;
}

static bool is_member(AstDeclKind kind) {
    return kind == DECL_LET || kind == DECL_VAR || kind == DECL_FUNC || kind == DECL_INIT || kind == DECL_ENUM_CASE ||
           kind == DECL_SUBSCRIPT;
}

/* Every declaration of the image that is a member of the type, counted without the lookup,
 * must be found by its name. */
static void count_members(TcContext *ctx, const char *name) {
    SdkImage *image = ctx->opts.image;
    SdkDeclId type = sdk_find_nominal(image, sv_from_cstr("Swift"), sv_from_cstr(name));
    uint32_t tid = tc_image_typedef(ctx, type);
    ++checks;
    if (tid == TC_NO_INDEX) {
        fail(name, "a type", "none");
        return;
    }
    bool protocol = ctx->typedefs[tid].kind == TC_NOM_PROTOCOL;
    SdkIds protocols = sdk_all_protocols(image, type);
    Tally all = {0};
    for (SdkDeclId id = 1; id <= sdk_decl_count(image); ++id) {
        SdkDecl d;
        if (!sdk_decl(image, id, &d) || d.nominal == SDK_NONE || !is_member(d.kind)) continue;
        if (d.nominal != type && !in_ids(protocols, d.nominal)) continue;
        if (d.nominal != type && !protocol && !(d.flags & SDK_DECL_EXTENSION_MEMBER)) continue;
        if (!tc_image_sees(ctx, id) || !tc_image_sees(ctx, d.nominal)) continue;
        ++all.members;
        const TcImageMembers *list = tc_image_members(ctx, tid, sv_from_cstr(d.name));
        const TcMemberDef *found = NULL;
        bool override = false;
        for (uint32_t i = 0; i < list->count; ++i) {
            const TcMemberDef *m = list->items[i];
            if (m->image_id == id) found = m;
            if (m->ast_decl && (m->ast_decl->mods & MOD_OVERRIDE)) override = true;
        }
        ++checks;
        if (found) ++all.found;
        if (found && found->not_known) {
            ++all.unknown;
            if (verbose) printf("NOT READ %s.%s %s\n", name, d.name, sdk_mangled(image, id));
        }
        if (!found && override) ++all.overridden;
        if (!found && !override) {
            char what[512];
            snprintf(what, sizeof(what), "%s %s", d.name, sdk_mangled(image, id));
            fail(name, what, "nothing");
        }
    }
    printf("%s: %u members in the image, %u found by name, %u overridden, %u not read in full\n", name, all.members,
           all.found, all.overridden, all.unknown);
}

static void check_counts(SdkImage *image) {
    static const char *const types[] = {"Optional", "String", "Character", "Substring", "Array", "ArraySlice",
        "Dictionary", "Set", "Range", "ClosedRange", "PartialRangeFrom", "Sequence", "Collection", "Equatable"};
    Program p;
    open_program(&p, image, "tests/library_members/conform.swift");
    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); ++i) count_members(p.ctx, types[i]);
    close_program(&p);
}

int main(int argc, char **argv) {
    char error[256] = "";
    SdkImage *image = argc > 1 ? sdk_image_open(argv[1], error, sizeof(error)) : NULL;
    if (!image) {
        fprintf(stderr, "usage: %s <image> [-v] %s\n", argv[0], error);
        return 2;
    }
    verbose = argc > 2;
    check_conformances(image);
    check_programs(image, "tests/library_members/added");
    check_programs(image, "tests/library_members/sendable");
    check_counts(image);
    sdk_image_close(image);
    printf("%u checks, %u wrong, %u not known\n", checks, failures, unknowns);
    return failures || unknowns ? 1 : 0;
}
