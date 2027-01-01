/*
 * test_mx.c: macros that a plugin expands. This program is its own plugin: started under the name plugin-replay it
 * answers what the stock compiler's server answered in use.txt and more.txt, but only to a question that the stock compiler
 * asked, member by member. Under other names it dies, keeps silent or answers nonsense.
 *
 * use.txt and more.txt are what the stock compiler 6.4.4 and its server said to each other about use.swift and more1.swift,
 * without the member staticBuildConfiguration, which has a list of its own order.
 */
#include "mx_in.h"
#include "parser.h"
#include "expand_internal.h"

#include <mach-o/dyld.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures, checks;

#define CHECK(ok, ...) do { checks++; if (!(ok)) { failures++; printf("FAIL %s:%d: ", __func__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static char *read_file(const char *path, size_t *length) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    size_t cap = 1 << 16, n = 0;
    char *text = malloc(cap + 1);
    while (text) {
        n += fread(text + n, 1, cap - n, f);
        if (n < cap) break;
        cap *= 2;
        char *more = realloc(text, cap + 1);
        if (!more) free(text);
        text = more;
    }
    fclose(f);
    if (!text) abort();
    text[n] = '\0';
    if (length) *length = n;
    return text;
}

/* ---- The plugin ---- */

static bool same(const MxValue *a, const MxValue *b);

static bool has_all(const MxValue *a, const MxValue *b) {
    for (const MxValue *m = a->first; m; m = m->next) {
        if (sv_eq_cstr(m->name, "staticBuildConfiguration")) continue;
        const MxValue *there = b->first;
        while (there && !sv_eq(there->name, m->name)) there = there->next;
        if (!there || !same(m, there)) return false;
    }
    return true;
}

static bool same(const MxValue *a, const MxValue *b) {
    if (a->kind != b->kind) return false;
    if (a->kind == MX_OBJECT) return has_all(a, b) && has_all(b, a);
    if (a->kind != MX_ARRAY) return sv_eq(a->text, b->text);
    const MxValue *x = a->first, *y = b->first;
    for (; x && y && same(x, y); x = x->next, y = y->next) {}
    return !x && !y;
}

static bool take(void *bytes, size_t count) { return fread(bytes, 1, count, stdin) == count; }

static void give(const char *text, size_t length) {
    const uint64_t n = length;
    fwrite(&n, 8, 1, stdout);
    fwrite(text, 1, length, stdout);
    fflush(stdout);
}

#define SAY(text) give(text, sizeof(text) - 1)

static void note(const char *folder, const char *name, const char *text) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", folder, name);
    FILE *f = fopen(path, "ab");
    if (!f) return;
    fprintf(f, "%s\n", text);
    fclose(f);
}

static void replay(Arena *arena, const char *folder, char *stock, const char *text, size_t length) {
    const MxValue *asked = mx_parse(arena, sv_make(text, (uint32_t)length));
    int number = 0;
    for (char *line = stock; line && *line; ) {
        char *end = strchr(line, '\n');
        const size_t n = end ? (size_t)(end - line) : strlen(line);
        char *answer = end ? end + 1 : NULL;
        if (line[0] == '>') {
            const MxValue *known = mx_parse(arena, sv_make(line + 2, (uint32_t)(n - 2)));
            if (asked && known && same(asked, known) && answer && answer[0] == '<') {
                char *stop = strchr(answer, '\n');
                char seen[32];
                snprintf(seen, sizeof(seen), "%d", number);
                note(folder, "asked", seen);
                give(answer + 2, stop ? (size_t)(stop - answer - 2) : strlen(answer + 2));
                return;
            }
            number++;
        }
        line = answer;
    }
    note(folder, "strange", text);
    static const char k_no[] = "{\"expandMacroResult\":{\"expandedSource\":null,\"diagnostics\":[{\"message\":\"not what stock asks\",\"severity\":\"error\"}]}}";
    give(k_no, sizeof(k_no) - 1);
}

static int be_plugin(const char *self, const char *mode) {
    char folder[1024];
    snprintf(folder, sizeof(folder), "%.*s", (int)(strrchr(self, '/') - self), self);
    char path[1100];
    snprintf(path, sizeof(path), "%s/stock.txt", folder);
    char *stock = read_file(path, NULL);
    Arena arena;
    arena_init(&arena, 0);
    uint64_t n;
    while (take(&n, 8)) {
        char *text = malloc((size_t)n + 1);
        if (!text || !take(text, (size_t)n)) return 1;
        text[n] = '\0';
        static const char k_hello[] = "{\"getCapabilityResult\":{\"capability\":{\"protocolVersion\":7}}}";
        if (strstr(text, "getCapability")) give(k_hello, sizeof(k_hello) - 1);
        else if (!strcmp(mode, "replay")) replay(&arena, folder, stock, text, (size_t)n);
        else if (!strcmp(mode, "die")) return 3;
        else if (!strcmp(mode, "crash")) abort();
        else if (!strcmp(mode, "hang")) sleep(1000);
        else if (!strcmp(mode, "junk")) SAY("{\"zzz\":1}");
        else if (!strcmp(mode, "text")) SAY("\001\002]");
        else if (!strcmp(mode, "empty")) SAY("");
        else if (!strcmp(mode, "nothing")) SAY("{\"expandMacroResult\":{\"diagnostics\":[]}}");
        else if (!strcmp(mode, "huge")) { n = UINT64_MAX; fwrite(&n, 8, 1, stdout); fflush(stdout); sleep(1000); }
        else if (!strcmp(mode, "short")) { n = 100; fwrite(&n, 8, 1, stdout); fputs("{\"expand", stdout); fflush(stdout); return 0; }
        else if (!strcmp(mode, "broken")) SAY("{\"expandMacroResult\":{\"expandedSource\":\"var ( =\",\"diagnostics\":[]}}");
        else if (!strcmp(mode, "other")) SAY("{\"expandMacroResult\":{\"expandedSource\":\"var other = 1\",\"diagnostics\":[]}}");
        free(text);
    }
    return 0;
}

/* ---- A module ---- */

typedef struct Module {
    Arena arena, scratch;
    OneOptions options;
    OneModule module;
    OneCx cx;
    OnePlugin plugin;
} Module;

static Module *open_module(const char *name, const char *text, const char *plugin) {
    Module *m = calloc(1, sizeof(*m));
    if (!m) abort();
    arena_init(&m->arena, 0);
    arena_init(&m->scratch, 0);
    m->plugin = (OnePlugin){ONE_PLUGIN_EXECUTABLE, one_printf(&m->arena, "%s#Demo", plugin)};
    m->options = (OneOptions){.module_name = "M", .target = "arm64-apple-macosx15.0", .platform = 1, .min_os = 15u << 16,
                              .language_mode = 6, .plugins = &m->plugin, .plugin_count = 1, .plugins_unconfined = true};
    m->module = (OneModule){.arena = &m->arena, .options = &m->options, .file_count = 1};
    m->module.files = ONE_NEW_N(&m->arena, OneFile, 1);
    m->cx = (OneCx){.arena = &m->arena, .scratch = &m->scratch, .options = &m->options, .module = &m->module};
    m->module.opening = &m->cx;
    OneFile *f = &m->module.files[0];
    f->path = name;
    f->text = sv_from_cstr(text);
    m->module.operators = parse_operator_table(&m->arena, &f->text, 1);
    ParseResult r;
    f->source = parse_source_file_with(&m->arena, f->text.ptr, f->text.len, m->module.operators, &r);
    if (!f->source || !r.ok) { printf("%s does not parse: %s\n", name, r.first_error.msg ? r.first_error.msg : "?"); abort(); }
    m->cx.source = f->source;
    one_choose_branches(&m->cx, f->source);
    m->module.types = ty_table_new(&m->arena);
    m->module.dcls = dcl_table_new(&m->arena);
    const char *why = NULL;
    char *prelude = read_file("../prelude.swift", NULL);
    if (!prelude) abort();
    char *copy = one_printf(&m->arena, "%s", prelude);
    free(prelude);
    if (!dcl_add_prelude(&m->cx, copy, strlen(copy), &why)) { printf("prelude: %s\n", why); abort(); }
    dcl_add_names(&m->cx, f->source, 0);
    return m;
}

static void close_module(Module *m) {
    mx_close(&m->module);
    arena_free(&m->scratch);
    arena_free(&m->arena);
    free(m);
}

/* ---- The tree, short ---- */

static void put_names(OneText *t, AstDecl *const *decls, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        const AstDecl *d = decls[i];
        one_text(t, "%s", i ? " " : "");
        switch (d->kind) {
            case DECL_STRUCT: case DECL_CLASS: case DECL_ENUM: case DECL_ACTOR: case DECL_EXTENSION: case DECL_PROTOCOL:
                if (d->kind == DECL_EXTENSION) one_text(t, "+%.*s", (int)d->as.type_decl.ext_type->as.named.name.name.len, d->as.type_decl.ext_type->as.named.name.name.ptr);
                else one_text_sv(t, d->as.type_decl.name.name);
                one_text(t, "{");
                put_names(t, d->as.type_decl.members, d->as.type_decl.member_count);
                one_text(t, "}");
                break;
            case DECL_FUNC:
                one_text_sv(t, d->as.func_decl.name.name);
                one_text(t, "/%u", d->as.func_decl.body_count);
                break;
            case DECL_INIT: one_text(t, "init"); break;
            case DECL_DEINIT: one_text(t, "deinit"); break;
            case DECL_SUBSCRIPT: one_text(t, "subscript"); break;
            case DECL_VAR: case DECL_LET: {
                const AstPatternBinding *b = &d->as.var_decl.bindings[0];
                const AstPattern *p = b->pattern;
                while (p->kind == PAT_VALUE_BINDING) p = p->as.binding.inner;
                one_text_sv(t, p->as.ident.name);
                for (uint32_t k = 0; k < b->accessor_count; k++) one_text(t, ".%.*s", (int)b->accessors[k].kind.len, b->accessors[k].kind.ptr);
                break;
            }
            case DECL_MACRO: one_text(t, "#"); break;
            case DECL_ENUM_CASE: one_text(t, "case"); break;
            case DECL_STMT: one_text(t, ";"); break;
            default: one_text(t, "?"); break;
        }
    }
}

/* ---- Tests ---- */

static char g_folder[64], g_self[1024];

static const char *plugin_named(Arena *arena, const char *mode) {
    const char *path = one_printf(arena, "%s/plugin-%s", g_folder, mode);
    if (access(path, X_OK) != 0 && symlink(g_self, path) != 0) abort();
    return path;
}

static void forget(const char *name) {
    char path[128];
    snprintf(path, sizeof(path), "%s/%s", g_folder, name);
    unlink(path);
}

/* What the plugin was asked is what the stock compiler. */
static void test_replay(const char *source, const char *stock_name, const char *tree) {
    char path[128];
    forget("asked");
    forget("strange");
    char *stock = read_file(stock_name, NULL), *text = read_file(source, NULL);
    if (!stock || !text) abort();
    snprintf(path, sizeof(path), "%s/stock.txt", g_folder);
    FILE *f = fopen(path, "wb");
    if (!f || fputs(stock, f) < 0 || fclose(f) != 0) abort();
    Arena arena;
    arena_init(&arena, 0);
    Module *m = open_module(source, text, plugin_named(&arena, "replay"));
    const bool ok = mx_expand_file(&m->cx);
    CHECK(ok && !m->cx.refusals.count, "%s: %s", source, m->cx.refusals.count ? m->cx.refusals.items[0].text : "refused without a word");
    snprintf(path, sizeof(path), "%s/strange", g_folder);
    char *strange = read_file(path, NULL);
    CHECK(!strange, "%s: the stock compiler does not ask\n%s", source, strange);
    free(strange);
    snprintf(path, sizeof(path), "%s/asked", g_folder);
    char *asked = read_file(path, NULL), number[32];
    uint32_t n = 0;
    for (char *line = strtok(stock, "\n"); line; line = strtok(NULL, "\n")) {
        if (line[0] != '>') continue;
        snprintf(number, sizeof(number), "%u\n", n++);
        const size_t k = strlen(number);
        const bool here = asked && (!strncmp(asked, number, k) || strstr(asked, one_printf(&arena, "\n%s", number)));
        CHECK(here, "%s: was not asked: %s", source, line);
    }
    free(asked);
    OneText t = {.arena = &arena};
    put_names(&t, m->module.files[0].source->decls, m->module.files[0].source->decl_count);
    const char *got = t.items + strspn(t.items, "# ");
    CHECK(!strcmp(got, tree), "%s: the tree is\n%s\nnot\n%s", source, got, tree);
    close_module(m);
    arena_free(&arena);
    free(stock);
    free(text);
}

static const char k_attached[] =
    "@attached(member, names: named(made)) macro Mem() = #externalMacro(module: \"Demo\", type: \"Mem\")\n"
    "struct S { var a = 1 }\n"
    "  @Mem struct T { var a = 1 }\n";

/* Whatever a plugin does wrong is one error at the use, 3:3, and the compiler goes on. */
static void test_failure(const char *mode, const char *expected) {
    Arena arena;
    arena_init(&arena, 0);
    Module *m = open_module("bad.swift", k_attached, plugin_named(&arena, mode));
    mx_host_patience(mx_module(&m->cx)->host, 400);
    for (int turn = 0; turn < 2; turn++) {
        m->cx.refusals.count = 0;
        const bool ok = turn ? mx_ask(mx_module(&m->cx)->host, &arena, sv_from_cstr("Demo"), sv_from_cstr("{}"), "expandMacroResult", &(const char *){NULL}) != NULL
                             : mx_expand_file(&m->cx);
        if (turn) break;                     /* the second question starts the plugin again: it must not hang either */
        CHECK(!ok, "%s: accepted", mode);
        CHECK(m->cx.refusals.count == 1, "%s: %u refusals", mode, m->cx.refusals.count);
        if (!m->cx.refusals.count) break;
        const OneRefusal *r = &m->cx.refusals.items[0];
        CHECK(r->why == ONE_WHY_SOURCE && r->loc.line == 3 && r->loc.col == 3, "%s: at %u:%u", mode, r->loc.line, r->loc.col);
        CHECK(strstr(r->text, expected) != NULL, "%s: '%s', not '%s'", mode, r->text, expected);
    }
    close_module(m);
    arena_free(&arena);
}

static void test_selection(const char *text, const char *reason) {
    Arena arena;
    arena_init(&arena, 0);
    Module *m = open_module("choose.swift", text, plugin_named(&arena, "other"));
    const bool ok = mx_expand_file(&m->cx);
    if (!reason) {
        OneText t = {.arena = &arena};
        const SourceFile *source = m->module.files[0].source;
        put_names(&t, source->decls, source->decl_count);
        CHECK(ok && !m->cx.refusals.count && !strcmp(t.items, "# # Box{other}"), "overloaded macro gave '%s'", t.items);
    } else {
        const OneRefusal *r = m->cx.refusals.count ? &m->cx.refusals.items[0] : NULL;
        CHECK(!ok && r && strstr(r->text, reason), "wanted '%s', got '%s'", reason, r ? r->text : "no refusal");
    }
    close_module(m);
    arena_free(&arena);
}

static void test_overloads(void) {
    test_selection(
        "@attached(member, names: named(one)) macro Pick(first: Int) = #externalMacro(module: \"Demo\", type: \"One\")\n"
        "@attached(member, names: named(other)) macro Pick(second: Int, n: Int = 0) = #externalMacro(module: \"Demo\", type: \"Two\")\n"
        "@Pick(second: 1) struct Box {}\n", NULL);
    test_selection(
        "@attached(member, names: named(other)) macro Pick(first: Int) = #externalMacro(module: \"Demo\", type: \"One\")\n"
        "@Pick(second: 1) struct Box {}\n", "no macro of that name takes these arguments");
    test_selection(
        "@attached(member, names: named(other)) macro Pick(_ n: Int) = #externalMacro(module: \"Demo\", type: \"One\")\n"
        "@attached(member, names: named(other)) macro Pick(_ b: Bool) = #externalMacro(module: \"Absent\", type: \"Two\")\n"
        "@Pick(true) struct Box {}\n", "depends on argument types");
    test_selection(
        "@freestanding(expression) macro pick(_ n: Int) -> Int = #externalMacro(module: \"Demo\", type: \"One\")\n"
        "@freestanding(expression) macro pick(_ b: Bool) -> Int = #externalMacro(module: \"Absent\", type: \"Two\")\n"
        "print(#pick(true))\n", "only some of the matching macros");
    test_selection(
        "@attached(memberAttribute) macro Every() = #externalMacro(module: \"Demo\", type: \"Every\")\n"
        "@Every func f() -> Int { 2 }\n", "'memberAttribute' macro cannot be attached");
}

static DsMacroAnswer incomplete(void *ctx, const DsMacroUse *use, DsMacroImpls *out) {
    (void)ctx;
    (void)use;
    *out = (DsMacroImpls){0};
    return DS_MACRO_KNOWN;
}

/* Neither an import nor an empty answer identifies the declaration of a macro. */
static void test_missing_facts(void) {
    static const char *const sources[] = {
        "import Foundation\nlet result = #Predicate<Int> { $0 == 1 }\n",
        "import SwiftUI\nstruct Box { @State var n = 1 }\n",
        "enum Trace { @TaskLocal static var tag = 1 }\n",
    };
    for (uint32_t i = 0; i < sizeof(sources) / sizeof(*sources); i++) {
        for (unsigned answer = 0; answer < 2; answer++) {
            Arena arena;
            arena_init(&arena, 0);
            ParseResult r = {0};
            SourceFile *file = parse_source_file(&arena, sources[i], (uint32_t)strlen(sources[i]), &r);
            if (!file || !r.ok) abort();
            DsFacts facts = *ds_facts_from_files(&arena, &file, 1);
            if (answer) facts.macro_impl = incomplete;
            DsCtx c;
            ds_init(&c, &arena, &facts);
            CHECK(!ds_macros(&c, file) && c.refusal_count && !c.rewrites, "without declaration facts: %s", sources[i]);
            arena_free(&arena);
        }
    }
}

static void test_json(void) {
    static const char *const k_good[] = {"1", "-0.5e+3", "\"\"", "[]", "{}", " { \"a\" : [ 1 , null , true , false ] } ", "\"\\u00e9\\ud83d\\ude00\\n\""};
    static const char *const k_bad[] = {"", " ", "{", "}", "[1,]", "{\"a\"}", "{\"a\":1,}", "\"", "\"\\x\"", "\"\\u12\"", "1 2", "nul", "01", "[1}", "{1:2}", "-", "1."};
    Arena arena;
    arena_init(&arena, 0);
    for (size_t i = 0; i < sizeof(k_good) / sizeof(*k_good); i++) CHECK(mx_parse(&arena, sv_from_cstr(k_good[i])), "%s", k_good[i]);
    for (size_t i = 0; i < sizeof(k_bad) / sizeof(*k_bad); i++) CHECK(!mx_parse(&arena, sv_from_cstr(k_bad[i])), "%s", k_bad[i]);
    CHECK(sv_eq_cstr(mx_string(mx_parse(&arena, sv_from_cstr(k_good[6]))), "\xc3\xa9\xf0\x9f\x98\x80\n"), "escapes");
    /* As deep as it likes: it may come from anywhere. */
    enum { DEEP = 1000000 };
    char *deep = malloc(2 * DEEP);
    if (!deep) abort();
    memset(deep, '[', DEEP);
    memset(deep + DEEP, ']', DEEP);
    CHECK(mx_parse(&arena, sv_make(deep, 2 * DEEP)), "deep");
    CHECK(!mx_parse(&arena, sv_make(deep, 2 * DEEP - 1)), "deep and open");
    free(deep);
    OneText t = {.arena = &arena};
    mx_put_string(&t, sv_make("a\"\\\n\t\x01/\xc3\xa9", 9));
    const MxValue *back = mx_parse(&arena, sv_make(t.items, t.count));
    CHECK(back && sv_eq(back->text, sv_make("a\"\\\n\t\x01/\xc3\xa9", 9)), "there and back: %s", t.items);
    arena_free(&arena);
}

/* Lists in any order. */
static bool same_set(const MxValue *a, const MxValue *b) {
    if (a->kind != MX_ARRAY || b->kind != MX_ARRAY) return same(a, b);
    for (const MxValue *x = a->first; x; x = x->next) {
        const MxValue *y = b->first;
        while (y && !same(x, y)) y = y->next;
        if (!y) {
            printf("only on one side: %.*s\n", (int)x->text.len, x->text.ptr);
            return false;
        }
    }
    return true;
}

/* configuration.txt has what the stock compiler sends, sorted: a line with platform and mode, then the value. */
static void test_configuration(void) {
    char *text = read_file("configuration.txt", NULL);
    if (!text) abort();
    Arena arena;
    arena_init(&arena, 0);
    for (char *name = strtok(text, "\n"); name; name = strtok(NULL, "\n")) {
        const char *line = strtok(NULL, "\n");
        const bool ios = !strncmp(name, "ios", 3);
        const OneOptions o = {.module_name = "M", .platform = ios ? 7 : 1, .language_mode = strchr(name, '5') ? 5 : 6};
        OneText t = {.arena = &arena};
        one_put_build_configuration(&o, &t);
        const MxValue *ours = mx_parse(&arena, sv_from_cstr(t.items)), *stock = line ? mx_parse(&arena, sv_from_cstr(line)) : NULL;
        CHECK(ours && stock, "%s: no JSON", name);
        if (!ours || !stock) continue;
        for (const MxValue *m = stock->first; m; m = m->next) {
            const MxValue *there = ours->first;
            while (there && !sv_eq(there->name, m->name)) there = there->next;
            CHECK(there && same_set(m, there) && same_set(there, m), "%s: %.*s", name, (int)m->name.len, m->name.ptr);
        }
        for (const MxValue *m = ours->first; m; m = m->next) {
            const char *member = one_printf(&arena, "%.*s", (int)m->name.len, m->name.ptr);
            CHECK(mx_member(stock, member), "%s: %s is ours alone", name, member);
        }
    }
    arena_free(&arena);
    free(text);
}

static void test_native_preview(void) {
    static const struct {
        const char *name;
        const char *src;
        const char *file;
        uint32_t off;
        uint32_t line;
        uint32_t col;
        const char *args;
        bool expect_native;
    } cases[] = {
        {"basic", "#Preview {\n    Text(\"hi\")\n}", "A.swift", 0, 1, 1, "", true},
        {"named", "#Preview(\"Hello\") {\n    Text(\"hi\")\n}", "A.swift", 0, 1, 1, "(\"Hello\")", true},
        {"named_comma", "#Preview(\"A, B\") {\n    Text(\"hi\")\n}", "A.swift", 0, 1, 1, "(\"A, B\")", true},
        {"named_url", "#Preview(\"http://example.com\") {\n    Text(\"hi\")\n}", "A.swift", 0, 1, 1, "(\"http://example.com\")", true},
        {"named_escape", "#Preview(\"He said \\\"hi\\\"\") {\n    Text(\"hi\")\n}", "A.swift", 0, 1, 1, "(\"He said \\\"hi\\\"\")", true},
        {"traits_only", "#Preview(traits: .sizeThatFitsLayout) {\n    Text(\"hi\")\n}", "A.swift", 0, 1, 1, "(traits: .sizeThatFitsLayout)", true},
        {"traits_fixed", "#Preview(\"Card\", traits: .fixedLayout(width: 402, height: 874)) {\n    Text(\"hi\")\n}", "A.swift", 0, 1, 1, "(\"Card\", traits: .fixedLayout(width: 402, height: 874))", true},
        {"traits_multi", "#Preview(\"Card\", traits: .fixedLayout(width: 30, height: 40), .sizeThatFitsLayout) {\n    Text(\"hi\")\n}", "A.swift", 0, 1, 1, "(\"Card\", traits: .fixedLayout(width: 30, height: 40), .sizeThatFitsLayout)", true},
        {"traits_ternary", "#Preview(traits: flag ? .sizeThatFitsLayout : .defaultLayout) {\n    Text(\"hi\")\n}", "A.swift", 0, 1, 1, "(traits: flag ? .sizeThatFitsLayout : .defaultLayout)", true},
        {"single_line", "#Preview { Text(\"hi\") }", "A.swift", 0, 1, 1, "", true},
        {"empty_body", "#Preview {}", "A.swift", 0, 1, 1, "", true},
        {"offset_pos", "\n\n    #Preview(\"Offset\") {\n    Text(\"hi\")\n}", "Sub/B.swift", 6, 3, 5, "(\"Offset\")", true},
        {"trailing_comment", "#Preview { Text(\"hi\") // end\n}", "A.swift", 0, 1, 1, "", true},
        {"fb_previewable", "#Preview {\n    @Previewable @State var x = 1\n    Text(\"\\(x)\")\n}", "A.swift", 0, 1, 1, "", false},
        {"fb_previewable_spaced", "#Preview {\n    @ Previewable var x = 1\n    Text(\"\\(x)\")\n}", "A.swift", 0, 1, 1, "", false},
        {"fb_state", "#Preview {\n    @State var x = 1\n    Text(\"hi\")\n}", "A.swift", 0, 1, 1, "", false},
        {"fb_body_label", "#Preview(\"Title\", body: {\n    Text(\"hi\")\n})", "A.swift", 0, 1, 1, "", false},
        {"fb_arguments", "#Preview(\"Each\", arguments: [1, 2]) { Text(\"\\($0)\") }", "A.swift", 0, 1, 1, "", false},
        {"fb_as", "#Preview(\"W\", as: .systemSmall) { Text(\"hi\") }", "A.swift", 0, 1, 1, "", false},
        {"fb_multi_trailing", "#Preview { Text(\"a\") } extra: { Text(\"b\") }", "A.swift", 0, 1, 1, "", false},
        {"fb_raw_string", "#Preview(#\"Title\"#) { Text(\"hi\") }", "A.swift", 0, 1, 1, "", false},
        {"fb_empty_parens", "#Preview() { Text(\"hi\") }", "A.swift", 0, 1, 1, "", false},
        {"fb_name_expr", "#Preview(String(\"A\")) { Text(\"hi\") }", "A.swift", 0, 1, 1, "", false},
        {"fb_hdr_comment", "#Preview(\"Title\", /* c */ traits: .sizeThatFitsLayout) { Text(\"hi\") }", "A.swift", 0, 1, 1, "", false},
        {"fb_closure_sig", "#Preview(\"Title\") { x in\n    Text(\"hi\")\n}", "A.swift", 0, 1, 1, "", false},
        {"fb_extra_label", "#Preview(\"T\", traits: .sizeThatFitsLayout, foo: .bar) { Text(\"hi\") }", "A.swift", 0, 1, 1, "", false},
        {"fb_empty_traits", "#Preview(\"T\", traits: ) { Text(\"hi\") }", "A.swift", 0, 1, 1, "", false},
        {"fb_no_closure", "#Preview(\"T\")", "A.swift", 0, 1, 1, "", false},
    };
    Arena arena;
    arena_init(&arena, 0);
    Dcl macro = {.name = sv_from_cstr("Preview")};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        MxTexts *texts = mx_texts_new(&arena);
        StrView full = sv_from_cstr(cases[i].src);
        const char *id = one_printf(&arena, "Test/%s", cases[i].file);
        mx_text_add(texts, full, cases[i].file, id, NULL);
        MxUse use = {
            .role = MX_DECLARATION,
            .macro = &macro,
            .module = sv_from_cstr("PreviewsMacros"),
            .type = sv_from_cstr("SwiftUIView"),
            .piece = sv_make(full.ptr + cases[i].off, full.len - cases[i].off),
            .discriminator = "$s4Test1DfMX1_1_0fMf_",
        };
        StrView out = {0};
        const bool got = mx_try_native_preview(&arena, texts, &use, &out);
        CHECK(got == cases[i].expect_native, "native_preview %s: got %d expected %d", cases[i].name, got, cases[i].expect_native);
        if (!got) continue;
        const char *header = one_printf(&arena,
                                        "@available(iOS 17.0, macOS 14.0, tvOS 17.0, visionOS 1.0, watchOS 10.0, *)\n"
                                        "nonisolated struct $s4Test1DfMX1_1_0fMf_15PreviewRegistryfMu_: DeveloperToolsSupport.PreviewRegistry {\n"
                                        "    static var fileID: String {\n"
                                        "        \"%s\"\n"
                                        "    }\n"
                                        "    static var line: Int {\n"
                                        "        %u\n"
                                        "    }\n"
                                        "    static var column: Int {\n"
                                        "        %u\n"
                                        "    }\n"
                                        "\n"
                                        "    @MainActor static func makePreview() throws -> DeveloperToolsSupport.Preview {\n"
                                        "        DeveloperToolsSupport.Preview%s {\n",
                                        id, cases[i].line, cases[i].col, cases[i].args);
        const char *text = one_printf(&arena, "%.*s", (int)out.len, out.ptr);
        CHECK(strncmp(text, header, strlen(header)) == 0, "native_preview %s header mismatch:\n%s", cases[i].name, text);
        CHECK(strstr(text, "return __b_buildView {") != NULL, "native_preview %s missing __b_buildView", cases[i].name);
        ParseResult pr = {0};
        SourceFile *parsed = parse_expansion(&arena, out.ptr, out.len, NULL, false, (SrcLoc){.line = cases[i].line, .col = cases[i].col}, &pr);
        CHECK(parsed && pr.ok, "native_preview %s failed to parse: %s", cases[i].name, pr.first_error.msg ? pr.first_error.msg : "unknown");
    }
    /* Non-matching role, module, type, attached attrs, unsafe fileID, and env opt-out must fall back. */
    MxTexts *texts = mx_texts_new(&arena);
    StrView basic = sv_from_cstr("#Preview { Text(\"hi\") }");
    mx_text_add(texts, basic, "A.swift", "Test/A.swift", NULL);
    MxUse use = {
        .role = MX_DECLARATION, .macro = &macro, .module = sv_from_cstr("PreviewsMacros"),
        .type = sv_from_cstr("SwiftUIView"), .piece = basic, .discriminator = "$s4Test1DfMX1_1_0fMf_",
    };
    StrView out = {0};
    use.role = MX_EXPRESSION;
    CHECK(!mx_try_native_preview(&arena, texts, &use, &out), "non-declaration role must fall back");
    use.role = MX_DECLARATION;
    use.whole = basic;
    CHECK(!mx_try_native_preview(&arena, texts, &use, &out), "attributed #Preview must fall back");
    use.whole = sv_empty();
    use.type = sv_from_cstr("SwiftUIViewGroup_1");
    CHECK(!mx_try_native_preview(&arena, texts, &use, &out), "SwiftUIViewGroup_1 must fall back");
    use.type = sv_from_cstr("SwiftUIView");
    use.module = sv_from_cstr("OtherMacros");
    CHECK(!mx_try_native_preview(&arena, texts, &use, &out), "other module must fall back");
    use.module = sv_from_cstr("PreviewsMacros");
    /* KitViewMacro and Common must also expand natively and parse cleanly. */
    use.type = sv_from_cstr("KitViewMacro");
    CHECK(mx_try_native_preview(&arena, texts, &use, &out), "KitViewMacro should expand natively");
    {
        const char *kt = one_printf(&arena, "%.*s", (int)out.len, out.ptr);
        CHECK(strstr(kt, "__B_Builder") != NULL && strstr(kt, "return __b_buildContent {") != NULL, "KitViewMacro missing builder wrapper");
        ParseResult pr = {0};
        SourceFile *parsed = parse_expansion(&arena, out.ptr, out.len, NULL, false, (SrcLoc){.line = 1, .col = 1}, &pr);
        CHECK(parsed && pr.ok, "KitViewMacro failed to parse");
    }
    use.type = sv_from_cstr("Common");
    CHECK(mx_try_native_preview(&arena, texts, &use, &out), "Common should expand natively");
    {
        const char *ct = one_printf(&arena, "%.*s", (int)out.len, out.ptr);
        CHECK(strstr(ct, "__b_buildView") == NULL && strstr(ct, "__b_buildContent") == NULL, "Common should emit body directly");
        ParseResult pr = {0};
        SourceFile *parsed = parse_expansion(&arena, out.ptr, out.len, NULL, false, (SrcLoc){.line = 1, .col = 1}, &pr);
        CHECK(parsed && pr.ok, "Common failed to parse");
    }
    use.type = sv_from_cstr("SwiftUIView");
    CHECK(mx_try_native_preview(NULL, texts, &use, NULL), "probe mode should match");
    setenv("RAPIDC_NO_NATIVE_PREVIEW", "1", 1);
    CHECK(!mx_try_native_preview(&arena, texts, &use, &out), "RAPIDC_NO_NATIVE_PREVIEW=1 must disable fast path");
    unsetenv("RAPIDC_NO_NATIVE_PREVIEW");
    MxTexts *unsafe_texts = mx_texts_new(&arena);
    mx_text_add(unsafe_texts, basic, "A\"B.swift", "Test/A\"B.swift", NULL);
    CHECK(!mx_try_native_preview(&arena, unsafe_texts, &use, &out), "unsafe fileID must fall back");
    arena_free(&arena);
}

static void test_missing_and_named_failures(void) {
    Arena arena;
    arena_init(&arena, 0);
    const char *missing = one_printf(&arena, "%s/does-not-exist", g_folder);
    const char *not_exec = one_printf(&arena, "%s/not-exec", g_folder);
    FILE *f = fopen(not_exec, "wb");
    if (!f || fclose(f) != 0) abort();
    chmod(not_exec, 0644);
    const char *cases[] = {missing, g_folder, not_exec};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        for (int unconfined = 0; unconfined < 2; unconfined++) {
            Module *m = open_module("bad.swift", k_attached, cases[i]);
            m->options.plugins_unconfined = unconfined != 0;
            const bool ok = mx_expand_file(&m->cx);
            CHECK(!ok && m->cx.refusals.count == 1, "missing %s (unconfined=%d): ok=%d count=%u",
                  cases[i], unconfined, ok, m->cx.refusals.count);
            if (m->cx.refusals.count) {
                const char *msg = m->cx.refusals.items[0].text;
                CHECK(strstr(msg, "cannot be started") && strstr(msg, cases[i]) && strstr(msg, "Demo"),
                      "missing %s: got '%s'", cases[i], msg);
            }
            close_module(m);
        }
    }
    /* Crashing plugin must also report its exact path and module name. */
    const char *crash = plugin_named(&arena, "crash");
    Module *m = open_module("bad.swift", k_attached, crash);
    const bool ok = mx_expand_file(&m->cx);
    CHECK(!ok && m->cx.refusals.count == 1, "crash named: ok=%d count=%u", ok, m->cx.refusals.count);
    if (m->cx.refusals.count) {
        const char *msg = m->cx.refusals.items[0].text;
        CHECK(strstr(msg, "failed to receive result from plugin") && strstr(msg, crash) && strstr(msg, "Demo"),
              "crash named: got '%s'", msg);
    }
    close_module(m);
    unlink(not_exec);
    arena_free(&arena);
}

int main(int argc, char **argv) {
    (void)argc;
    const char *name = strstr(argv[0], "/plugin-");
    if (name) return be_plugin(argv[0], name + 8);
    uint32_t size = sizeof(g_self);
    char raw[1024];
    if (_NSGetExecutablePath(raw, &size) != 0 || !realpath(raw, g_self)) abort();
    if (chdir("tests/one/mx") != 0 && access("use.swift", R_OK) != 0) { printf("run it in the root of the tree or beside use.swift\n"); return 1; }
    snprintf(g_folder, sizeof(g_folder), "/tmp/rapid_mx.XXXXXX");
    if (!mkdtemp(g_folder)) abort();
    test_json();
    test_missing_facts();
    test_overloads();
    test_native_preview();
    test_configuration();
    test_replay("use.swift", "use.txt",
                "Tagged{tag.get} A{a made.get init Keys{case}} St{store one.get.set} Host{f/1 fTwice/1 $s1M4HostV1f4PeerfMp_1ffMu_/0 inner/1 Made{v}} "
                "body/2 none/2 run/9 ; +A{tag.get}");
    test_replay("more1.swift", "more.txt",
                "top computed.get +Array{ext/1 p/1 pTwice/1 $sSa1MSiRszlE1p4PeerfMp_1pfMu_/0} Gen{stored init subscript In{deep/4} one/1 Made{v} B{a made.get init Keys{case}}} commented/1 commentedTwice/1 $s1M9commented33_BF2F271EE2D3090C367936687504D13BLL4PeerfMp_9commentedfMu_/0 lots/2 C{deinit k/1 st/1 stTwice/1 $s1M1CC2st4PeerfMp_2stfMu_/0} ; ; ;");
    test_failure("die", "failed to receive result from plugin");
    test_failure("crash", "failed to receive result from plugin");
    test_failure("junk", "failed to receive result from plugin");
    test_failure("text", "failed to receive result from plugin");
    test_failure("empty", "failed to receive result from plugin");
    test_failure("huge", "failed to receive result from plugin");
    test_failure("short", "failed to receive result from plugin");
    test_failure("hang", "does not answer");
    test_failure("nothing", "to nothing");
    test_failure("broken", "does not parse");
    test_failure("other", "declaration name 'other' is not covered by macro 'Mem'");
    test_missing_and_named_failures();
    char command[128];
    snprintf(command, sizeof(command), "rm -rf %s", g_folder);
    if (system(command) != 0) failures++;
    printf("mx: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
