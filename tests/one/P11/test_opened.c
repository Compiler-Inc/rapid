/*
 * test_opened.c: which existential arguments are opened for a generic parameter, in language modes 5 and 6. The expected
 * answers were printed by programs that the stock compiler 6.4.4 compiled in both modes (`T.self` in the called function).
 */
#include "check.h"
#include "parser.h"
#include "tq_checker.h"

#include <stdlib.h>

static const char head[] =
    "protocol P {}\n"
    "struct G<T> { var t: T }\n"
    "func tt<T>(_ t: T) {}\n"
    "func open1<T: P>(_ t: T) {}\n"
    "func optional<T: P>(_ t: T?) {}\n"
    "func taker<T: P>(_ t: T, _ f: (T) -> Void) {}\n"
    "func box<T>(_ t: T) -> G<T> { fatalError() }\n"
    "func list<T>(_ t: T) -> [T] { fatalError() }\n"
    "func same<T>(_ t: T) -> T { fatalError() }\n"
    "func meta<T>(_ t: T.Type) {}\n"
    "func two<T: P, U: P>(_ t: T, _ u: U) {}\n"
    "struct H { func m<T>(_ t: T) {} }\n"
    "struct V<A> { var p: any P }\n"
    "struct W {\n"
    "    var p: any P\n"
    "    func p(_ i: Int) {}\n"
    "    subscript(_ i: Int) -> any P { p }\n"
    "    subscript(_ s: String) -> any P { p }\n"
    "}\n"
    "struct Single { var p: any P; subscript(_ i: Int) -> any P { p } }\n"
    "protocol K { var p: any P { get } }\n"
    "func opt<T>(_ t: T?) {}\n"
    "func io<T>(_ t: inout T) {}\n"
    "func pairSame<T>(_ a: T, _ b: T) {}\n"
    "func producer<T>(_ a: T, _ f: () -> T) {}\n"
    "func ioBeside<T>(_ a: T, _ b: inout T) {}\n"
    "func ioCb<T>(_ a: T, _ f: ((inout T) -> Void) -> Void) {}\n"
    "func ovSame(_ i: Int) -> any P { fatalError() }\n"
    "func ovSame(_ d: Double) -> any P { fatalError() }\n"
    "func ovDiff(_ i: Int) -> any P { fatalError() }\n"
    "func ovDiff(_ s: String) -> Int { 1 }\n"
    "func ovArity(_ i: Int) -> any P { fatalError() }\n"
    "func ovArity(_ i: Int, _ j: Int) -> Int { 1 }\n"
    "infix operator +++\n"
    "func +++(_ l: any P, _ r: any P) -> any P { l }\n"
    "infix operator |||\n"
    "func |||<T>(_ l: T?, _ r: T) -> T { r }\n"
    "func |||<T>(_ l: T?, _ r: T?) -> T? { r }\n"
    "func throwsP() throws -> any P { fatalError() }\n"
    "func cases(x: any P, m: any P.Type, a: [any P], h: H, e: any Error, s: Int, v: V<Int>, w: W, u: Single, k: any K, o: (any P)?) {\n"
    "    var y = x\n";

typedef struct Case {
    const char *text;
    int mode5, mode6;               /* how many arguments are opened, -1: we do not know yet */
} Case;

static const Case cases[] = {
    {"tt(x)", 0, 1},
    {"tt((x))", 0, 1},
    {"open1(x)", 1, 1},
    {"optional(x)", 1, 1},
    {"taker(x, { _ in })", 1, 1},
    {"box(x)", 0, 0},
    {"list(x)", 0, 1},
    {"same(x)", 0, 1},
    {"tt(same(x))", 0, 1},
    {"tt(a[0])", 0, 1},
    {"tt(m)", 0, 1},
    {"two(x, x)", 2, 2},
    {"h.m(x)", 0, 1},
    {"tt(e)", 0, 1},
    {"tt(x as any P)", 0, 0},
    {"tt((x as any P))", 0, 1},
    {"tt(s)", 0, 0},
    {"io(&y)", 0, 1},
    {"tt(v.p)", 0, 1},
    {"tt(k.p)", 0, 1},
    {"tt(w.p)", 0, 0},
    {"opt(o)", 0, 0},
    {"opt(x)", 0, 1},
    {"tt(s == 1 ? x : y)", 0, 0},
    {"tt(x +++ y)", 0, 1},
    {"tt(o ||| x)", 0, 0},
    {"tt(x as! any P)", 0, 0},
    {"tt((x as! any P))", 0, 1},
    {"tt(o!)", 0, 1},
    {"tt(ovSame(1))", 0, 1},
    {"tt(ovDiff(1))", 0, 0},
    {"tt(ovArity(1))", 0, 1},
    {"tt(u[0])", 0, 1},
    {"tt(w[0])", 0, 0},
    {"tt((try? throwsP())!)", 0, 0},
    {"tt(try! throwsP())", 0, 1},
    {"pairSame(x, y)", 0, 0},
    {"producer(x, { y })", 0, 0},
    {"ioBeside(x, &y)", 0, 0},
    {"ioCb(x, { _ in })", 0, 0},
    {"meta((any P).self)", 0, 0},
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
    for (uint32_t i = 0; i < CASES; ++i) text = one_printf(arena, "%s    let c%u: Any = %s\n", text, i, cases[i].text);
    return (char *)(uintptr_t)one_printf(arena, "%s}\n", text);
}

static const AstExpr *value_on_line(const TqFile *f, uint32_t line) {
    for (uint32_t i = 0; i < f->nodes.count; ++i) {
        const TqNode *n = f->nodes.items[i];
        if (n->role == TQ_ROLE_BINDING && n->expr->loc.line == line) return n->expr;
    }
    return NULL;
}

static void check_case(const TqApi *api, const Case *c, uint32_t line, int want) {
    const AstExpr *e = value_on_line(api->ctx, line);
    const TqCall *call = e ? api->call(api->ctx, e) : NULL;
    if (want < 0) {
        CHECK(e != NULL && call == NULL);
        return;
    }
    int found = 0;
    for (uint32_t i = 0; call && i < call->arg_count; ++i) found += call->args[i].opened != NULL;
    const Ty *t = call ? api->type(api->ctx, e) : NULL;
    bool right = CHECK(call != NULL);
    right = CHECK(found == want) && right;
    right = CHECK(t != NULL && !(t->flags & TY_HAS_OPENED)) && right;
    if (right) return;
    fprintf(stderr, "    in %s: %d opened, %s\n", c->text, found, call && t ? "" : api->why(api->ctx));
}

static void check_mode(const char *prelude, size_t len, uint32_t mode) {
    OneCx *cx = one_test_cx("M");
    ((OneOptions *)(uintptr_t)cx->options)->language_mode = mode;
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
    for (uint32_t i = 0; CHECK(api != NULL) && i < CASES; ++i)
        check_case(api, &cases[i], first + i, mode == 5 ? cases[i].mode5 : cases[i].mode6);
    one_test_cx_free(cx);
}

static const char erased_head[] =
    "protocol Q {}\n"
    "struct QImpl: Q {}\n"
    "class Base {}\n"
    "struct Box<T> { var v: T }\n"
    "protocol ParamP<Item> { associatedtype Item }\n"
    "struct ParamImpl<T>: ParamP { typealias Item = T }\n"
    "protocol P {\n"
    "    associatedtype A\n"
    "    associatedtype B: Q\n"
    "    associatedtype C: Base\n"
    "    associatedtype D: Base & Q\n"
    "    func retSelf() -> Self\n"
    "    func retSelfArr() -> [Self]\n"
    "    func retSelfDict() -> [String: Self]\n"
    "    func retSelfTuple() -> (Self, Int)\n"
    "    func retSelfMeta() -> Self.Type\n"
    "    func retSelfFn() -> () -> Self\n"
    "    func retReadCb() -> ((Self) -> Void) -> Void\n"
    "    func retA() -> A\n"
    "    func retAOpt() -> A?\n"
    "    func retAArr() -> [A]\n"
    "    func retADict() -> [String: A]\n"
    "    func retATuple() -> (A, B)\n"
    "    func retAMeta() -> A.Type\n"
    "    func retB() -> B\n"
    "    func retBMeta() -> B.Type\n"
    "    func retC() -> C\n"
    "    func retD() -> D\n"
    "    func retBoxSelf() -> Box<Self>\n"
    "    func retBoxA() -> Box<A>\n"
    "    func retContraFn() -> (Self) -> Void\n"
    "    func retInoutCb() -> ((inout Self) -> Void) -> Void\n"
    "}\n"
    "extension P {\n"
    "    func retOpaqueQ() -> some Q { QImpl() }\n"
    "    func retOpaqueParamSelf() -> some ParamP<Self> { ParamImpl<Self>() }\n"
    "}\n"
    "func getA<T: P>(_ x: T) -> T.A { x.retA() }\n"
    "func getB<T: P>(_ x: T) -> T.B { x.retB() }\n"
    "func getAArr<T: P>(_ x: T) -> [T.A] { x.retAArr() }\n"
    "func erasedCases(_ p: any P) {\n";

typedef struct ErasedCase {
    const char *text;
    const char *want;       /* expected ty_str, NULL if illegal / must be refused */
} ErasedCase;

static const ErasedCase erased_cases[] = {
    {"p.retSelf()", "any M.P"},
    {"p.retSelfArr()", "Swift.Array<any M.P>"},
    {"p.retSelfDict()", "Swift.Dictionary<Swift.String, any M.P>"},
    {"p.retSelfTuple()", "(any M.P, Swift.Int)"},
    {"p.retSelfMeta()", "any M.P.Type"},
    {"p.retSelfFn()", "() -> any M.P"},
    {"p.retReadCb()", "(@noescape (any M.P) -> ()) -> ()"},
    {"p.retA()", "Any"},
    {"p.retAOpt()", "Swift.Optional<Any>"},
    {"p.retAArr()", "Swift.Array<Any>"},
    {"p.retADict()", "Swift.Dictionary<Swift.String, Any>"},
    {"p.retATuple()", "(Any, any M.Q)"},
    {"p.retAMeta()", "any Any.Type"},
    {"p.retB()", "any M.Q"},
    {"p.retBMeta()", "any M.Q.Type"},
    {"p.retC()", "M.Base"},
    {"p.retD()", "any M.Base & M.Q"},
    {"p.retOpaqueQ()", "any M.Q"},
    {"getA(p)", "Any"},
    {"getB(p)", "any M.Q"},
    {"getAArr(p)", "Swift.Array<Any>"},
    /* Negative controls: invariant / contravariant positions must be rejected. */
    {"p.retBoxSelf()", NULL},
    {"p.retBoxA()", NULL},
    {"p.retContraFn()", NULL},
    {"p.retInoutCb()", NULL},
    {"p.retOpaqueParamSelf()", NULL},
};

enum { ERASED_CASES = sizeof(erased_cases) / sizeof(*erased_cases) };

static void check_erased_mode(const char *prelude, size_t len, uint32_t mode) {
    OneCx *cx = one_test_cx("M");
    ((OneOptions *)(uintptr_t)cx->options)->language_mode = mode;
    const char *why = NULL;
    uint32_t first = 1;
    const char *text = erased_head;
    for (const char *c = erased_head; *c; ++c) first += *c == '\n';
    for (uint32_t i = 0; i < ERASED_CASES; ++i)
        text = one_printf(cx->module->arena, "%s    let e%u = %s\n", text, i, erased_cases[i].text);
    char *src = (char *)(uintptr_t)one_printf(cx->module->arena, "%s}\n", text);
    ParseResult result = {0};
    if (!CHECK(dcl_add_prelude(cx, prelude, len, &why))) fprintf(stderr, "    %s\n", why);
    cx->module->files[0].source = parse_source_file(cx->module->arena, src, (uint32_t)strlen(src), &result);
    cx->source = cx->module->files[0].source;
    CHECK(result.ok);
    CHECK(dcl_add_source(cx, cx->module->files[0].source, 0));
    const TqApi *api = tq_check_file(cx);
    for (uint32_t i = 0; CHECK(api != NULL) && i < ERASED_CASES; ++i) {
        const AstExpr *e = value_on_line(api->ctx, first + i);
        const Ty *t = e ? api->type(api->ctx, e) : NULL;
        if (!erased_cases[i].want) {
            if (!CHECK(t == NULL))
                fprintf(stderr, "    erased[mode %u] %s: expected NULL, got %s\n", mode, erased_cases[i].text, ty_str(cx, t));
            continue;
        }
        bool ok = CHECK(t != NULL && !(t->flags & (TY_HAS_OPENED | TY_HAS_SELF)));
        if (ok) ok = check_text(ty_str(cx, t), erased_cases[i].want, __FILE__, __LINE__);
        if (!ok)
            fprintf(stderr, "    erased[mode %u] %s: %s\n", mode, erased_cases[i].text,
                    t ? ty_str(cx, t) : api->why(api->ctx));
    }
    one_test_cx_free(cx);
}

int main(int argc, char **argv) {
    size_t len = 0;
    char *prelude = read_file(argc > 1 ? argv[1] : "tests/one/prelude.swift", &len);
    if (!prelude) { fprintf(stderr, "no prelude: run from the root or name it\n"); return 2; }
    check_mode(prelude, len, 5);
    check_mode(prelude, len, 6);
    check_erased_mode(prelude, len, 5);
    check_erased_mode(prelude, len, 6);
    free(prelude);
    return check_done("opened arguments");
}
