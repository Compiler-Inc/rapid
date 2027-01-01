/*
 * test_places.c: what can be assigned to, what leaves a closure, what a body returns, and programs that are wrong or
 * damaged. The expectations stand behind `//:` in the programs. They are those of the stock compiler, read off its tree
 * or seen in what its programs do:
 *
 *   place:x value:x    every use of the name x on the line can be assigned to, or cannot
 *   open:x             the type of x is not known here, and there is a reason
 *   gives:f runs:f     the only statement of the function f is its value, or is not
 *   calm throws        the closures of the line throw nothing, or do
 *   child:x calmchild:x   the `async let` x throws, or does not
 *   literals           every literal of the line has its init
 *   known              every expression of the line has a type
 *   reads writes       the first key path of the line is a plain KeyPath, or can write
 *   fails:f safe:f     the call of f on the line throws, or does not
 *   is:x=Swift.Int     the variable or property x of the line has this type
 */
#include "check.h"
#include "expand.h"
#include "parser.h"
#include "tq_checker.h"

#include <stdlib.h>

static const char places[] =
    "func opt<T>(_ x: T) -> T? { x }  //: gives:opt\n"
    "func thrower(_ x: Int) throws -> Int { x }\n"
    "func fetch() async throws -> Int { 1 }  //: literals\n"
    "func quiet() async -> Int { 1 }\n"
    "func apply(_ f: (inout Int) -> Void) { var x = 1; f(&x) }  //: place:x\n"
    "func each(_ f: (Int) -> Void) { f(1) }\n"
    "func early(_ c: Bool) -> Int { if c { return 1 } else { return 2 } }  //: runs:early\n"
    "func value(_ c: Bool) -> Int { if c { 1 } else { 2 } }  //: gives:value\n"
    "func mixed(_ c: Bool) -> Int { if c { return 1 } else { fatalError() } }  //: runs:mixed\n"
    "func inner() {\n"
    "  let f = { try? opt(try thrower(1)) }  //: calm\n"
    "  let g = { try! thrower(try thrower(2)) }  //: calm\n"
    "  let h = { try thrower((try? thrower(2)) ?? thrower(3)) }  //: throws\n"
    "  _ = (f, g, h)\n"
    "}\n"
    "func kids() async throws -> Int {\n"
    "  async let a = fetch()  //: child:a\n"
    "  async let b = quiet()  //: calmchild:b\n"
    "  async let c = try? fetch()  //: calmchild:c\n"
    "  _ = await c\n"
    "  return try await a + b\n"
    "}\n"
    "func closures() {\n"
    "  apply { $0 += 1 }  //: place:$0 literals\n"
    "  apply { (x: inout Int) in x = 5 }  //: place:x\n"
    "  apply { x in x -= 1 }  //: place:x\n"
    "  each { x in _ = x }  //: value:x\n"
    "}\n"
    "func later(_ p: Int) -> Int {\n"
    "  let a: Int\n"
    "  let b: Int\n"
    "  let c = p  //: value:p\n"
    "  (a, b) = (1, 2)  //: place:a place:b\n"
    "  return a + b + c  //: value:c\n"
    "}\n"
    "func deferred(_ p: Int) -> Int {\n"
    "  let a: Int\n"
    "  a = p  //: place:a value:p\n"
    "  let f = { a }  //: value:a\n"
    "  func g() -> Int { a }  //: value:a\n"
    "  return f() + g()\n"
    "}\n"
    "final class Node {\n"
    "  var n = 1\n"
    "  let k: Int\n"
    "  init() {\n"
    "    self.k = 2  //: value:self place:k\n"
    "    n = self.k  //: place:n place:k\n"
    "  }\n"
    "}\n"
    "struct Bag {\n"
    "  var n = 0\n"
    "  private(set) var held = 1\n"
    "  init() { self.n = 2 }  //: place:self place:n\n"
    "  mutating func all() {\n"
    "    each { n += $0 }  //: place:n value:$0\n"
    "    each { self.n += $0 }  //: place:self place:n\n"
    "    func more() { n += 1; held = 2 }  //: place:n place:held\n"
    "    more()\n"
    "  }\n"
    "  consuming func eat() -> Int { n += 1; return n }  //: place:n\n"
    "  func plain() -> Int { n }  //: value:n\n"
    "  var half: Int { get { n / 2 } set { n = newValue * 2 } } \n"
    "  static func make() -> Bag { Bag() }\n"
    "}\n"
    "extension Bag { mutating func again() { held += 1 } }  //: place:held\n"
    "actor Bank { var total = 0; func add() { total += 1 } }  //: place:total\n"
    "func outside(_ b: Bag, _ c: inout Bag, _ d: Bank, _ e: Node) async -> Int {\n"
    "  c.n = b.n  //: place:c value:b\n"
    "  e.n = c.held  //: value:e value:held\n"
    "  return await d.total  //: value:total\n"
    "}\n"
    "struct Same { var v = 1; init() {} }\n"
    "func run(_ f: () -> Int) -> Int { f() }\n"
    "func hidden() -> Int { run { struct Same { var v = 2.5; init() {} }; return Int(Same().v) } }\n"
    "func which() -> Int { Same().v }  //: value:v\n"
    "struct Path { var n = 0 }\n"
    "func paths() { let k = \\Path.n; _ = k }  //: value:k\n"
    "func held() { _ = \\Bag.held; _ = \\Path.n }  //: reads\n"
    "extension Bag { func own() { _ = \\Bag.held } }  //: known writes\n"
    "func ignored() { _ = (1, 2.5) }  //: known\n"
    "func unused() { _ = \\Path.n }  //: known writes\n";

static const char throwing[] =
    "func thrower(_ x: Int) throws -> Int { x }\n"
    "func maybe(_ f: (() throws -> Int)?) rethrows -> Int { 1 }\n"
    "func lazily(_ a: Int, _ b: @autoclosure () throws -> Int) rethrows -> Int { try b() }\n"
    "func again(_ f: () throws -> Int) rethrows -> Int { try f() }\n"
    "func mapped(_ f: (Int) throws -> Int) rethrows -> Int { try f(1) }\n"
    "func or(_ a: Int?) -> Int { 1 }\n"
    "func preset(_ f: () throws -> Int = { 1 }, n: Int) rethrows -> Int { try f() }\n"
    "func forwards(_ f: () -> Int) throws {\n"
    "  _ = try maybe { try thrower(1) }  //: fails:maybe\n"
    "  _ = try again { try thrower(1) }  //: fails:again\n"
    "  _ = try mapped { try thrower($0) }  //: fails:mapped\n"
    "  _ = try (mapped { $0 + 1 }, thrower(1))  //: safe:mapped fails:thrower\n"
    "  _ = try (maybe(f), thrower(1))  //: safe:maybe fails:thrower\n"
    "  _ = try (maybe(nil), thrower(1))  //: safe:maybe\n"
    "  _ = try lazily(1, thrower(2))  //: fails:lazily\n"
    "  _ = try (lazily(1, 2), thrower(1))  //: safe:lazily\n"
    "  _ = try (lazily(1, or(try? thrower(2))), thrower(1))  //: safe:lazily\n"
    "  _ = try lazily(1, lazily(2, thrower(3)))  //: fails:lazily\n"
    "  _ = try? lazily(1, thrower(2))  //: fails:lazily\n"
    "  _ = try preset(n: 4)  //: fails:preset\n"
    "}\n"
    "func shadow() -> Int {\n"
    "  let x = 1\n"
    "  struct S {\n"
    "    var x: Int { get throws { 5 } }\n"
    "    func g() -> () throws -> Int { { try self.x } }  //: throws\n"
    "    func h() -> Int { x }  //: open:x\n"          /* the checker takes the outer one, which is wrong */
    "  }\n"
    "  return x\n"
    "}\n"
    "final class Outer {\n"
    "  func go() -> () -> Int {\n"
    "    { [self] in\n"
    "      struct Inside { var five: Double { 5 }; func get() -> Double { five }; func me() -> Inside { self } }"
    "  //: known\n"
    "      return 1\n"
    "    }\n"
    "  }\n"
    "}\n"
    "func none<V>(_ t: V.Type) -> V? { nil }\n"
    "struct Straight<T, U> { var one = none(U.self) }  //: is:one=Swift.Optional<$0_1>\n"
    "struct Crossed<U, T> { var two = none(U.self) }  //: is:two=Swift.Optional<$0_0>\n"
    "class CoBase {}\n"
    "class CoMid: CoBase {}\n"
    "class CoSub: CoMid {}\n"
    "class CoSub2: CoMid {}\n"
    "protocol CoProto {}\n"
    "struct CoImpl: CoProto {}\n"
    "func coalesceContext(_ n: Int?, _ s: CoSub?, _ s2: CoSub2, _ b: CoBase, _ a: Any, _ c: CoImpl?, _ p: any CoProto) {\n"
    "  let d1: Int?? = Optional<Int>.none  //: known\n"
    "  let d2: CoBase?? = Optional<CoSub>.none  //: known\n"
    "  let d3: CoBase? = Optional<CoSub>.some(CoSub())  //: known\n"
    "  let m1: CoBase? = s.map { $0 }  //: known\n"
    "  let m2: Any? = n.map { $0 + 1 }  //: known\n"
    "  let m3: (any CoProto)? = c.map { $0 }  //: known\n"
    "  _ = (d1, d2, d3, m1, m2, m3, s2, b, a, p)\n"
    "}\n"
    "struct InitDefaulted { var a: Int = 1; var b: String = \"x\" }\n"
    "struct InitGuarded { let x: Int; @available(*, unavailable) init() { self.x = 0 }; init(_ x: Int) { self.x = x } }\n"
    "struct InitCond<T> { let v: T; init(_ v: T) { self.v = v } }\n"
    "extension InitCond where T == String { init(blank: ()) { self.v = \"\" } }\n"
    "class InitBase { let x: Int; init(_ x: Int) { self.x = x } }\n"
    "class InitSub: InitBase {}\n"
    "struct InitDual { let x: Int; init(_ x: Int) { self.x = x }; init(_ s: String) { self.x = s.count } }\n"
    "func initPipe<A, B>(_ f: (A) -> B, _ a: A) -> B { f(a) }\n"
    "func initRefs() {\n"
    "  let f1: () -> InitDefaulted = InitDefaulted.init  //: known\n"
    "  let f2: (Int, String) -> InitDefaulted = InitDefaulted.init  //: known\n"
    "  let f3 = InitGuarded.init  //: known\n"
    "  let f4 = InitCond<Int>.init  //: known\n"
    "  let f5: (Int) -> InitSub = InitSub.init  //: known\n"
    "  let f6: ((Int) -> InitDual)?? = InitDual.init  //: known\n"
    "  let f7 = initPipe(InitDual.init, \"hi\")  //: known\n"
    "  _ = (f1, f2, f3, f4, f5, f6, f7)\n"
    "}\n";

static const char main_file[] =
    "guard let speed = opt(3) else { fatalError() }\n"
    "func opt(_ x: Int) -> Int? { x }\n"
    "private(set) var level = 4\n"
    "func here() { level = 5 }  //: place:level\n";
static const char other_file[] =
    "func there() -> Int { level }  //: value:level\n"
    "func fast() -> Int { speed }  //: open:speed\n"
    "func own(_ speed: Double) -> Double { speed }  //: value:speed\n";

static const char faulty[] =
    "protocol P { func q() }\n"
    "struct D { var bad: Missing }\n"
    "func fine() -> Int { 3 }\n"
    "func wrong() -> Int { let x: Int = \"s\"; return x }\n"
    "func also() -> Int { 4 }\n";

typedef struct Program {
    OneCx *cx;
    const TqApi *api[2];
} Program;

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

static const char *prelude;
static size_t prelude_len;

/* False: a file does not parse, so that nobody asks the checker about it. */
static bool open_program(Program *p, const char *const *texts, uint32_t count) {
    const char *why = NULL;
    *p = (Program){.cx = one_test_cx("M")};
    OneCx *cx = p->cx;
    OneModule *m = cx->module;
    m->files = ONE_NEW_N(m->arena, OneFile, count);
    m->file_count = count;
    if (!CHECK(dcl_add_prelude(cx, prelude, prelude_len, &why))) return false;
    for (uint32_t i = 0; i < count; ++i) {
        ParseResult result = {0};
        m->files[i].source = parse_source_file(m->arena, texts[i], (uint32_t)strlen(texts[i]), &result);
        if (!result.ok || !m->files[i].source) return false;
        one_normal_forms(cx, m->files[i].source);
    }
    for (uint32_t i = 0; i < count; ++i) { cx->file = i; dcl_add_names(cx, m->files[i].source, i); }
    for (uint32_t i = 0; i < count; ++i) { cx->file = i; dcl_add_members(cx, m->files[i].source, i); }
    for (uint32_t i = 0; i < count; ++i) {
        cx->file = i;
        cx->source = m->files[i].source;
        cx->checks = NULL;
        p->api[i] = tq_check_file(cx);
    }
    return true;
}

/* ---- Expectations ---- */

static StrView name_of(const AstExpr *e) {
    if (e->kind == EXPR_IDENT) return e->as.ident.name;
    if (e->kind == EXPR_SELF) return sv_from_cstr("self");
    return e->kind == EXPR_MEMBER ? e->as.member.member.name : sv_empty();
}

static void expect_uses(const TqApi *api, uint32_t line, StrView what, StrView name) {
    const TqFile *f = api->ctx;
    uint32_t uses = 0;
    for (uint32_t i = 0; i < f->nodes.count; ++i) {
        const AstExpr *e = f->nodes.items[i]->expr;
        if (e->loc.line != line || !name.len || !sv_eq(name_of(e), name)) continue;
        ++uses;
        bool place = false;
        bool ok = sv_eq_cstr(what, "open") ? !api->type(api->ctx, e) && api->why(api->ctx)
                : api->is_lvalue(api->ctx, e, &place) && place == sv_eq_cstr(what, "place");
        if (!CHECK(ok)) fprintf(stderr, "    line %u: %.*s:%.*s, %s\n", line, (int)what.len, what.ptr, (int)name.len,
                                name.ptr, api->why(api->ctx));
    }
    if (!CHECK(uses > 0)) fprintf(stderr, "    line %u has no %.*s\n", line, (int)name.len, name.ptr);
}

static void expect_body(OneCx *cx, const TqApi *api, StrView name, bool gives) {
    DclList top = {0};
    CHECK(dcl_top_level(cx, 0, &top));
    for (uint32_t i = 0; i < top.count; ++i) {
        if (!sv_eq(top.items[i]->name, name)) continue;
        const TqBody *b = api->body_of(api->ctx, top.items[i]);
        CHECK(b && b->implicit_return == gives);
        return;
    }
    CHECK(!"a function of that name");
}

static void expect_closures(const TqApi *api, uint32_t line, bool throws) {
    const TqFile *f = api->ctx;
    uint32_t seen = 0;
    for (uint32_t i = 0; i < f->nodes.count; ++i) {
        const AstExpr *e = f->nodes.items[i]->expr;
        if (e->kind != EXPR_CLOSURE || e->loc.line != line) continue;
        const TqClosure *c = api->closure(api->ctx, e);
        ++seen;
        if (!CHECK(c && !c->type->as.func.thrown == !throws))
            fprintf(stderr, "    line %u: %s\n", line, c ? "the other" : api->why(api->ctx));
    }
    CHECK(seen > 0);
}

static void expect_child(const TqApi *api, uint32_t line, bool throws) {
    const TqFile *f = api->ctx;
    for (uint32_t i = 0; i < f->nodes.count; ++i) {
        const TqNode *n = f->nodes.items[i];
        if (n->role != TQ_ROLE_BINDING || n->expr->loc.line != line) continue;
        bool known = false;
        const Ty *t = api->async_let_thrown(api->ctx, n->binding_decl, 0, &known);
        if (!CHECK(known && !t == !throws)) fprintf(stderr, "    line %u: %s\n", line, api->why(api->ctx));
        return;
    }
    CHECK(!"an async let");
}

static void expect_literals(const TqApi *api, uint32_t line) {
    const TqFile *f = api->ctx;
    for (uint32_t i = 0; i < f->nodes.count; ++i) {
        const AstExpr *e = f->nodes.items[i]->expr;
        if (e->loc.line != line || !tq_is_literal(e)) continue;
        const TqLiteral *lit = api->literal(api->ctx, e);
        if (!CHECK(lit && lit->init)) fprintf(stderr, "    line %u: %s\n", line, api->why(api->ctx));
    }
}

static void expect_known(const TqApi *api, uint32_t line) {
    const TqFile *f = api->ctx;
    uint32_t seen = 0;
    for (uint32_t i = 0; i < f->nodes.count; ++i) {
        const AstExpr *e = f->nodes.items[i]->expr;
        if (e->loc.line != line || e->kind == EXPR_WILDCARD) continue;
        ++seen;
        if (!CHECK(api->type(api->ctx, e) != NULL)) fprintf(stderr, "    line %u: %s\n", line, api->why(api->ctx));
    }
    CHECK(seen > 0);
}

static void expect_path(OneCx *cx, const TqApi *api, uint32_t line, bool reads) {
    const TqFile *f = api->ctx;
    for (uint32_t i = 0; i < f->nodes.count; ++i) {
        const AstExpr *e = f->nodes.items[i]->expr;
        if (e->loc.line != line || e->kind != EXPR_KEYPATH) continue;
        const TqKeyPath *k = api->key_path(api->ctx, e);
        if (CHECK(k != NULL)) CHECK((ty_decl(k->type) == dcl_known(cx, DCL_K_KEY_PATH)) == reads);
        return;
    }
    CHECK(!"a key path");
}

static void expect_call(const TqApi *api, uint32_t line, StrView name, bool throws) {
    const TqFile *f = api->ctx;
    uint32_t seen = 0;
    for (uint32_t i = 0; i < f->nodes.count; ++i) {
        const AstExpr *e = f->nodes.items[i]->expr;
        if (e->loc.line != line || e->kind != EXPR_CALL || !sv_eq(name_of(tq_strip(e->as.call.callee)), name)) continue;
        const TqCall *c = api->call(api->ctx, e);
        ++seen;
        if (!CHECK(c && c->can_throw == throws))
            fprintf(stderr, "    line %u: %.*s, %s\n", line, (int)name.len, name.ptr,
                    c ? "the other" : api->why(api->ctx));
    }
    CHECK(seen > 0);
}

/* `rule` is name=type. */
static void expect_property(OneCx *cx, uint32_t line, StrView rule) {
    uint32_t cut = 0;
    while (cut < rule.len && rule.ptr[cut] != '=') ++cut;
    const StrView name = sv_make(rule.ptr, cut);
    DclList top = {0};
    CHECK(dcl_top_level(cx, 0, &top));
    for (uint32_t i = 0; i < top.count; ++i) {
        DclList own = {0};
        if (top.items[i]->loc.line != line || !dcl_is_type(top.items[i])) continue;
        CHECK(dcl_members(cx, top.items[i], &own));
        for (uint32_t k = 0; k < own.count; ++k) {
            if (own.items[k]->kind != DCL_VAR || !sv_eq(own.items[k]->name, name)) continue;
            CHECK_STR(ty_str(cx, dcl_type(cx, own.items[k])),
                      one_printf(cx->arena, "%.*s", (int)(rule.len - cut - 1), rule.ptr + cut + 1));
            return;
        }
    }
    CHECK(!"a property of that name");
}

static void expect(OneCx *cx, const TqApi *api, uint32_t line, StrView word) {
    uint32_t cut = 0;
    while (cut < word.len && word.ptr[cut] != ':') ++cut;
    StrView what = sv_make(word.ptr, cut);
    StrView name = cut < word.len ? sv_make(word.ptr + cut + 1, word.len - cut - 1) : sv_empty();
    const bool throws = sv_eq_cstr(what, "throws"), child = sv_eq_cstr(what, "child");
    const bool fails = sv_eq_cstr(what, "fails");
    if (sv_eq_cstr(what, "gives") || sv_eq_cstr(what, "runs")) expect_body(cx, api, name, sv_eq_cstr(what, "gives"));
    else if (throws || sv_eq_cstr(what, "calm")) expect_closures(api, line, throws);
    else if (child || sv_eq_cstr(what, "calmchild")) expect_child(api, line, child);
    else if (sv_eq_cstr(what, "literals")) expect_literals(api, line);
    else if (sv_eq_cstr(what, "reads") || sv_eq_cstr(what, "writes")) expect_path(cx, api, line, sv_eq_cstr(what, "reads"));
    else if (sv_eq_cstr(what, "known")) expect_known(api, line);
    else if (fails || sv_eq_cstr(what, "safe")) expect_call(api, line, name, fails);
    else if (sv_eq_cstr(what, "is")) expect_property(cx, line, name);
    else expect_uses(api, line, what, name);
}

static void check_program(OneCx *cx, const TqApi *api, const char *text) {
    if (!CHECK(api != NULL)) return;
    uint32_t line = 1;
    for (const char *at = text; *at; ++at) {
        if (*at == '\n') ++line;
        if (strncmp(at, "//:", 3)) continue;
        for (at += 3; *at == ' ';) {
            const char *from = ++at;
            while (*at && *at != ' ' && *at != '\n') ++at;
            expect(cx, api, line, sv_make(from, (uint32_t)(at - from)));
        }
        --at;
    }
}

static void check_errors(void) {
    Program p;
    const char *const texts[] = {faulty};
    if (CHECK(open_program(&p, texts, 1)) && CHECK(p.api[0] != NULL)) {
        DclList top = {0};
        const OneCx *cx = p.cx;
        CHECK(cx->refusals.count == 1 && cx->refusals.items[0].loc.line == 2);       /* outside of every body */
        CHECK(dcl_top_level(p.cx, 0, &top));
        for (uint32_t i = 0; i < top.count; ++i) {
            if (top.items[i]->kind != DCL_FUNC) continue;
            SrcLoc first;
            bool bad = p.api[0]->gaps(p.api[0]->ctx, top.items[i], 0, &first) > 0;
            CHECK(bad == sv_eq_cstr(top.items[i]->name, "wrong"));
        }
    }
    one_test_cx_free(p.cx);
}

/* ---- Damaged and shuffled ---- */

static uint32_t next_random(uint32_t *state) {
    *state = *state * 1664525u + 1013904223u;
    return *state >> 8;
}

static void ask(const TqApi *api, const AstExpr *e, uint32_t question) {
    void *ctx = api->ctx;
    bool flag = false;
    TqHop hop;
    switch (question) {
        case 0: api->type(ctx, e); break;
        case 1: api->want(ctx, e); break;
        case 2: api->is_lvalue(ctx, e, &flag); break;
        case 3: api->forces(ctx, e, &flag); break;
        case 4: api->hop(ctx, e, &hop); break;
        case 5: api->ref(ctx, e); break;
        case 6: api->call(ctx, e); break;
        case 7: api->closure(ctx, e); break;
        case 8: api->literal(ctx, e); break;
        default: api->key_path(ctx, e); break;
    }
}

enum { QUESTIONS = 10 };

/* The order of the questions changes no answer: from the outside to the inside, the other way round, and at random. */
static void check_order(const char *text, bool backwards) {
    Program plain, mixed;
    const char *const texts[] = {text};
    bool ok = CHECK(open_program(&plain, texts, 1));
    ok &= CHECK(open_program(&mixed, texts, 1));
    if (ok && CHECK(plain.api[0] && mixed.api[0])) {
        const TqFile *a = plain.api[0]->ctx, *b = mixed.api[0]->ctx;
        CHECK(a->nodes.count == b->nodes.count);
        uint32_t state = 7;
        for (uint32_t i = b->nodes.count; backwards && i--;) ask(mixed.api[0], b->nodes.items[i]->expr, 7);
        for (uint32_t i = 0; !backwards && i < 4 * b->nodes.count; ++i) {
            const TqNode *n = b->nodes.items[next_random(&state) % b->nodes.count];
            ask(mixed.api[0], n->expr, next_random(&state) % QUESTIONS);
        }
        for (uint32_t i = 0; i < a->nodes.count && i < b->nodes.count; ++i) {
            const AstExpr *e = a->nodes.items[i]->expr;
            const Ty *s = plain.api[0]->type(plain.api[0]->ctx, e);
            const Ty *t = mixed.api[0]->type(mixed.api[0]->ctx, b->nodes.items[i]->expr);
            if (!CHECK_STR(t ? ty_str(mixed.cx, t) : "not known", s ? ty_str(plain.cx, s) : "not known"))
                fprintf(stderr, "    line %u, column %u: %s\n", e->loc.line, e->loc.col,
                        mixed.api[0]->why(mixed.api[0]->ctx));
        }
    }
    one_test_cx_free(plain.cx);
    one_test_cx_free(mixed.cx);
}

/* A piece of the text is left out, doubled or moved. Whatever still parses is asked about: nothing may crash. */
static void check_damaged(const char *whole, uint32_t rounds) {
    const size_t len = strlen(whole);
    char *text = malloc(2 * len + 1);
    uint32_t state = 99, parsed = 0;
    if (!text) exit(2);
    for (uint32_t round = 0; round < rounds; ++round) {
        size_t from = next_random(&state) % len, size = 1 + next_random(&state) % 12, to = next_random(&state) % len;
        if (from + size > len) size = len - from;
        const bool drop = round % 3 != 1, insert = round % 3 != 0;
        size_t n = 0;
        for (size_t i = 0; i <= len; ++i) {
            if (insert && i == to) { memcpy(text + n, whole + from, size); n += size; }
            if (i < len && !(drop && i >= from && i < from + size)) text[n++] = whole[i];
        }
        text[n] = '\0';
        Program p;
        const char *const texts[] = {text};
        if (open_program(&p, texts, 1) && p.api[0]) {
            const TqFile *f = p.api[0]->ctx;
            ++parsed;
            for (uint32_t i = 0; i < f->nodes.count; ++i)
                for (uint32_t q = 0; q < QUESTIONS; ++q) ask(p.api[0], f->nodes.items[i]->expr, q);
            for (uint32_t i = 0; i < f->bodies.count; ++i) {
                const Dcl *owner = tq_place_owner(p.api[0]->ctx, f->bodies.items[i]->place);
                if (owner) p.api[0]->gaps(p.api[0]->ctx, owner, 0, NULL);
                if (owner) p.api[0]->body_of(p.api[0]->ctx, owner);
            }
        }
        one_test_cx_free(p.cx);
    }
    CHECK(parsed > rounds / 10);
    free(text);
}

int main(int argc, char **argv) {
    char *text = read_file(argc > 1 ? argv[1] : "tests/one/prelude.swift", &prelude_len);
    if (!text) { fprintf(stderr, "no prelude: run from the root or name it\n"); return 2; }
    prelude = text;
    Program p;
    const char *const one[] = {places}, *const calls[] = {throwing};
    const char *const two[] = {main_file, other_file}, *const none[] = {""};
    if (CHECK(open_program(&p, one, 1))) check_program(p.cx, p.api[0], places);
    CHECK(p.cx->refusals.count == 0);
    one_test_cx_free(p.cx);
    if (CHECK(open_program(&p, calls, 1))) check_program(p.cx, p.api[0], throwing);
    one_test_cx_free(p.cx);
    if (CHECK(open_program(&p, two, 2))) {
        p.cx->file = 0;
        check_program(p.cx, p.api[0], main_file);
        p.cx->file = 1;
        check_program(p.cx, p.api[1], other_file);
    }
    one_test_cx_free(p.cx);
    CHECK(open_program(&p, none, 1) && p.api[0]);
    one_test_cx_free(p.cx);
    check_errors();
    for (int backwards = 0; backwards < 2; ++backwards) {
        check_order(places, backwards);
        check_order(throwing, backwards);
    }
    const uint32_t rounds = argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 10) : 40;
    check_damaged(places, rounds);
    check_damaged(throwing, rounds);
    free(text);
    return check_done("places");
}
