/* The shared parts of the desugaring passes: copies, walks, attribute arguments, and the facts from source files. */

#include "desugar_harness.h"
#include <fcntl.h>
#include <time.h>

static uint32_t g_checks, g_failed;

static bool check(bool ok, const char *what, const char *detail) {
    g_checks++;
    if (ok) return true;
    g_failed++;
    printf("FAIL %s: %s\n", what, detail ? detail : "");
    return false;
}

/* ---- Counting nodes ---- */

typedef struct Tally {
    uint32_t nodes, left, skipped_by_count;
    DsVec pointers;
    DsCtx *c;               /* if set, the nodes are collected */
} Tally;

static void saw(Tally *t, void *node) {
    t->nodes++;
    if (t->c) ds_push(t->c, &t->pointers, node);
}

static uint32_t count_type_nodes(AstType *type) {
    if (!type) return 0;
    AstDecl d = { .kind = DECL_TYPEALIAS };
    d.as.alias_decl.aliased_type = type;
    AstDecl *list[1] = { &d };
    SourceFile sf = { list, 1, false };
    return ast_count_nodes(&sf) - 2;
}

static uint32_t count_expr_nodes(AstExpr *e) {
    if (!e) return 0;
    AstDecl d = { .kind = DECL_POUND_EXPR };
    d.as.pound_decl.expr = e;
    AstDecl *list[1] = { &d };
    SourceFile sf = { list, 1, false };
    return ast_count_nodes(&sf) - 2;
}

static uint32_t count_clause_nodes(const AstGenericClause *g, const AstWhereClause *w) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < g->param_count; i++) n += count_type_nodes(g->params[i].constraint);
    for (uint32_t i = 0; i < w->req_count; i++) n += count_type_nodes(w->reqs[i].lhs) + count_type_nodes(w->reqs[i].rhs);
    return n;
}

static uint32_t count_accessor_types(const AstAccessor *a, uint32_t count) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; i++) n += count_type_nodes(a[i].throws_type);
    return n;
}

/* What ast_count_nodes leaves out. */
static uint32_t uncounted(const AstDecl *d) {
    uint32_t n = 0;
    switch (d->kind) {
        case DECL_FUNC: case DECL_INIT: case DECL_DEINIT: case DECL_SUBSCRIPT:
            n = count_clause_nodes(&d->as.func_decl.generics, &d->as.func_decl.where_clause);
            n += count_clause_nodes(&d->as.func_decl.ret_generics, &d->as.func_decl.ret_generics.where);
            n += count_clause_nodes(&(AstGenericClause){0}, &d->as.func_decl.generics.where);
            return n + count_accessor_types(d->as.func_decl.accessors, d->as.func_decl.accessor_count);
        case DECL_VAR: case DECL_LET:
            for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
                n += count_accessor_types(d->as.var_decl.bindings[i].accessors, d->as.var_decl.bindings[i].accessor_count);
            }
            return n;
        case DECL_TYPEALIAS: case DECL_ASSOCIATEDTYPE:
            for (uint32_t i = 0; i < d->as.alias_decl.inherit_count; i++) n += count_type_nodes(d->as.alias_decl.inherits[i]);
            return n + count_clause_nodes(&d->as.alias_decl.generics, &d->as.alias_decl.where_clause);
        case DECL_MACRO:
            for (uint32_t i = 0; i < d->as.macro_decl.param_count; i++) {
                n += count_type_nodes(d->as.macro_decl.params[i].type);
                n += count_expr_nodes(d->as.macro_decl.params[i].default_val);
            }
            return n + count_clause_nodes(&d->as.macro_decl.generics, &d->as.macro_decl.where_clause);
        default: return 0;
    }
}

static DsWalk tally_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)scope;
    saw((Tally *)ctx, *slot);
    ((Tally *)ctx)->skipped_by_count += uncounted(*slot);
    return DS_GO;
}
static DsWalk tally_stmt(void *ctx, AstStmt **slot, const DsScope *scope) { (void)scope; saw((Tally *)ctx, *slot); return DS_GO; }
static DsWalk tally_expr(void *ctx, AstExpr **slot, const DsScope *scope) { (void)scope; saw((Tally *)ctx, *slot); return DS_GO; }
static DsWalk tally_type(void *ctx, AstType **slot, const DsScope *scope) { (void)scope; saw((Tally *)ctx, *slot); return DS_GO; }
static DsWalk tally_pattern(void *ctx, AstPattern **slot, const DsScope *scope) { (void)scope; saw((Tally *)ctx, *slot); return DS_GO; }
static void left_decl(void *ctx, AstDecl **slot, const DsScope *scope) { (void)slot; (void)scope; ((Tally *)ctx)->left++; }
static void left_stmt(void *ctx, AstStmt **slot, const DsScope *scope) { (void)slot; (void)scope; ((Tally *)ctx)->left++; }
static void left_expr(void *ctx, AstExpr **slot, const DsScope *scope) { (void)slot; (void)scope; ((Tally *)ctx)->left++; }

static Tally tally(SourceFile *sf, DsCtx *collect) {
    Tally t = { .c = collect };
    DsVisitor v = { .ctx = &t, .decl = tally_decl, .stmt = tally_stmt, .expr = tally_expr, .type = tally_type,
                    .pattern = tally_pattern, .leave_decl = left_decl, .leave_stmt = left_stmt, .leave_expr = left_expr };
    ds_walk_file(&v, sf);
    return t;
}

static int by_address(const void *a, const void *b) {
    uintptr_t x = (uintptr_t)*(void *const *)a, y = (uintptr_t)*(void *const *)b;
    return x < y ? -1 : x > y;
}

static SourceFile *clone_file(DsCtx *c, const SourceFile *sf) {
    SourceFile *n = ARENA_ALLOC(c->arena, SourceFile);
    *n = *sf;
    n->decls = ARENA_ALLOC_N(c->arena, AstDecl *, sf->decl_count + 1);
    for (uint32_t i = 0; i < sf->decl_count; i++) n->decls[i] = ds_clone_decl(c, sf->decls[i]);
    return n;
}

/* The walk sees every node once, and a copy has as many nodes, none of them shared. */
static uint32_t g_printed;

static void check_tree(const char *name, const char *src, bool print, uint32_t *total) {
    Arena arena;
    arena_init(&arena, 1 << 20);
    ParseResult pr;
    SourceFile *sf = parse_source_file(&arena, src, (uint32_t)strlen(src), &pr);
    DsCtx c;
    ds_init(&c, &arena, NULL);
    Tally before = tally(sf, &c);
    SourceFile *copy = clone_file(&c, sf);
    Tally after = tally(copy, &c);
    char detail[160];
    uint32_t counted = ast_count_nodes(sf);
    snprintf(detail, sizeof(detail), "walked %u, counted %u + %u", before.nodes, counted - 1, before.skipped_by_count);
    check(before.nodes == counted - 1 + before.skipped_by_count, name, detail);
    check(after.nodes == before.nodes && ast_count_nodes(copy) == counted, name, "the copy has another number of nodes");
    qsort(before.pointers.items, before.pointers.count, sizeof(void *), by_address);
    bool twice = false, shared = false;
    for (uint32_t i = 1; i < before.pointers.count; i++) twice |= before.pointers.items[i] == before.pointers.items[i - 1];
    for (uint32_t i = 0; i < after.pointers.count; i++) {
        shared |= bsearch(&after.pointers.items[i], before.pointers.items, before.pointers.count, sizeof(void *),
                          by_address) != NULL;
    }
    check(!twice, name, "a node was walked twice");
    check(!shared, name, "the copy shares a node");
    if (print) {
        const char *why = NULL, *a = ds_print_file(&arena, sf, NULL, &why), *b = ds_print_file(&arena, copy, NULL, &why);
        check(a && b ? strcmp(a, b) == 0 : a == b, name, a && b ? "the copy prints otherwise" : why);
        g_printed += a && b;
    }
    *total += before.nodes;
    arena_free(&arena);
}

/* ---- Everything the grammar has, in one place ---- */

static const char k_grammar[] =
    "import struct Swift.Int\n"
    "precedencegroup Pow { higherThan: MultiplicationPrecedence\n associativity: right }\n"
    "infix operator **: Pow\n"
    "@freestanding(expression) macro m<T: P>(_ x: T, y: Int = 1 + 2) -> (T, String) = #externalMacro(module: \"M\", type: \"T\") where T: Q\n"
    "protocol P<A>: AnyObject where A: Q { associatedtype A: Q = Int where A: R; var x: Int { get async throws(E) }\n"
    " subscript<T: Q>(i: T) -> Int where T: R { get set }; init?(x: Int); func f<each T: Q>(_ x: repeat each T) async throws(E) }\n"
    "indirect enum N<T: Q>: Int, R where T == Int { case a(x: Int = 3, @S () -> Void), b; case c = 4 }\n"
    "typealias L<T: Q> = [T: [Int]?] where T: R\n"
    "struct S: ~Copyable { @W(1, 2) var a = 1, b: Int = 2; lazy var c: Int! = { 3 }()\n"
    " var d: Int { get throws(E) { 1 } }\n var d2: Int { nonmutating get { 1 } set(q) { a = q } }\n var e: Int = 1 { willSet { a = 1 } didSet(o) { b = o } }\n"
    " subscript(i i: Int, j: Int = 2) -> Int { get { i } set { a = i } }\n subscript(k: Int) -> Int { k }\n"
    " init<T: P>(_ t: T) where T: Q { self.a = 1 }\n deinit { print(1) }\n }\n"
    "extension A.B<Int>: @unchecked Sendable where C == D.E { static func f(_ x: inout [Int]...) rethrows -> some P & Q { x } }\n"
    "#if os(iOS) && DEBUG\nimport X\nvar g = 1\n#elseif canImport(Y)\nfunc g() {}\n#else\nlet g = 3\n#endif\n"
    "func big(x: isolated (any P)?, y: borrowing S) async -> ((Int, _ a: String) async throws(E) -> P.Type) {\n"
    " #if A\n f(1)\n #else\n f(2)\n #endif\n"
    " let v = base\n  #if A\n  .a(1)\n  #if B\n  .b { 2 }\n  #endif\n  #else\n  .c\n  #endif\n"
    " outer: for case let (a?, .b(c: d)) in s where a > d { if a == 1 { continue outer } else if let b, var c: Int = d, case .x(1) = b, #available(iOS 17, *) { break outer } else { fatalError() } }\n"
    " for try await (x, y): (Int, Int) in s { _ = x }\n while let z = n(), z > 1 { z() }\n repeat { q() } while 1 < 2\n"
    " do throws(E) { try f() } catch let e as E where e.x == 1, is F { g(e) } catch { throw error }\n"
    " guard case .some(let q) = v else { return h }\n defer { k() }\n"
    " switch (v, 1) {\n case (is Int, 1...2) where v > 1, (let a as Int, _): fallthrough\n #if A\n case .z: f()\n #endif\n #warning(\"w\")\n @unknown default: f() }\n"
    " async let u = f(1), w: Int = 2\n struct Local { var x = [1: 2, 2: 3] as [Int: Int] }\n"
    " let k = { @MainActor [weak self, y = f(1)] (a: Int, _ b: inout Int...) async throws(E) -> Int in a + 1 }\n"
    " let p = \\S.a?.b[1, x: 2]!.c<Int>.d, q = \\.self\n f(1, a: { $0 }) { 1 } b: { 2 }\n"
    " let s = \"a\\(1)b\\(x, fmt: { 2 })c\"\n let t = try? await x ?? -y ** 2 ** 3 * z\n"
    " let i = if x { 1 } else { 2 }, j = switch x { case 1: 2; default: 3 }\n"
    " let r = a ? b as! Int : c is P\n x[1, y: 2] = consume z\n _ = (copy x, #m(1) { 2 }, Array<Int>(), [Int: (P) -> Void](), any P.Type, /a+/, nil, true, 1.5, .init(1))\n"
    " f(&x, y...)\n _ = (repeat each x)\n let ia: [3 of Int] = [1, 2, 3]\n return super.f(self)! }\n";

static void test_trees(void) {
    uint32_t total = 0;
    Arena arena;
    arena_init(&arena, 4096);
    ParseResult pr;
    (void)parse_source_file(&arena, k_grammar, sizeof(k_grammar) - 1, &pr);
    char where[400];
    const char *line = k_grammar;
    for (uint32_t i = 1; i < pr.first_error.loc.line; i++) line = ds_line_after(line);
    snprintf(where, sizeof(where), "%s at column %u of: %.200s", pr.first_error.msg ? pr.first_error.msg : "", pr.first_error.loc.col, line);
    check(pr.ok, "the grammar sample parses", where);
    arena_free(&arena);
    check_tree("grammar", k_grammar, true, &total);
    check_tree("named opaque result", "func f() -> <T: P, U: Q where T.A == Int, U.B: R> (T, U) { (1, { 2 }) }\n", true, &total);
    check_tree("pattern with as", "func f() { switch x { case (.a(let y)) as E: g(y); default: h() } }\n", true, &total);

    /* Long chains must not need a deep stack here. The printer does need one, so they are not printed. */
    size_t cap = 400000, len = 0;
    char *chain = (char *)malloc(cap);
    if (!chain) abort();
    len += (size_t)snprintf(chain, cap, "let x = a");
    while (len < cap - 20) len += (size_t)snprintf(chain + len, cap - len, len % 2 ? " + b" : ".c(1)");
    check_tree("long chain", chain, false, &total);
    free(chain);
    printf("trees: %u nodes\n", total);
}

/* The interfaces of the SDK are a large sample of declarations. */
static void test_interfaces(void) {
    FILE *f = popen("d=$(xcrun --show-sdk-path); find $d/usr/lib/swift $d/System/Library/Frameworks/SwiftUI*.framework "
                    "$d/System/Library/Frameworks/Combine.framework $d/System/Library/Frameworks/Foundation.framework "
                    "-name 'arm64e-apple-macos.swiftinterface' 2>/dev/null | sort", "r");
    char path[1024];
    uint32_t files = 0, total = 0;
    while (f && fgets(path, sizeof(path), f)) {
        path[strcspn(path, "\n")] = '\0';
        DsText t = ds_read_all(path);
        check_tree(path, t.ptr, true, &total);
        free(t.ptr);
        files++;
    }
    if (f) pclose(f);
    check(files > 5, "interfaces", "no SDK interfaces found");
    printf("interfaces: %u files, %u nodes; %u texts of copies compared\n", files, total, g_printed);
}

/* ---- Replacing, skipping, stopping ---- */

typedef struct Log {
    char text[4096];
    size_t len;
    DsCtx *c;
} Log;

static void note(Log *l, const char *format, ...) {
    va_list ap;
    va_start(ap, format);
    int n = vsnprintf(l->text + l->len, sizeof(l->text) - l->len, format, ap);
    va_end(ap);
    if (n > 0 && l->len + (size_t)n < sizeof(l->text)) l->len += (size_t)n;
}

static DsWalk double_ints(void *ctx, AstExpr **slot, const DsScope *scope) {
    Log *l = (Log *)ctx;
    if ((*slot)->kind == EXPR_IDENT && sv_eq_cstr((*slot)->as.ident.name, "stop")) return DS_STOP;
    if ((*slot)->kind == EXPR_ARRAY) return DS_SKIP;
    if ((*slot)->kind != EXPR_INT) return DS_GO;
    uint32_t depth = 0;
    for (const DsScope *s = scope; s; s = s->parent) depth++;
    note(l, "%.*s@%u%s%s ", (int)(*slot)->as.lit.len, (*slot)->as.lit.ptr, depth, scope && scope->closure ? "c" : "",
         scope && scope->accessor ? "a" : "");
    *slot = ds_int(l->c, strtoull((*slot)->as.lit.ptr, NULL, 10) * 2, (*slot)->loc);
    return DS_GO;
}

static void leave_calls(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    if ((*slot)->kind == EXPR_CALL) note((Log *)ctx, "call ");
}

static void test_walk(void) {
    static const char k_src[] = "struct S { var x: Int { get { 1 } } ; func f(a: Int = 2) { g(3, [4], { [q = 5] in 6 }).h(7) } }\n"
                                "switch x { case 8 where y == 9: k(10)\n#warning(\"w\")\ndefault: stop; k(11) }\n";
    Arena arena;
    arena_init(&arena, 4096);
    ParseResult pr;
    SourceFile *sf = parse_source_file(&arena, k_src, sizeof(k_src) - 1, &pr);
    DsCtx c;
    ds_init(&c, &arena, NULL);
    Log l = { .c = &c };
    DsVisitor v = { .ctx = &l, .expr = double_ints, .leave_expr = leave_calls };
    bool done = ds_walk_file(&v, sf);
    check(!done, "walk", "was not stopped");
    check(strcmp(l.text, "1@2a 2@2 3@2 5@2 6@3c call 7@2 call 8@0 9@0 10@0 call ") == 0, "walk order", l.text);
    const char *why = NULL, *text = ds_print_file(&arena, sf, NULL, &why);
    check(text && strstr(text, "14") && strstr(text, "[4]") && strstr(text, "20") && strstr(text, "11"), "replaced", text);
    arena_free(&arena);
}

/* ---- Attributes ---- */

static void test_attributes(void) {
    static const char k_src[] =
        "@Outer.W<Int, [String: Int]>(wrappedValue: 1 + 2, min: 3,\n   max: { $0 * #line }) var a: Int\n"
        "@W var b = 1\n@W() var c = 1\n@available(iOS 13, *) var d = 1\n@M::W(x: 1) var e = 1\n@W(1 *** 2 +++ 3) var f = 1\n"
        "@objc(a:b:) func g() {}\n@escaping var h = 1\n@`default`(a: 1,) var i = 1\n";
    Arena arena;
    arena_init(&arena, 4096);
    ParseResult pr;
    SourceFile *sf = parse_source_file(&arena, k_src, sizeof(k_src) - 1, &pr);
    DsCtx c;
    ds_init(&c, &arena, NULL);
    Log l = { .c = &c };
    for (uint32_t i = 0; i < sf->decl_count; i++) {
        const AstAttr *a = &sf->decls[i]->attrs.items[0];
        AstType *t = ds_attr_type(&c, a);
        AstCallArg *args = NULL;
        uint32_t count = 0;
        bool ok = ds_parse_attr_args(&c, a, &args, &count);
        note(&l, "%u:%s%s/%d/%u", i, t ? "" : "no ", t ? "type" : "type", ok, count);
        for (uint32_t j = 0; j < count; j++) {
            const SrcLoc *at = &args[j].value->loc;
            note(&l, " %.*s=%u:%u", (int)args[j].label.len, args[j].label.ptr, at->line, at->col);
            check(at->offset < sizeof(k_src) && at->line > 0, "place of an argument", "outside the file");
        }
        note(&l, "\n");
    }
    check(strstr(l.text, "0:type/1/3 wrappedValue=1:46 min=1:56 max=2:9\n") != NULL, "arguments", l.text);
    check(strstr(l.text, "1:type/1/0\n2:type/1/0\n3:type/0/0\n4:type/1/1 x=6:10\n5:type/0/0\n6:type/0/0\n") != NULL, "arguments", l.text);
    check(strstr(l.text, "8:type/1/1 a=10:15\n") != NULL, "arguments", l.text);
    AstCallArg *args = NULL;
    uint32_t count = 0;
    if (ds_parse_attr_args(&c, &sf->decls[0]->attrs.items[0], &args, &count) && count == 3) {
        /* The place of `+` is that of the sum, and `#line` still is on the second line. */
        check(k_src[args[0].value->loc.offset] == '+', "offset", "is not that of the operator");
        const AstExpr *body = args[2].value->as.closure.body[0]->as.expr;
        check(body->kind == EXPR_BINARY && body->as.op_expr.rhs->loc.line == 2, "#line", "is on another line");
    }
    AstAttr made = { .name = sv_from_cstr("@W"), .raw_args = sv_from_cstr("(x: 1)"), .has_args = true };
    check(ds_parse_attr_args(&c, &made, &args, &count) && count == 1, "made up attribute", "does not parse");
    arena_free(&arena);
}

/* ---- Small things ---- */

static void test_builders(void) {
    Arena arena;
    arena_init(&arena, 4096);
    DsCtx c;
    ds_init(&c, &arena, NULL);
    check(c.facts && !c.facts->builder && c.swift_major == 6, "context", "wrong defaults");
    StrView a = ds_fresh(&c, "x"), b = ds_fresh(&c, "x");
    check(sv_eq_cstr(a, "$__x0") && sv_eq_cstr(b, "$__x1"), "fresh names", a.ptr);
    char why[] = "a reason";
    for (uint32_t i = 0; i < 100; i++) check(!ds_refuse(&c, "p", (SrcLoc){ .line = i }, why), "refuse", "returned true");
    why[0] = 'X';
    check(c.refusal_count == 100 && c.refusals[99].loc.line == 99 && strcmp(c.refusals[0].why, "a reason") == 0, "refusals", c.refusals[0].why);
    ParseResult pr;
    static const char k_type[] = "typealias A = M.B<Int>.C<[D]>\n";
    SourceFile *sf = parse_source_file(&arena, k_type, sizeof(k_type) - 1, &pr);
    AstExpr *type = ds_type_expr(&c, sf->decls[0]->as.alias_decl.aliased_type, (SrcLoc){0});
    static const char *const k_labels[] = { NULL, "b" };
    AstExpr *args[] = { ds_int(&c, UINT64_MAX, (SrcLoc){0}), ds_nil(&c, (SrcLoc){0}) };
    AstExpr *call = ds_call(&c, ds_member(&c, type, "f", (SrcLoc){0}), k_labels, args, 2, (SrcLoc){0});
    const char *problem = NULL, *text = ds_print_expr(&arena, call, NULL, &problem);
    check(text && strcmp(text, "M.B<Int>.C<[D]>.f(18446744073709551615, b: nil)") == 0, "built call", text ? text : problem);
    arena_free(&arena);
}

/* ---- Facts, as text ---- */

typedef struct Dump {
    Log log;
    const DsFacts *f;
    Arena *arena;
} Dump;

static const char *type_text(Dump *d, AstType *t) {
    if (!t) return "?";
    AstDecl alias = { .kind = DECL_TYPEALIAS };
    alias.as.alias_decl.name.name = sv_from_cstr("A");
    alias.as.alias_decl.aliased_type = t;
    const char *why = NULL;
    char *s = ds_print_decl(d->arena, &alias, NULL, &why);
    if (!s) return why;
    s[strcspn(s, "\n")] = '\0';
    char *eq = strstr(s, "= ");
    return eq ? eq + 2 : s;
}

static void dump_builder(Dump *d, const DsBuilder *b) {
    static const char *const k_names[] = { "block", "partial", "expr", "optional", "either", "array", "final", "limited" };
    note(&d->log, "%s:", type_text(d, b->type));
    for (uint32_t i = 0; i < 8; i++) {
        if (b->has & (1u << i)) note(&d->log, " %s", k_names[i]);
    }
    if (b->has & DS_RB_BLOCK) {
        if (b->block_arity_max == UINT32_MAX) note(&d->log, " any");
        else note(&d->log, " %u", b->block_arity_max);
    }
    if (b->block_arity_zero) note(&d->log, " zero");
    if (strcmp(b->optional_name, "buildIf") == 0) note(&d->log, " buildIf");
}

static void dump_wrapper(Dump *d, const DsWrapper *w) {
    note(&d->log, "%s/%u:%s", type_text(d, w->type), w->generic_param_count, w->is_class ? " class" : "");
    note(&d->log, " %s%s%s%s", type_text(d, w->wrapped_type), w->has_setter ? " set" : "", w->getter_mutating ? " mutget" : "",
         w->setter_nonmutating ? " nonmut" : "");
    note(&d->log, "%s%s%s%s", w->has_init_wrapped ? " init(w)" : "", w->init_wrapped_autoclosure ? " auto" : "",
         w->has_init_empty ? " init()" : "", w->has_init_projected ? " init(p)" : "");
    if (w->has_projected) note(&d->log, " $%s%s%s", type_text(d, w->projected_type), w->projected_has_setter ? " set" : "",
                               w->projected_setter_nonmutating ? " nonmut" : "");
    if (w->has_enclosing_self) note(&d->log, " self");
}

static void dump_attrs(Dump *d, const AstAttrList *attrs) {
    for (uint32_t i = 0; i < attrs->count; i++) {
        const AstAttr *a = &attrs->items[i];
        if (sv_eq_cstr(a->name, "@resultBuilder") || sv_eq_cstr(a->name, "@propertyWrapper")) continue;
        note(&d->log, "%.*s = ", (int)a->name.len, a->name.ptr);
        const DsBuilder *b = d->f->builder(d->f->ctx, a);
        const DsWrapper *w = d->f->wrapper(d->f->ctx, a);
        bool plain = d->f->plain_attr(d->f->ctx, a);
        if ((b != NULL) + (w != NULL) + plain > 1) note(&d->log, "SEVERAL ");
        if (b) dump_builder(d, b);
        if (w) dump_wrapper(d, w);
        note(&d->log, "%s\n", plain ? "plain" : b || w ? "" : "unknown");
    }
}

static DsWalk first_int(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    if ((*slot)->kind != EXPR_INT) return DS_GO;
    *(StrView *)ctx = (*slot)->as.lit;
    return DS_STOP;
}

static DsWalk dump_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    Dump *d = (Dump *)ctx;
    if ((*slot)->kind != EXPR_CLOSURE) return DS_GO;
    StrView name = sv_from_cstr("?");
    DsVisitor v = { .ctx = &name, .expr = first_int };
    ds_walk_expr(&v, slot, NULL);
    bool known = false, copy_known = false;
    const DsBuilder *b = d->f->closure_builder(d->f->ctx, *slot, &known);
    const DsBuilder *again = d->f->closure_builder(d->f->ctx, ds_clone_expr(d->log.c, *slot), &copy_known);
    if (copy_known != known || !again != !b) note(&d->log, "COPY DIFFERS ");
    note(&d->log, "{%.*s} = %s\n", (int)name.len, name.ptr, !known ? "unknown" : b ? type_text(d, b->type) : "none");
    return DS_GO;
}

static void dump_members(Dump *d, const AstDecl *type) {
    for (uint32_t i = 0; i < type->as.type_decl.member_count; i++) {
        const AstDecl *m = type->as.type_decl.members[i];
        StrView name = m->kind == DECL_FUNC ? m->as.func_decl.name.name : sv_empty();
        if (m->kind == DECL_VAR && m->as.var_decl.bindings[0].pattern->kind == PAT_IDENT) {
            name = m->as.var_decl.bindings[0].pattern->as.ident.name;
        }
        if (m->kind == DECL_SUBSCRIPT) name = sv_from_cstr("subscript");
        if (name.len == 0) continue;
        bool known = false;
        const DsBuilder *b = d->f->member_builder(d->f->ctx, type, m, &known);
        if (b || !known) note(&d->log, "member %.*s = %s\n", (int)name.len, name.ptr, known ? type_text(d, b->type) : "unknown");
    }
}

static DsWalk dump_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)scope;
    Dump *d = (Dump *)ctx;
    AstDecl *decl = *slot;
    dump_attrs(d, &decl->attrs);
    if (decl->kind >= DECL_STRUCT && decl->kind <= DECL_EXTENSION && decl->kind != DECL_PROTOCOL) dump_members(d, decl);
    if (decl->kind >= DECL_STRUCT && decl->kind < DECL_EXTENSION) {
        bool known = false, codable = d->f->is_codable(d->f->ctx, decl, &known);
        StrView name = decl->as.type_decl.name.name;
        note(&d->log, "coding %.*s: %s\n", (int)name.len, name.ptr, !known ? "unknown" : codable ? "yes" : "no");
        for (uint32_t i = 0; i < decl->as.type_decl.inherit_count; i++) {
            AstDeclKind k = d->f->type_kind(d->f->ctx, decl, decl->as.type_decl.inherits[i]);
            note(&d->log, "%.*s from %s: %s\n", (int)name.len, name.ptr, type_text(d, decl->as.type_decl.inherits[i]),
                 k == DECL_CLASS ? "class" : k == DECL_PROTOCOL ? "protocol" : "other");
        }
    }
    if (decl->kind >= DECL_FUNC && decl->kind <= DECL_SUBSCRIPT) {
        for (uint32_t i = 0; i < decl->as.func_decl.param_count; i++) dump_attrs(d, &decl->as.func_decl.params[i].attrs);
    }
    if (decl->kind != DECL_VAR && decl->kind != DECL_LET) return DS_GO;
    const AstPatternBinding *b = &decl->as.var_decl.bindings[0];
    if (!b->type && b->init && b->pattern->kind == PAT_IDENT) {
        note(&d->log, "%.*s: %s\n", (int)b->pattern->as.ident.name.len, b->pattern->as.ident.name.ptr,
             type_text(d, d->f->expr_type(d->f->ctx, b->init)));
    }
    return DS_GO;
}

typedef struct FactCase {
    const char *name;
    const char *src;            /* parts after a line `//---` are further files */
    const char *lines[16];      /* must all be there, as whole lines */
} FactCase;

#define BUILDER_B "@resultBuilder struct B { static func buildBlock(_ x: Int...) -> Int { x.count } }\n"

static const FactCase k_facts[] = {
    { "builder parts", "@resultBuilder enum R { static func buildBlock(_ a: Int, _ b: Int) -> Int { 1 }\n static func buildBlock() -> Int { 0 }\n"
      " static func buildIf(_ a: Int?) -> Int { 0 }\n static func buildEither(first: Int) -> Int { 0 }\n static func buildExpression(_ x: Int) -> Int { x }\n"
      " static func buildPartialBlock(first: Int) -> Int { 0 }\n func buildArray(_ x: [Int]) -> Int { 0 } }\n@R func f() -> Int { 1 }\n",
      { "@R = R: block expr optional 2 zero buildIf" } },
    { "builder in an extension", "@resultBuilder struct R {}\nextension R { static func buildEither(first x: Int) -> Int { x }; static func buildEither(second x: Int) -> Int { x } }\n"
      "extension R { static func buildPartialBlock(first: Int) -> Int { 0 }; static func buildPartialBlock(accumulated: Int, next: Int) -> Int { 0 }; static func buildOptional(_ x: Int?) -> Int { 1 } }\n"
      "@R var x: Int { 1 }\n", { "@R = R: partial optional either" } },
    { "builder inherits", "class Base { static func buildBlock<each T>(_ x: repeat each T) -> Int { 1 } }\nprotocol Q {}\nextension Q { static func buildArray(_ x: [Int]) -> Int { 0 } }\n"
      "@resultBuilder final class R: Base, Q {}\n@R var x: Int { 1 }\n", { "@R = R: block array any zero" } },
    { "builder from an unknown base", "@resultBuilder struct R: Elsewhere { static func buildBlock(_ x: Int) -> Int { x } }\n@R var x: Int { 1 }\n", { "@R = unknown" } },
    { "builder with conditions", "@resultBuilder struct R { static func buildBlock(_ x: Int) -> Int { x }\n#if A\nstatic func buildArray(_ x: [Int]) -> Int { 0 }\n#endif\n }\n@R var x: Int { 1 }\n", { "@R = unknown" } },
    { "generic builder", "@resultBuilder struct R<T> { static func buildBlock(_ x: T...) -> [T] { x } }\n@R<Int> var x: [Int] { 1 }\n", { "@R<Int> = R<Int>: block any zero" } },
    { "nested and aliased", "enum O { @resultBuilder struct R { static func buildBlock(_ x: Int) -> Int { x } }\n @R static var y: Int { 1 } }\ntypealias Q = O.R\ntypealias Q2 = Q\n@O.R var x: Int { 1 }\n@Q2 var z: Int { 1 }\n@R var w: Int { 1 }\n",
      { "@O.R = O.R: block 1", "@Q2 = Q2: block 1", "@R = R: block 1", "@R = unknown" } },
    { "wrapper with setter", "@propertyWrapper struct W { var wrappedValue: Int { didSet {} } }\n@W var x = 1\n", { "@W = W/0: Int set init(w)", "x: Int" } },
    { "generic wrapper", "@propertyWrapper struct W<V> { private var v: V; var wrappedValue: V { get { v } nonmutating set { } }\n var projectedValue: W<V> { self }\n init(wrappedValue: V, _ n: Int = 0) { v = wrappedValue }\n init(projectedValue: W<V>) { v = projectedValue.v } }\n@W var x: Int = 1\n@W<String> var y = \"\"\n",
      { "@W = W/1: V set nonmut init(w) init(p) $W<V>", "@W<String> = W<String>/1: V set nonmut init(w) init(p) $W<V>" } },
    { "alias fixes arguments", "@propertyWrapper struct W<V> { var wrappedValue: V }\ntypealias I = W<Int>\ntypealias U = W\ntypealias G<T> = W<T>\n@I var x = 1\n@U var y = 1\n@G var z = 1\n", { "@I = I/0: Int set init(w)", "@U = U/1: V set init(w)", "@G = unknown" } },
    { "outer arguments", "struct O<T> { @propertyWrapper struct W { var wrappedValue: [T]; let k = 1 } }\n@O<Int>.W var x = [1]\n", { "@O<Int>.W = O<Int>.W/0: [Int] set init(w)" } },
    { "class wrapper", "@propertyWrapper final class W { let wrappedValue: Int = 1; private(set) var projectedValue: Int = 2 }\n@W var x: Int\n", { "@W = W/0: class Int init() $Int" } },
    { "wrapper from extensions", "@propertyWrapper struct W { var n = 0 }\nextension W { var wrappedValue: Int { mutating get { 1 } set {} }\n var projectedValue: String { \"\" } }\nextension W { init(wrappedValue: @autoclosure () -> Int) {} }\n@W var x = 1\n", { "@W = W/0: Int set mutget init(w) auto init() $String" } },
    { "mixed initializers", "@propertyWrapper struct W { var wrappedValue: Int; init(wrappedValue: Int) { self.wrappedValue = wrappedValue }\n init(wrappedValue: @autoclosure () -> Int, x: Int) { self.wrappedValue = x } }\n@W var x = 1\n", { "@W = unknown" } },
    { "enclosing instance", "@propertyWrapper struct W { @available(*, unavailable) var wrappedValue: Int { get { 1 } set {} }\n static subscript<T>(_enclosingInstance o: T, wrapped w: KeyPath<T, Int>, storage s: KeyPath<T, Self>) -> Int { 1 } }\nclass C { @W var x: Int }\n", { "@W = W/0: Int set init() self" } },
    { "private setter", "@propertyWrapper struct W { private(set) var wrappedValue = 1; struct In { @W var a: Int } }\n@W var x: Int\n", { "@W = W/0: Int init(w) init()", "@W = W/0: Int set init(w) init()" } },
    { "shadowed names", "@propertyWrapper struct W { var wrappedValue: Int }\nstruct S { @propertyWrapper struct W { var wrappedValue: String }\n @W var a: String\n func f<W>(@W x: Int) {} }\nfunc g() { @propertyWrapper struct W { var wrappedValue: Bool }\n @W var b = true }\n@W var c: Int\n",
      { "@W = W/0: String set init(w)", "@W = unknown", "@W = W/0: Bool set init(w)", "@W = W/0: Int set init(w)" } },
    { "plain attributes", "@globalActor actor G { static let shared = G() }\n@G func a() {}\n@MainActor func b() {}\n@Swift.MainActor @inlinable func c() {}\ntypealias U = MainActor\n@U func d() {}\n@Other func e() {}\n@State var f = 1\nstruct T {}\n@T var h = 1\n",
      { "@G = plain", "@MainActor = plain", "@Swift.MainActor = plain", "@inlinable = plain", "@U = plain", "@Other = unknown", "@State = unknown", "@T = unknown" } },
    { "macros are not plain", "@attached(peer) macro Peer() = #externalMacro(module: \"M\", type: \"T\")\n@Peer var x: Int = 1\n", { "@Peer = unknown", "@attached = plain" } },
    { "two files", "@propertyWrapper private struct W { var wrappedValue: Int }\n@W var x = 1\n//---\n@W var y = 1\n@V var z = 1\n//---\n@propertyWrapper struct V { fileprivate(set) var wrappedValue: Int }\n@V var q = 1\n",
      { "@W = W/0: Int set init(w)", "@W = unknown", "@V = V/0: Int init(w)", "@V = V/0: Int set init(w)" } },
    { "closures of functions", BUILDER_B "func f(_ n: Int = 0, @B _ c: () -> Int) {}\nfunc g(_ c: () -> Int, @B then d: () -> Int) {}\nfunc h(c: () -> Int = { 90 }, @B d: () -> Int = { 91 }) {}\n"
      "f { 1 }\nf(2) { 3 }\nf(4, { 5 })\ng { 6 } then: { 7 }\ng({ 8 }, then: { 9 })\nh { 10 }\nh(d: { 11 })\nlet k = { 12 }\n[1].map { 13 }\nf(({ 14 }))\n",
      { "{1} = B", "{3} = B", "{5} = B", "{6} = none", "{7} = B", "{8} = none", "{9} = B", "{10} = unknown", "{11} = B", "{12} = none", "{13} = none", "{14} = unknown" } },
    { "closures of types", BUILDER_B "struct V { @B let c: () -> Int; var n = 1 }\nstruct U { let c: Int; init(@B c: () -> Int) { self.c = c() }\n init(raw c: () -> Int) { self.c = 0 } }\nclass K { init(@B _ c: () -> Int) {} }\nclass L: K {}\n"
      "V { 1 }\nV(c: { 2 }, n: 3)\nU { 4 }\nU(raw: { 5 })\nU.init(c: { 6 })\nL { 7 }\nlet u: U = .init { 8 }\n", { "{1} = B", "{2} = B", "{4} = unknown", "{5} = none", "{6} = B", "{7} = none", "{8} = unknown" } },
    { "closures of methods", BUILDER_B "struct S { func m(@B _ c: () -> Int) {}\n static func s(@B _ c: () -> Int) -> S { S() }\n func t() { m { 1 }; self.m { 2 }; Self.s { 3 }.m { 4 } }\n func callAsFunction(@B _ c: () -> Int) {}\n subscript(@B c: () -> Int) -> Int { 1 } }\n"
      "let s = S(), t: S = S()\ns.m { 5 }\nt.m { 6 }\ns { 7 }\n_ = s[{ 8 }]\nunknown.m { 9 }\nunknown.map { 10 }\nunknown { 11 }\n",
      { "{1} = B", "{2} = B", "{3} = B", "{4} = B", "{5} = B", "{6} = B", "{7} = B", "{8} = B", "{9} = unknown", "{10} = unknown", "{11} = unknown" } },
    { "overloads", BUILDER_B "func f(@B _ c: () -> Int) {}\nfunc f(_ c: () -> String) {}\nfunc g(@B a: () -> Int) {}\nfunc g(b: () -> Int) {}\nf { 1 }\ng(a: { 2 })\ng(b: { 3 })\nfunc h(g: (() -> Int) -> Int) { g { 4 } }\n", { "{1} = unknown", "{2} = B", "{3} = none", "{4} = none" } },
    { "builders of other modules", "import Elsewhere\nfunc f(@Other _ c: () -> Int) {}\nfunc g(_ c: () -> Int) {}\nf { 1 }\ng { 2 }\nmap { 3 }\n", { "{1} = unknown", "{2} = none", "{3} = unknown" } },
    { "spelled at the use", "enum O { @resultBuilder struct R { static func buildBlock(_ x: Int) -> Int { x } }\n static func f(@R _ c: () -> Int) {} }\nO.f { 1 }\nstruct G<T> { @resultBuilder struct R { static func buildBlock(_ x: Int) -> Int { x } }\n static func f(@R _ c: () -> Int) {} }\nG<Int>.f { 2 }\n", { "{1} = O.R", "{2} = unknown" } },
    { "members by requirement", BUILDER_B "protocol P { associatedtype A; @B var a: A { get }\n @B func m(x: Int) -> Int\n @B var n: Int { get } }\nprotocol Q: P {}\nstruct S: Q { var a: Int { 1 }\n func m(x: Int) -> Int { 1 }\n func m(y: Int) -> Int { 1 }\n var n: Int { 1 } }\nstruct T: P { var a: Int { 1 }\n var n: String { \"\" } }\nextension T { func m(x: Int) -> Int { 1 } }\nstruct U: Elsewhere { var z: Int { 1 } }\n",
      { "member a = B", "member m = B", "member n = B", "member n = unknown", "member z = unknown" } },
    { "types of values", "struct S { init() {} }\nstruct F { init?() {} }\nstruct G<T> { }\nfunc f() -> [S] { [] }\nfunc g<T>() -> T { fatalError() }\nlet a = 1, z = 1\nlet b = -1.5\nlet c = [1, 2]\nlet d = S()\nlet e = F()\nlet h = G<Int>()\nlet i = f()\nlet j: Int = g()\nlet k = g()\nlet l = d\nlet m = \"\\(1)\"\nlet n = [String: Int]()\nlet o = [1, 2.5]\nlet p = 1 as UInt8\nlet q = [Int?]()\nlet r = a + 1\n",
      { "a: Int", "b: Double", "c: [Int]", "d: S", "e: ?", "h: G<Int>", "i: [S]", "k: ?", "l: S", "m: String", "n: [String: Int]", "o: ?", "p: UInt8", "r: ?" } },
    { "literals with their own types", "typealias IntegerLiteralType = Int8\nlet a = 1\nlet b = true\n", { "a: ?", "b: Bool" } },
    { "initializers of some uses", "@propertyWrapper struct W<T> { var wrappedValue: T; init(wrappedValue: T) { self.wrappedValue = wrappedValue } }\nextension W where T == Int { init() { self.init(wrappedValue: 7) } }\n@W var x: Int\n"
      "@propertyWrapper struct V<T> { var wrappedValue: T; init(wrappedValue: T) { self.wrappedValue = wrappedValue } }\nextension V<Int> { init(wrappedValue: Int, n: Int) { self.init(wrappedValue: n) }; init(k: Int) { self.init(wrappedValue: k) } }\n@V var y: Int\n"
      "@propertyWrapper struct U { var wrappedValue: Int; init(wrappedValue: Int = 3) { self.wrappedValue = wrappedValue } }\n@U var z: Int\n@propertyWrapper struct P { var count = 0; var wrappedValue: Int }\n@P var q = 1\n",
      { "@W = unknown", "@V = V/1: T set init(w)", "@U = U/0: Int set init(w) init()", "@P = P/0: Int set init(w)" } },
    { "builder parts of some uses", "@resultBuilder struct R<T> { static func buildBlock(_ x: T) -> T { x } }\nextension R<Int> { static func buildArray(_ x: [Int]) -> Int { 0 } }\n@R<Int> var x: Int { 1 }\n", { "@R<Int> = unknown" } },
    { "what types inherit", "class A {}\nprotocol Q: Encodable {}\nprotocol R {}\ntypealias Both = R & Swift.Codable\nclass B: A, Q {}\nclass C: Elsewhere {}\nclass D: R, Sendable {}\nstruct E: Both {}\nstruct F {}\nextension F: Decodable {}\nenum G: String { case a }\nclass H: B {}\nstruct N { protocol Codable {}\n struct M: Codable {} }\n",
      { "coding A: no", "coding B: yes", "coding C: unknown", "coding D: no", "coding E: yes", "coding F: yes", "coding G: no", "coding H: yes", "coding M: no", "B from A: class", "B from Q: protocol", "C from Elsewhere: other", "D from Sendable: protocol", "G from String: other", "M from Codable: protocol" } },
    { "cycles", "typealias A = B1\ntypealias B1 = A\n@A var x = 1\nclass C: D {}\nclass D: C {}\n@C var y = 1\nprotocol P: P {}\nstruct S: P { var z: Int { 1 } }\nextension A.Q {}\nC { 1 }\n", { "@A = unknown", "@C = unknown" } },
};

static bool has_line(const char *text, const char *line) {
    size_t len = strlen(line);
    for (const char *p = text; (p = strstr(p, line)) != NULL; p++) {
        if ((p == text || p[-1] == '\n') && (p[len] == '\n' || p[len] == '\0')) return true;
    }
    return false;
}

static void test_facts(void) {
    for (uint32_t i = 0; i < DS_COUNT(k_facts); i++) {
        const FactCase *t = &k_facts[i];
        Arena arena;
        arena_init(&arena, 1 << 16);
        SourceFile *files[8];
        uint32_t count = 0;
        for (const char *src = t->src; src && count < 8;) {
            const char *end = strstr(src, "//---\n");
            uint32_t len = end ? (uint32_t)(end - src) : (uint32_t)strlen(src);
            ParseResult pr;
            files[count++] = parse_source_file(&arena, src, len, &pr);
            check(pr.ok, t->name, pr.first_error.msg);
            src = end ? end + 6 : NULL;
        }
        DsCtx c;
        ds_init(&c, &arena, ds_facts_from_files(&arena, files, count));
        Dump d = { .f = c.facts, .arena = &arena, .log = { .c = &c } };
        DsVisitor v = { .ctx = &d, .decl = dump_decl, .expr = dump_expr };
        for (uint32_t f = 0; f < count; f++) ds_walk_file(&v, files[f]);
        bool ok = check(!strstr(d.log.text, "SEVERAL") && !strstr(d.log.text, "COPY DIFFERS"), t->name, "contradiction");
        for (int j = 0; j < 16 && t->lines[j]; j++) ok &= check(has_line(d.log.text, t->lines[j]), t->name, t->lines[j]);
        if (!ok) printf("  all facts:\n%s", d.log.text);
        arena_free(&arena);
    }
}

/* Facts of much code at once: nothing must crash, contradict itself, or take time that grows faster than the code. */
static void test_large_facts(void) {
    FILE *f = popen("d=$(xcrun --show-sdk-path); find $d/usr/lib/swift $d/System/Library/Frameworks/SwiftUI*.framework "
                    "$d/System/Library/Frameworks/Combine.framework $d/System/Library/Frameworks/Foundation.framework "
                    "-name 'arm64e-apple-macos.swiftinterface' 2>/dev/null | sort", "r");
    Arena arena;
    arena_init(&arena, 1 << 20);
    DsCtx c;
    ds_init(&c, &arena, NULL);
    DsVec files = {0}, texts = {0};
    char path[1024];
    while (f && fgets(path, sizeof(path), f)) {
        path[strcspn(path, "\n")] = '\0';
        DsText t = ds_read_all(path);
        ParseResult pr;
        ds_push(&c, &files, parse_source_file(&arena, t.ptr, (uint32_t)strlen(t.ptr), &pr));
        ds_push(&c, &texts, t.ptr);
    }
    if (f) pclose(f);
    clock_t start = clock();
    const DsFacts *facts = ds_facts_from_files(&arena, (SourceFile *const *)files.items, files.count);
    clock_t built = clock();
    Dump d = { .f = facts, .arena = &arena, .log = { .c = &c } };
    DsVisitor v = { .ctx = &d, .decl = dump_decl, .expr = dump_expr };
    bool contradiction = false;
    for (uint32_t i = 0; i < files.count; i++) {
        SourceFile *sf = (SourceFile *)files.items[i];
        for (uint32_t j = 0; j < sf->decl_count; j++) {
            d.log.len = 0;
            d.log.text[0] = '\0';
            ds_walk_decl(&v, &sf->decls[j], NULL);
            contradiction |= strstr(d.log.text, "SEVERAL") || strstr(d.log.text, "COPY DIFFERS");
        }
    }
    check(!contradiction, "large facts", "contradiction");
    printf("facts of %u interfaces: index %.0f ms, every question asked %.0f ms\n", files.count,
           (double)(built - start) * 1000 / CLOCKS_PER_SEC, (double)(clock() - built) * 1000 / CLOCKS_PER_SEC);
    for (uint32_t i = 0; i < texts.count; i++) free(texts.items[i]);
    arena_free(&arena);
}

/* ---- Copies mean the same: every declaration is replaced by its copy ---- */

static bool copy_all(DsCtx *c, SourceFile *sf) {
    for (uint32_t i = 0; i < sf->decl_count; i++) sf->decls[i] = ds_clone_decl(c, sf->decls[i]);
    return true;
}

static const DsCase k_copies[] = {
    { .name = "values and control flow", .opt = true, .mode = 56, .src =
      "enum E: Error { case a(Int), b }\nfunc f(_ x: Int) throws(E) -> Int { if x > 2 { throw .a(x) } else if x == 1 { return 10 } else { return x } }\n"
      "outer: for i in 0..<5 where i != 3 {\n for j in [1, 2] { if j == 2 { continue outer }; do { print(i, try f(i)) } catch .a(let n) { print(\"a\", n); break outer } catch { print(error) } }\n}\n"
      "var n = 3\nwhile n > 0 { n -= 1; defer { print(\"d\", n) }; if n == 1 { continue }; print(n) }\nrepeat { n += 1 } while n < 3\nprint(n)\n"
      "let s = switch n { case 1, 2: \"low\"; case let x where x > 2: \"high \\(x)\"; default: \"?\" }\nprint(s)\n" },
    { .name = "types and accessors", .mode = 56, .src =
      "protocol P { associatedtype A; var a: A { get } }\nstruct S<T: Equatable>: P where T: CustomStringConvertible { var a: T; var log: [String] = []\n"
      " var b: T { get { a } set(v) { log.append(\"set \\(v)\"); a = v } }\n var c = 1 { willSet { log.append(\"w\\(newValue)\") } didSet(o) { log.append(\"d\\(o)\") } }\n"
      " subscript(i: Int, d: Int = 2) -> Int { i * d }\n init(_ a: T) { self.a = a } }\n"
      "extension S { static func make(_ x: T...) -> [S<T>] { x.map { S($0) } } }\nvar s = S(1)\ns.b = 5; s.c = 7\nprint(s.a, s.log, s[3], s[3, 3], S.make(1, 2).count)\n" },
    { .name = "closures and key paths", .src =
      "final class C { var x = 1; deinit { print(\"gone\") } }\nfunc run() { let c = C(); let f = { [weak c, y = c.x + 1] (a: Int, b: Int) -> Int in (c?.x ?? 0) + y + a + b }\n print(f(1, 2)) }\nrun()\n"
      "let k = \\C.x, z = \\[Int].[1]\nprint(C()[keyPath: k], [4, 5][keyPath: z])\nprint([3, 1, 2].sorted { $0 > $1 }.map(String.init).joined(separator: \",\"))\n" },
    { .name = "conditions of the compiler", .src =
      "#if os(macOS)\nlet os = \"mac\"\n#else\nlet os = \"other\"\n#endif\nfunc f() -> [Int] {\n [3, 1, 2]\n #if DEBUG_X\n  .reversed()\n #elseif os(macOS)\n  .sorted()\n #if !DEBUG_X\n  .map { $0 * 2 }\n #endif\n #endif\n  .filter { $0 > 2 }\n}\n"
      "print(os, f())\nswitch f().count {\n#if os(macOS)\ncase 2: print(\"two\")\n#endif\ndefault: print(\"more\")\n}\n" },
    { .name = "concurrency", .src =
      "actor A { var n = 0; func add(_ x: Int) -> Int { n += x; return n } }\n@main struct M { static func main() async throws { let a = A()\n async let x = a.add(1)\n print(await x)\n"
      " let t = await withTaskGroup(of: Int.self) { g in for i in 1...3 { g.addTask { i * i } }; var s = 0; for await v in g { s += v }; return s }\n print(t) } }\n" },
    { .name = "operators and packs", .src =
      "precedencegroup Pow { higherThan: MultiplicationPrecedence\n associativity: right }\ninfix operator **: Pow\nfunc ** (a: Int, b: Int) -> Int { (0..<b).reduce(1) { r, _ in r * a } }\nprint(2 ** 3 ** 2 * 2 - -1)\n"
      "func each<each T>(_ x: repeat each T) -> Int { var n = 0; repeat (n += 1, print(each x)).0; return n }\nprint(each(1, \"a\", true))\n" },
    { .name = "ends in a crash", .exit_with = "crash", .src = "print(1)\nlet a: [Int] = []\nprint(a[0])\n" },
};

/* ---- Facts against the reference compiler ----
 *
 * The builder B notes each number that it is given. The pass writes into the program which numbers it says are built
 * (`claimed`) and which are not (`denied`), by the first number in each closure and member; the program checks them. */

typedef struct Claims {
    DsCtx *c;
    DsVec claimed, denied;
    uint32_t unknown;
} Claims;

static void claim(Claims *k, StrView number, const DsBuilder *b, bool known) {
    if (number.len == 0) return;
    AstExpr *e = ds_expr(k->c, EXPR_INT, (SrcLoc){0});
    e->as.lit = number;
    if (known) ds_push(k->c, b ? &k->claimed : &k->denied, e);
    k->unknown += !known;
}

static DsWalk claim_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    Claims *k = (Claims *)ctx;
    if ((*slot)->kind != EXPR_CLOSURE) return DS_GO;
    StrView number = sv_empty();
    DsVisitor v = { .ctx = &number, .expr = first_int };
    ds_walk_expr(&v, slot, NULL);
    bool known = false;
    const DsBuilder *b = k->c->facts->closure_builder(k->c->facts->ctx, *slot, &known);
    claim(k, number, b, known);
    return DS_GO;
}

static DsWalk claim_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)scope;
    Claims *k = (Claims *)ctx;
    AstDecl *d = *slot;
    if (d->kind < DECL_STRUCT || d->kind > DECL_EXTENSION || d->kind == DECL_PROTOCOL) return DS_GO;
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) {
        AstDecl *m = d->as.type_decl.members[i];
        bool is_func = m->kind == DECL_FUNC, is_var = m->kind == DECL_VAR && m->as.var_decl.bindings[0].accessor_count == 1;
        if (m->attrs.count > 0 || (!is_func && !is_var)) continue;
        StrView number = sv_empty();
        DsVisitor v = { .ctx = &number, .expr = first_int };
        AstStmt **body = is_func ? m->as.func_decl.body : m->as.var_decl.bindings[0].accessors[0].body;
        uint32_t count = is_func ? m->as.func_decl.body_count : m->as.var_decl.bindings[0].accessors[0].body_count;
        if (count != 1 || body[0]->kind != STMT_EXPR || body[0]->as.expr->kind != EXPR_INT) continue;
        ds_walk_stmt(&v, &body[0], NULL);
        bool known = false;
        const DsBuilder *b = k->c->facts->member_builder(k->c->facts->ctx, d, m, &known);
        claim(k, number, b, known);
    }
    return DS_GO;
}

static bool write_claims(DsCtx *c, SourceFile *sf) {
    Claims k = { .c = c };
    DsVisitor v = { .ctx = &k, .decl = claim_decl, .expr = claim_expr };
    ds_walk_file(&v, sf);
    AstExpr *unknown = ds_int(c, k.unknown, (SrcLoc){0});
    DsVec unknowns = {0};
    ds_push(c, &unknowns, unknown);
    for (uint32_t i = 0; i < sf->decl_count; i++) {
        AstDecl *d = sf->decls[i];
        if (d->kind != DECL_LET || d->as.var_decl.bindings[0].pattern->kind != PAT_IDENT) continue;
        StrView name = d->as.var_decl.bindings[0].pattern->as.ident.name;
        DsVec *list = sv_eq_cstr(name, "claimed") ? &k.claimed : sv_eq_cstr(name, "denied") ? &k.denied :
                      sv_eq_cstr(name, "unknown") ? &unknowns : NULL;
        if (!list) continue;
        AstExpr *e = ds_expr(c, EXPR_ARRAY, d->loc);
        e->as.array.elems = (AstExpr **)list->items;
        e->as.array.elem_count = list->count;
        d->as.var_decl.bindings[0].init = e;
    }
    return true;
}

#define CLAIMS_HEAD \
    "let claimed: [Int] = []\nlet denied: [Int] = []\nlet unknown: [Int] = []\nvar applied: Set<Int> = []\n" \
    "@resultBuilder struct B { static func buildBlock(_ x: Int...) -> Int { x.reduce(0, +) }\n" \
    " static func buildExpression(_ x: Int) -> Int { applied.insert(x); return x } }\n"
#define CLAIMS_TAIL \
    "print(\"wrongly claimed\", claimed.filter { !applied.contains($0) }, \"wrongly denied\", denied.filter { applied.contains($0) })\n"

static const DsCase k_claims[] = {
    { .name = "functions", .mode = 5, .has = { "unknown: [Int] = [0]", "claimed: [Int] = [1, 3, 5, 7, 9, 11, 14, 16, 22, 24, 26]" }, .src = CLAIMS_HEAD
      "func f(_ n: Int = 0, @B _ c: () -> Int) { _ = c() }\nfunc g(_ c: () -> Int, @B then d: () -> Int) { _ = c() + d() }\n"
      "func h(c: () -> Int = { 90 }, @B d: () -> Int = { 91 }) { _ = c() + d() }\n"
      "func t<T>(@B _ c: () -> T) { _ = c() }\nfunc v(_ n: Int..., @B c: () -> Int) { _ = c() }\nfunc e(@B _ c: @escaping () -> Int, _ n: Int = 3) { _ = c() }\n"
      "f { 1 }\nf(2) { 3 }\nf(4, { 5 })\ng { 6 } then: { 7 }\ng({ 8 }, then: { 9 })\nh(d: { 11 })\nlet k = { 13 }\n_ = k()\nt { 14 }\n_ = [1].map { _ in 15 }\nv(1, 2) { 16 }\nh()\n"
      "typealias F = () -> Int\nfunc a(n: Int = 1, x: String = \"\", @B c: F) { _ = c() }\na(x: \"\") { 22 }\n"
      "func outer() { func f(_ c: () -> Int) { _ = c() }\n f { 23 } }\nouter()\nenum N { static func f() { e { 24 } }; static func e(@B c: () -> Int) { _ = c() } }\nN.f()\n"
      "func s(@B a: () -> Int, b: () -> Int) { _ = a() + b() }\ns { 26 } b: { 27 }\n" CLAIMS_TAIL },
    { .name = "types", .mode = 5, .has = { "unknown: [Int] = [1]", "claimed: [Int] = [1, 2, 3, 4, 18, 19, 6, 7, 9, 10, 11, 12, 13, 14, 15]" }, .src = CLAIMS_HEAD
      "struct V { @B let c: () -> Int; var n = 1 }\n_ = V { 1 }.c()\n_ = V(c: { 2 }, n: 3).c()\nstruct W { @B let c: Int }\n_ = W { 3 }\n"
      "class K { init(@B _ c: () -> Int) { _ = c() } }\nclass L: K {}\nextension K { convenience init(n: Int, @B _ c: () -> Int) { self.init { c() } } }\nclass L2: L { override init(@B _ c: () -> Int) { super.init { 30 } ; _ = c() } }\n_ = K { 4 }\n_ = L { 5 }\n_ = L(n: 1) { 18 }\n_ = L2 { 19 }\ntypealias M = K\n_ = M { 6 }\n_ = K.init { 7 }\n"
      "struct S { func m(@B _ c: () -> Int) -> S { _ = c(); return self }\n func n(_ c: () -> Int) { _ = c() }\n static func s(@B _ c: () -> Int) -> S { _ = c(); return S() }\n"
      " func t() { _ = m { 9 }; _ = self.m { 10 }; _ = Self.s { 11 }.m { 12 }; n { 17 } }\n func callAsFunction(@B _ c: () -> Int) { _ = c() }\n subscript(@B c: () -> Int) -> Int { c() } }\n"
      "let s = S()\ns.t()\ns { 13 }\n_ = s[{ 14 }]\n(S()).m { 15 }.n { 16 }\n" CLAIMS_TAIL },
    { .name = "protocols and extensions", .mode = 5, .has = { "unknown: [Int] = [0]", "claimed: [Int] = [1, 11, 2, 3, 4, 5]" }, .src = CLAIMS_HEAD
      "protocol P { func m(@B _ c: () -> Int) }\nextension P { func x(@B _ c: () -> Int) { _ = c() } }\nstruct S: P { func m(_ c: () -> Int) { _ = c() } }\n"
      "let s = S(), p: any P = s\ns.m { 10 }\ns.x { 1 }\nclass C { func m(@B _ c: () -> Int) { _ = c() } }\nclass D: C { override func m(_ c: () -> Int) { _ = c() } }\nclass E: D {}\nC().m { 11 }\nD().m { 12 }\nE().m { 13 }\n\nfunc g(_ q: P) { q.m { 2 }; q.x { 3 } }\ng(s)\n"
      "extension S { struct In { static func f(@B c: () -> Int) { _ = c() } }\n func y() { In.f { 4 } } }\ns.y()\nS.In.f { 5 }\n" CLAIMS_TAIL },
    { .name = "requirements", .mode = 5, .has = { "claimed: [Int] = [1, 2, 3, 5, 7]", "denied: [Int] = [4, 6, 8]", "unknown: [Int] = [0]" }, .src = CLAIMS_HEAD
      "protocol P { associatedtype A; @B var a: A { get }\n @B func m(x: Int) -> Int\n @B static var s: Int { get } }\nprotocol Q: P { @B func q() -> Int }\n"
      "struct S: Q { var a: Int { 1 }\n func m(x: Int) -> Int { 2 }\n static var s: Int { 3 }\n func m(y: Int) -> Int { 4 }\n func q() -> Int { 5 } }\n"
      "struct T { var a: Int { 6 }\n static var s: Int { 8 } }\nextension T: P { func m(x: Int) -> Int { 7 } }\n"
      "_ = S().a + S().m(x: 0) + S.s + S().m(y: 0) + S().q() + T().a + T().m(x: 0) + T.s\n" CLAIMS_TAIL },
    { .name = "overloads and shadowing", .mode = 5, .src = CLAIMS_HEAD
      "func f(@B a: () -> Int) { _ = a() }\nfunc f(b: () -> Int) { _ = b() }\nf(a: { 1 })\nf(b: { 2 })\n"
      "func g(@B _ c: () -> Int) { _ = c() }\nfunc g(_ n: Int, _ c: () -> Int) { _ = c() }\ng { 3 }\ng(1) { 4 }\n"
      "func h(g: (() -> Int) -> Int) { _ = g { 5 } }\nh { $0() }\nstruct S { func g(_ c: () -> Int) { _ = c() }\n func t() { g { 6 } } }\nS().t()\n"
      "func d(a: () -> Int = { 80 }, @B b: () -> Int) { _ = a() + b() }\nd { 7 }\nfunc e(@B a: () -> Int, b: (() -> Int)? = nil) { _ = a() }\ne { 8 }\n"
      "func i(@B c: () -> Int = { 92 }) { _ = c() }\ni()\nf(a: true ? { 9 } : { 10 })\n" CLAIMS_TAIL },
};

/* ---- The harness must notice what is wrong ---- */

static DsWalk add_one(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    if ((*slot)->kind == EXPR_INT) *slot = ds_int((DsCtx *)ctx, 7, (*slot)->loc);
    return DS_GO;
}

static bool change_value(DsCtx *c, SourceFile *sf) {
    DsVisitor v = { .ctx = c, .expr = add_one };
    ds_walk_file(&v, sf);
    return true;
}

static bool never_done(DsCtx *c, SourceFile *sf) {
    AstDecl **more = ARENA_ALLOC_N(c->arena, AstDecl *, sf->decl_count + 1);
    for (uint32_t i = 0; i < sf->decl_count; i++) more[i] = sf->decls[i];
    more[sf->decl_count] = ds_clone_decl(c, sf->decls[0]);
    sf->decls = more;
    sf->decl_count++;
    return true;
}

static bool refuse_all(DsCtx *c, SourceFile *sf) {
    return ds_refuse(c, "test", sf->decls[0]->loc, "for no reason");
}

static bool do_nothing(DsCtx *c, SourceFile *sf) {
    (void)c;
    (void)sf;
    return true;
}

static void test_harness(void) {
    static const DsCase k_print[] = { { .name = "bad", .src = "_ = 1\nprint(2)\n" } };
    static const DsCase k_refused[] = { { .name = "bad", .src = "_ = 1\nprint(2)\n", .refuse = "for no reason" } };
    static const DsCase k_lacks[] = { { .name = "bad", .src = "print(2)\n", .has = { "print(3)" } } };
    static const DsCase k_has[] = { { .name = "bad", .src = "print(2)\n", .hasnt = { "print(2)" } } };
    static const DsCase k_invalid[] = { { .name = "bad", .src = "let x: Int = \"\"\n" } };
    static const struct { const char *what; const DsCase *cases; bool (*pass)(DsCtx *, SourceFile *); bool good; } k_runs[] = {
        { "other output", k_print, change_value, false }, { "not idempotent", k_print, never_done, false },
        { "refused without need", k_print, refuse_all, false }, { "not refused", k_refused, do_nothing, false },
        { "text is missing", k_lacks, do_nothing, false }, { "text is there", k_has, do_nothing, false },
        { "original is invalid", k_invalid, do_nothing, false }, { "good", k_print, do_nothing, true },
        { "refused as it should", k_refused, refuse_all, true },
    };
    char *no_args[] = { (char *)"t", NULL };
    for (uint32_t i = 0; i < DS_COUNT(k_runs); i++) {
        fflush(stdout);
        int out = dup(1), none = open("/dev/null", O_WRONLY);
        dup2(none, 1);
        int failed = ds_run_cases("self", k_runs[i].cases, 1, k_runs[i].pass, 1, no_args);
        fflush(stdout);
        dup2(out, 1);
        close(out);
        close(none);
        check((failed == 0) == k_runs[i].good, "harness", k_runs[i].what);
    }
}

int main(int argc, char **argv) {
    test_builders();
    test_trees();
    test_walk();
    test_attributes();
    test_facts();
    test_interfaces();
    test_large_facts();
    test_harness();
    printf("SUMMARY util checks: %u checks, %u fact cases, %u failed\n", g_checks, DS_COUNT(k_facts), g_failed);
    int copies = ds_run_cases("util copies", k_copies, DS_COUNT(k_copies), copy_all, argc, argv);
    int claims = ds_run_cases("util claims", k_claims, DS_COUNT(k_claims), write_claims, argc, argv);
    return g_failed > 0 || copies || claims;
}
