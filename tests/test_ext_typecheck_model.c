/* What a type records besides its name: the parts of a composition, the identity of `some` types,
 * how parameters are passed and where a generic parameter is declared. */
#include "../compiler/parser.h"
#include "../compiler/typecheck_internal.h"

#include <stdio.h>
#include <string.h>

static const char source[] =
    "protocol A { associatedtype E; var a: E { get } }\n"
    "protocol B { var b: Int { get } }\n"
    "protocol C { var c: Int { get } }\n"
    "class K { var k = 1 }\n"
    "func order1(_ x: any B & C, _ y: any C & B) {}\n"
    "func withClass(_ x: B & K & Sendable) {}\n"
    "func marked(_ x: any B & Sendable, _ y: AnyObject, _ z: Any, _ w: B & AnyObject) {}\n"
    "func hidden() -> (some B, some B) { (one, one) }\n"
    "struct One: B, C { var b = 1; var c = 2 }\n"
    "let one = One()\n"
    "func plain(_ x: any B) -> any B { x }\n"
    "func passed(_ a: inout Int, _ b: consuming String, _ c: borrowing String, _ d: sending K,\n"
    "            _ e: @autoclosure () -> Int, _ f: @escaping () -> Void, _ g: () -> Void) {}\n"
    "func two(_ f: ((Int, Int)) -> Int, _ g: @escaping (Int, Int) -> Int) {}\n"
    "func generic<T: A, U>(_ t: T, _ u: U, _ e: T.E) {}\n"
    "struct Box<V> { func put<W>(_ v: V, _ w: W) {} }\n";

static unsigned checks, failures;

static void check(bool ok, const char *what) {
    ++checks;
    if (ok) return;
    ++failures;
    fprintf(stderr, "FAIL %s\n", what);
}

static const TcFuncParam *params(const TcContext *ctx, const char *name, uint32_t count) {
    static const TcFuncParam none[8];
    TcType *fn = tc_lookup_global_type(ctx, name);
    bool ok = fn && fn->kind == TC_TY_FUNC && fn->as.func.param_count == count;
    check(ok, name);
    return ok ? fn->as.func.params : none;
}

static uint32_t part_count(const TcContext *ctx, const TcType *ty) {
    uint32_t n = 0;
    (void)tc_composition_parts(ctx, ty, &n);
    return n;
}

static bool placed(const TcContext *ctx, const TcType *ty, uint32_t depth, uint32_t index) {
    TcGenPlace p = tc_gen_place(ctx, ty);
    return p.kind == TC_GEN_PARAM_PLACE && p.depth == depth && p.index == index;
}

int main(void) {
    Arena arena;
    arena_init(&arena, 65536);
    ParseResult parsed = {0};
    const SourceFile *file = parse_source_file(&arena, source, sizeof(source) - 1, &parsed);
    check(file && parsed.ok, "parses");
    TcOptions options = {.check_missing_return = true};
    TcContext *ctx = tc_create(&options);
    TcResult result = {0};
    bool ok = tc_check_files(ctx, &file, 1, &result);
    check(ok, "no error");
    if (!ok) tc_print_diags(ctx, stderr);

    const TcFuncParam *p = params(ctx, "order1", 2);
    check(p[0].type && part_count(ctx, p[0].type) == 2, "two parts");
    check(p[0].type && p[0].type->as.nominal.type_def_idx == p[1].type->as.nominal.type_def_idx, "order has no meaning");

    p = params(ctx, "withClass", 1);
    uint32_t n = 0;
    const TcType *const *parts = tc_composition_parts(ctx, p[0].type, &n);
    check(n == 2 && sv_eq_cstr(parts[0]->as.nominal.name, "K"), "class first");
    check(p[0].type && p[0].type->exist == TC_EXIST_SENDABLE, "Sendable is kept");

    p = params(ctx, "marked", 4);
    check(p[0].type && p[0].type->kind == TC_TY_NOMINAL && p[0].type->exist == TC_EXIST_SENDABLE, "B & Sendable");
    check(p[1].type && p[1].type->kind == TC_TY_ANY && p[1].type->exist == TC_EXIST_ANY_OBJECT, "AnyObject");
    check(p[2].type && p[2].type->kind == TC_TY_ANY && !p[2].type->exist, "Any");
    check(p[3].type && p[3].type->kind == TC_TY_NOMINAL && p[3].type->exist == TC_EXIST_ANY_OBJECT, "B & AnyObject");

    TcType *fn = tc_lookup_global_type(ctx, "hidden");
    const TcType *ret = fn ? fn->as.func.ret : NULL;
    bool pair = ret && ret->kind == TC_TY_TUPLE && ret->as.tuple.count == 2;
    check(pair, "pair of opaque types");
    if (pair) {
        const TcOpaque *x = ret->as.tuple.elems[0].type->opaque, *y = ret->as.tuple.elems[1].type->opaque;
        check(x && y && x->syntax && y->syntax && x->syntax != y->syntax, "each some is a type of its own");
    }
    fn = tc_lookup_global_type(ctx, "plain");
    check(fn && !fn->as.func.ret->opaque, "any is not opaque");

    p = params(ctx, "passed", 7);
    check(p[0].facts.own == TC_OWN_INOUT && p[0].is_inout, "inout");
    check(p[1].facts.own == TC_OWN_CONSUMING, "consuming");
    check(p[2].facts.own == TC_OWN_BORROWING, "borrowing");
    check(p[3].facts.sending, "sending");
    check(p[4].facts.autoclosure && p[4].facts.noescape, "autoclosure");
    check(p[4].type && p[4].type->kind == TC_TY_FUNC && !p[4].type->as.func.param_count, "autoclosure has no parameter");
    check(p[5].facts.escaping && !p[5].facts.noescape, "escaping");
    check(p[6].facts.noescape && !p[6].facts.autoclosure, "noescape");
    p = params(ctx, "two", 2);
    check(p[0].type && p[0].type->as.func.param_count == 1, "one pair");
    check(p[1].type && p[1].type->as.func.param_count == 2, "two values");

    p = params(ctx, "generic", 3);
    check(placed(ctx, p[0].type, 0, 0) && placed(ctx, p[1].type, 0, 1), "places in a function");
    TcGenPlace member = tc_gen_place(ctx, p[2].type);
    check(member.kind == TC_GEN_MEMBER_PLACE && sv_eq_cstr(member.member, "E") && placed(ctx, member.base, 0, 0),
          "associated type of a parameter");

    uint32_t box = tc_find_typedef_idx(ctx, sv_from_cstr("Box"));
    const TcMemberDef *put = NULL;
    for (uint32_t i = 0; box != TC_NO_INDEX && i < ctx->typedefs[box].member_count; ++i)
        if (sv_eq_cstr(ctx->typedefs[box].members[i].name, "put")) put = &ctx->typedefs[box].members[i];
    check(put && placed(ctx, put->params[0].type, 0, 0) && placed(ctx, put->params[1].type, 1, 0), "method of a generic type");

    tc_destroy(ctx);
    arena_free(&arena);
    printf("type model: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
