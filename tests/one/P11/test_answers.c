/*
 * test_answers.c: what the checker's answers say about single expressions, one to a line. compare.c compares whole
 * programs with the stock compiler. The library is tests/one/prelude.swift or the file given.
 */
#include "check.h"
#include "parser.h"
#include "tq_checker.h"

#include <stdlib.h>

static const char head[] =
    "struct Pair<A, B> { var left: A; var right: B; func swapped() -> Pair<B, A> { fatalError() } }\n"
    "enum Level: Int { case low, high }\n"
    "class Base { init(id: Int) {} }\n"
    "final class Leaf: Base {}\n"
    "func pick<T>(_ first: Bool, _ a: T, _ b: T) -> T { first ? a : b }\n"
    "func low() throws -> Int { 1 }\n"
    "class Shape {\n"
    "    class func make() -> Int { 1 }\n"
    "    static func all() -> Int { make() }\n"
    "    func one() -> Int { Self.make() }\n"
    "    func other() -> Int { Shape.make() }\n"
    "}\n"
    "struct Plain { static func make() -> Int { 1 }; static func all() -> Int { make() } }\n"
    "struct Grid { subscript(row: Int) -> Int { get { row } set { let r = row; let v = newValue } } }\n"
    "func caught(n: Int) -> Int { do { return try low() } catch where n > 3 { return 3 } catch { return 4 } }\n"
    "func cases(n: Int, d: Double, s: String, v: [Int], o: Int?, m: [String: Int], level: Level) throws {\n";

typedef struct Case {
    const char *text, *type;
    const char *callee;             /* the declaration that a call means, NULL: not asked */
    bool open;                      /* may be "not known" for now, never another answer */
} Case;

static const Case cases[] = {
    {"n", "Swift.Int", NULL, false},
    {"n + 1", "Swift.Int", "Int.+", false},
    {"-d", "Swift.Double", NULL, false},
    {"n < 3", "Swift.Bool", "Int.<", false},
    {"n == 3", "Swift.Bool", "Int.==", false},
    {"o == nil", "Swift.Bool", NULL, true},
    {"o ?? 0", "Swift.Int", "??", true},
    {"n > 1 ? n : 0", "Swift.Int", NULL, false},
    {"v[0]", "Swift.Int", "subscript", false},
    {"v.count", "Swift.Int", NULL, false},
    {"m[s]", "Swift.Optional<Swift.Int>", "subscript", false},
    {"[n, 2]", "Swift.Array<Swift.Int>", NULL, false},
    {"(n, s)", "(Swift.Int, Swift.String)", NULL, false},
    {"Pair(left: n, right: s)", "M.Pair<Swift.Int, Swift.String>", "init", false},
    {"Pair<Int, Double>(left: 1, right: 2)", "M.Pair<Swift.Int, Swift.Double>", "init", true},
    {"Pair(left: n, right: s).swapped()", "M.Pair<Swift.String, Swift.Int>", "swapped", false},
    {"Leaf(id: 3)", "M.Leaf", "init", false},
    {"level.rawValue", "Swift.Int", NULL, true},
    {"Level.low", "M.Level", NULL, false},
    {"pick(true, n, 4)", "Swift.Int", "pick", false},
    {"try low()", "Swift.Int", NULL, false},
    {"try? low()", "Swift.Optional<Swift.Int>", NULL, false},
};

enum { CASES = sizeof(cases) / sizeof(*cases) };

static char *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    rewind(f);
    char *text = malloc((size_t)size + 1);
    if (!text) exit(2);
    *len = fread(text, 1, (size_t)size, f);
    text[*len] = '\0';
    fclose(f);
    return text;
}

/* `let c0 = ...` for every case, each on its own line. */
static char *source_of(Arena *arena, uint32_t *first) {
    const char *text = head;
    *first = 1;
    for (const char *c = head; *c; ++c) *first += *c == '\n';
    for (uint32_t i = 0; i < CASES; ++i) text = one_printf(arena, "%s    let c%u = %s\n", text, i, cases[i].text);
    return (char *)(uintptr_t)one_printf(arena, "%s}\n", text);
}

static const AstExpr *value_on_line(const TqFile *f, uint32_t line) {
    for (uint32_t i = 0; i < f->nodes.count; ++i) {
        const TqNode *n = f->nodes.items[i];
        if (n->role == TQ_ROLE_BINDING && n->expr->loc.line == line) return n->expr;
    }
    return NULL;
}

static const char *path_of(OneCx *cx, const Dcl *d) {
    const Dcl *nominal = dcl_nominal(cx, d);
    if (!nominal || d->kind != DCL_FUNC || !nominal->image)
        return d->kind == DCL_INIT ? "init" : d->kind == DCL_SUBSCRIPT ? "subscript"
                                            : one_printf(cx->arena, "%.*s", (int)d->name.len, d->name.ptr);
    return one_printf(cx->arena, "%.*s.%.*s", (int)nominal->name.len, nominal->name.ptr, (int)d->name.len, d->name.ptr);
}

static void check_case(OneCx *cx, const TqApi *api, const Case *c, uint32_t line) {
    const AstExpr *e = value_on_line(api->ctx, line);
    if (!CHECK(e != NULL)) return;
    const Ty *t = api->type(api->ctx, e);
    if (!t && c->open) {
        CHECK(api->why(api->ctx) != NULL);
        return;
    }
    if (!check_text(t ? ty_str(cx, t) : api->why(api->ctx), c->type, __FILE__, __LINE__))
        fprintf(stderr, "    in %s\n", c->text);
    CHECK(api->type(api->ctx, e) == t);                     /* asked twice, the same */
    if (!c->callee) return;
    const TqCall *call = api->call(api->ctx, e);
    if (!check_text(call ? path_of(cx, call->callee.decl) : api->why(api->ctx), c->callee, __FILE__, __LINE__))
        fprintf(stderr, "    in %s\n", c->text);
}

/* What `make` is asked of, in the order of the uses above. */
static void check_bases(OneCx *cx, const TqApi *api) {
    static const struct { TqBase base; const char *type; } want[] = {
        {TQ_BASE_SELF, "M.Shape.Type"},             /* a subclass may be asked */
        {TQ_BASE_EXPR, "(@dynamic_self M.Shape).Type"},
        {TQ_BASE_TYPE, "M.Shape.Type"},
        {TQ_BASE_TYPE, "M.Plain.Type"},
    };
    const TqFile *f = api->ctx;
    uint32_t at = 0;
    for (uint32_t i = 0; i < f->nodes.count; ++i) {
        const AstExpr *e = f->nodes.items[i]->expr;
        bool member = e->kind == EXPR_MEMBER && sv_eq_cstr(e->as.member.member.name, "make");
        if (!member && !(e->kind == EXPR_IDENT && sv_eq_cstr(e->as.ident.name, "make"))) continue;
        const TqRef *r = api->ref(api->ctx, e);
        if (!CHECK(at < 4) || !CHECK(r != NULL)) return;
        CHECK_STR(r->base_type ? ty_str(cx, r->base_type) : NULL, want[at].type);
        CHECK(r->base == want[at].base || (member && r->base == TQ_BASE_TYPE));
        CHECK((r->base == TQ_BASE_SELF) == (r->self != NULL));
        ++at;
    }
    CHECK(at == 4);
}

/* `row` in an accessor is the parameter of the accessor, not of the subscript. */
static void check_accessor_params(OneCx *cx, const TqApi *api) {
    const TqFile *f = api->ctx;
    uint32_t uses = 0;
    for (uint32_t i = 0; i < f->nodes.count; ++i) {
        const AstExpr *e = f->nodes.items[i]->expr;
        if (e->kind != EXPR_IDENT || !sv_eq_cstr(e->as.ident.name, "row")) continue;
        const TqRef *r = api->ref(api->ctx, e);
        const DclParam *params = NULL;
        uint32_t count = 0;
        bool own = false;
        ++uses;
        if (!CHECK(r != NULL && r->decl->parent != NULL && r->decl->parent->kind == DCL_ACCESSOR)) continue;
        CHECK(dcl_params(cx, r->decl->parent, &params, &count));
        for (uint32_t k = 0; k < count; ++k) own |= params[k].decl == r->decl;
        CHECK(own);
    }
    CHECK(uses == 2);
}

int main(int argc, char **argv) {
    size_t len = 0;
    char *prelude = read_file(argc > 1 ? argv[1] : "tests/one/prelude.swift", &len);
    if (!prelude) { fprintf(stderr, "no prelude: run from the root or name it\n"); return 2; }
    OneCx *cx = one_test_cx("M");
    const char *why = NULL;
    uint32_t first = 0;
    char *text = source_of(cx->module->arena, &first);
    ParseResult result = {0};
    if (!CHECK(dcl_add_prelude(cx, prelude, len, &why))) fprintf(stderr, "    %s\n", why);
    cx->module->files[0].source = parse_source_file(cx->module->arena, text, (uint32_t)strlen(text), &result);
    cx->source = cx->module->files[0].source;
    CHECK(result.ok);
    CHECK(dcl_add_source(cx, cx->module->files[0].source, 0));
    const TqApi *api = tq_check_file(cx);
    if (CHECK(api != NULL)) {
        for (uint32_t i = 0; i < CASES; ++i) check_case(cx, api, &cases[i], first + i);
        check_bases(cx, api);
        check_accessor_params(cx, api);
    }
    one_test_cx_free(cx);
    free(prelude);
    return check_done("answers");
}
