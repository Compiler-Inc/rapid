/* String interpolation, in both forms: every program runs before and after the pass, compiled by the reference compiler. */

#include "desugar_harness.h"

/* What does not know its type is refused, so that every case says which strings stay. */
static bool strings(DsCtx *c, SourceFile *sf) { return ds_interpolation_checked(c, sf, true); }

/* ds_interpolate for every string, twice with the same result. A `do` used as a value cannot be compiled by the reference
 * compiler, so what happens to the value, `=` or `return`, is moved to the end of the block. */
typedef struct Values {
    DsCtx *c;
    const AstType *type; /* of `as` around the next string */
    bool ok;
} Values;

static const char *dump_expr(DsCtx *c, const AstExpr *e) {
    const char *why = NULL, *text = ds_print_expr(c->arena, e, &(DsPrintOptions){ .keep_dollar = true }, &why);
    return text ? text : "";
}

static DsWalk note_cast(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    if ((*slot)->kind == EXPR_CAST && (*slot)->as.cast.expr->kind == EXPR_STRING_INTERP) {
        ((Values *)ctx)->type = (*slot)->as.cast.type;
    }
    return DS_GO;
}

static void to_value(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    Values *v = (Values *)ctx;
    DsCtx *c = v->c;
    AstExpr *e = *slot;
    if (e->kind == EXPR_CAST && e->as.cast.expr->kind == EXPR_DO) *slot = e->as.cast.expr;
    if (e->kind != EXPR_STRING_INTERP) return;
    const AstType *type = v->type ? v->type : ds_named_type(c, sv_from_cstr("String"), NULL, 0, e->loc);
    v->type = NULL;
    const char *before = dump_expr(c, e);
    uint32_t id = c->next_id;
    AstExpr *first = ds_interpolate(c, e, type);
    c->next_id = id;
    AstExpr *again = ds_interpolate(c, e, type);
    if (!first || !again || first == again || !*before || strcmp(before, dump_expr(c, e)) != 0 ||
        strcmp(dump_expr(c, first), dump_expr(c, again)) != 0) {
        v->ok = ds_refuse(c, "test", e->loc, "a second run differs or has changed the string");
        return;
    }
    *slot = again;
}

static void use_in_block(void *ctx, AstStmt **slot, const DsScope *scope) {
    (void)scope;
    (void)ctx;
    AstExpr *e = (*slot)->kind == STMT_EXPR || (*slot)->kind == STMT_RETURN ? (*slot)->as.expr : NULL;
    AstExpr **value = e && e->kind == EXPR_ASSIGN ? &e->as.op_expr.rhs : (*slot)->kind == STMT_RETURN ? &(*slot)->as.expr : NULL;
    if (!value || !*value || (*value)->kind != EXPR_DO) return;
    AstStmt *block = (*value)->as.stmt_expr.stmt;
    AstStmt **last = &block->as.do_stmt.body[block->as.do_stmt.body_count - 1];
    *value = (*last)->as.expr;
    *last = *slot;
    *slot = block;
}

static DsWalk find_value(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    Values *v = (Values *)ctx;
    if ((*slot)->kind == EXPR_DO) v->ok = ds_refuse(v->c, "test", (*slot)->loc, "a string where the test cannot move its use");
    return DS_GO;
}

static bool string_values(DsCtx *c, SourceFile *sf) {
    Values v = { .c = c, .ok = true };
    ds_walk_file(&(DsVisitor){ .ctx = &v, .expr = note_cast, .leave_expr = to_value }, sf);
    ds_walk_file(&(DsVisitor){ .ctx = &v, .leave_stmt = use_in_block }, sf);
    ds_walk_file(&(DsVisitor){ .ctx = &v, .expr = find_value }, sf);
    return v.ok;
}

static const DsCase k_string_cases[] = {
    { .name = "plain", .src =
          "let a = 3, b = \"x\"\n"
          "print(\"a\\(a)b\\(b)\" as String)\n"
          "let s = \"v = \\(a + 1), \\(b)!\"\n"
          "print(s, s.count)\n",
      .has = { "DefaultStringInterpolation(literalCapacity: 2, interpolationCount: 2)", ".appendInterpolation(a)" },
      .hasnt = { "\\(" },
      .mode = 56,
      .opt = true },
    { .name = "empty pieces", .src =
          "let n = 5\n"
          "let s: String = \"\\(n)\", t: String = \"\\(n)\\(n)\", u: String = \"\\(n) \"\n"
          "print(s, t, u)\n",
      .has = { "appendLiteral(\"\")", "literalCapacity: 0, interpolationCount: 1" } },
    { .name = "places that say String", .src =
          "struct S { var n = 1\n"
          "    func a() -> String { \"a\\(n)\" }\n"
          "    func b() -> String { return \"b\\(n)\" }\n"
          "    var c: String { \"c\\(n)\" }\n"
          "    var d: String { get { if n > 0 { return \"d\\(n)\" }; return (\"e\\(n)\") } }\n"
          "    subscript(i: Int) -> String { \"f\\(i)\" }\n"
          "    func e(_ s: String = \"g\\(2)\") -> String { s }\n"
          "    func f(_ on: Bool) -> String { on ? \"h\\(n)\" : \"i\\(n)\" }\n"
          "    func g() -> String? { \"j\\(n)\" }\n"
          "    func h() -> Any { \"k\\(n)\" }\n"
          "    let i: String = \"l\\(4)\"\n"
          "    static let j: String = \"m\\(5)\"\n"
          "}\n"
          "let s = S()\n"
          "print(s.a(), s.b(), s.c, s.d, s[3], s.e(), s.f(true), s.f(false), s.g()!, s.h(), s.i, S.j, \"n\\(1)\".count, \"o\\(2)\".uppercased())\n"
          "let f = { () -> String in return \"p\\(s.n)\" }\n"
          "print(f())\n"
          "_ = \"q\\(f())\"\n",
      .hasnt = { "\\(" } },
    { .name = "escapes", .src =
          "let n = 1\n"
          "print(\"tab\\t\\(n)\\nline \\\"q\\\" \\\\ \\u{e9}\\u{1F600}\\0\\r\\(n)'\\'\" as String)\n"
          "print(\"\\u{7f}\\(n)\\u{1}\".unicodeScalars.map(\\.value))\n" },
    { .name = "literal capacity counts decoded bytes", .src =
          "let n = 1\n"
          "let s: String = \"\\u{e9}\\n\\(n)é😀\"\n"
          "print(s, s.utf8.count)\n",
      .has = { "literalCapacity: 9" } },
    { .name = "raw strings", .src =
          "let n = 7\n"
          "print(#\"raw \\n \\(n) \\#(n) \\#n\"# as String)\n"
          "print(##\"two \\#(n) \\##(n) \"#\"## as String)\n" },
    { .name = "multi-line", .src =
          "let n = 7\n"
          "let s: String = \"\"\"\n"
          "    first \\(n)\n"
          "      indented \\(n) \\\n"
          "    joined\n"
          "    \"quoted\" \\(\"nested \\(n)\" as String)\n"
          "\n"
          "    last\n"
          "    \"\"\"\n"
          "print(s)\n"
          "let t: String = \"\"\"\n"
          "\\(n)\n"
          "\\(n)\n"
          "\"\"\"\n"
          "print(t)\n"
          "let u: String = #\"\"\"\n"
          "    a \\(n) \\#(n) \\#\n"
          "    b\n"
          "    \"\"\"#\n"
          "print(u)\n",
      .mode = 56 },
    { .name = "nested", .src =
          "let a = [1, 2]\n"
          "print(\"o \\(a.map { \"i\\($0)\" as String }.joined(separator: \"-\")) \\(\"x\\(\"y\\(a.count)\" as String)\" as String)\" as String)\n" },
    { .name = "labels, formats and several arguments", .src =
          "struct Money { var cents: Int }\n"
          "extension DefaultStringInterpolation {\n"
          "    mutating func appendInterpolation(_ m: Money, symbol: String = \"$\") { appendLiteral(symbol + String(m.cents / 100) + \".\" + String(m.cents % 100)) }\n"
          "    mutating func appendInterpolation(pad n: Int, _ width: Int) { let s = String(n); appendLiteral(String(repeating: \"0\", count: max(0, width - s.count)) + s) }\n"
          "    mutating func appendInterpolation(_ n: Int, radix: Int) { appendLiteral(String(n, radix: radix)) }\n"
          "    mutating func appendInterpolation() { appendLiteral(\"<nothing>\") }\n"
          "    mutating func appendInterpolation(if on: Bool, _ text: @autoclosure () -> String) { if on { appendLiteral(text()) } }\n"
          "}\n"
          "let m = Money(cents: 1234)\n"
          "print(\"\\(m) \\(m, symbol: \"E\") \\(pad: 7, 3) \\() \\((m.cents, 4)) \\(255, radix: 16) \\(if: false, \"no\")\\(if: true, \"yes\")\" as String)\n",
      .has = { "symbol: \"E\"", "radix: 16" } },
    { .name = "order of evaluation", .src =
          "func t(_ s: String) -> String { print(\"eval\", s); return s }\n"
          "print(\"\\(t(\"a\"))-\\(t(\"b\"))\\(t(\"c\") + t(\"d\"))\" as String)\n",
      .opt = true },
    { .name = "optionals, types and descriptions", .src =
          "struct P: CustomStringConvertible { var description: String { \"P!\" } }\n"
          "let o: Int? = 4\n"
          "print(\"\\(o as Any) \\(String(describing: o)) \\(P()) \\(Int.self) \\([P()]) \\(1.5) \\(true)\" as String)\n" },
    { .name = "shorthand arguments", .src =
          "let f: (Int, String) -> String = { \"\\($0) and \\($1) and \\($0)\" as String }\n"
          "print(f(1, \"b\"), [1, 2].map { \"<\\($0)>\" as String }, [3].map { n in \"\\([1, 2].map { $0 + n })\" as String })\n",
      .opt = true },
    { .name = "changes of captured variables", .src =
          "func f() -> String { var n = 0; func next() -> Int { n += 1; return n }; let s: String = \"\\(next())\\(next())\\(n)\"; n += 1; return s + (\"\\(n)\" as String) }\n"
          "print(f())\n" },
    { .name = "inout and mutating self", .src =
          "struct S { var n = 1; mutating func up() -> Int { n += 1; return n }; mutating func text() -> String { \"\\(up())\\(n)\" } }\n"
          "var s = S(); print(s.text())\n"
          "func g(_ x: inout Int) -> String { return \"\\(x)\" }\n"
          "var k = 4; print(g(&k))\n" },
    { .name = "try and await in a string", .src =
          "struct E: Error { }\n"
          "func a(_ n: Int) throws -> Int { if n > 2 { throw E() }; return n }\n"
          "func b(_ n: Int) async -> Int { n * 2 }\n"
          "func f(_ n: Int) throws -> String { return \"t\\(try a(n))\" }\n"
          "func g(_ n: Int) async throws -> String { return \"u\\(try a(n))\\(await b(n))\" }\n"
          "print(try f(1), try await g(2))\n"
          "if let s = try? f(3) { print(s) } else { print(\"failed\") }\n",
      .has = { "(try { () throws -> String in", "async throws" } },
    { .name = "a mark outside with plain parts", .src =
          "let n = 1\n"
          "func f() throws -> Int { 1 }\n"
          "func g() throws -> String { let k = try f(); return try \"\\(k)\" }\n"
          "print(try g())\n",
      .refuse = "needs to know which calls" },
    { .name = "unmarked effects in the parts stay", .src =
          "func f() throws -> Int { 1 }\n"
          "func g() throws -> String { return try \"\\(f())\" }\n"
          "print(try g())\n",
      .refuse = "needs to know which calls",
      .run_refused = true },
    { .name = "other types stay", .src =
          "struct Mine: ExpressibleByStringInterpolation, CustomStringConvertible { let v: String; init(stringLiteral s: String) { v = \"lit \" + s }\n"
          "    init(stringInterpolation i: DefaultStringInterpolation) { v = \"int \" + String(stringInterpolation: i) }; var description: String { v } }\n"
          "let a: Mine = \"x\\(1)\"\n"
          "func f(_ m: Mine) { print(m) }\n"
          "func f() -> Mine { \"r\\(3)\" }\n"
          "f(\"y\\(2)\"); print(a, f())\n"
          "let l: [Mine] = [\"z\\(1)\"]; print(l)\n",
      .refuse = "needs type",
      .run_refused = true },
    { .name = "arguments whose type is not known", .src =
          "func f(_ s: String) { print(\"string\", s) }\n"
          "func f(_ s: Substring) { print(\"sub\", s) }\n"
          "f(\"a\\(1)\")\n",
      .refuse = "needs type",
      .run_refused = true },
    { .name = "initializers", .src =
          "struct S { let a: String; let b: String; let n: Int\n"
          "    init(n: Int) { let t: String = \"p\\(n)\"; a = t; self.n = n; let u: String = \"q\\(a)\"; b = u } }\n"
          "print(S(n: 3))\n",
      .refuse = "may not use `self` yet",
      .run_refused = true },
    { .name = "static and class context", .src =
          "class A { let n = 2; class var name: String { \"A\\(self)\" }; func s() -> String { \"\\(n)\\(self.n)\\(type(of: self))\" } }\n"
          "class B: A { override func s() -> String { \"B\\(super.s())\" } }\n"
          "print(A.name, B().s())\n" },
    { .name = "actor", .src =
          "actor A { var n = 1; func s() -> String { n += 1; return \"n\\(n)\" }; func t() async -> String { \"t\\(await other())\" }; func other() async -> Int { n } }\n"
          "let a = A(); print(await a.s(), await a.t())\n" },
    { .name = "main actor", .src =
          "@MainActor final class M { var n = 4; var s: String { \"m\\(n)\" }; func go() { let k: String = \"\\(s)\\(n)\"; print(k) } }\n"
          "M().go()\n" },
    { .name = "typed throws stay", .src =
          "enum E: Error { case a }\n"
          "func a() throws(E) -> Int { throw .a }\n"
          "func f() throws(E) -> String { return \"\\(try a())\" }\n"
          "do { print(try f()) } catch { switch error { case .a: print(\"a\") } }\n",
      .refuse = "error type matters",
      .run_refused = true },
    { .name = "generic values", .src =
          "func show<T>(_ t: T) -> String { \"<\\(t)>\" }\n"
          "struct G<T: CustomStringConvertible> { let t: T; var s: String { \"\\(t.description)|\\(T.self)\" } }\n"
          "print(show(1), show([1: 2]), G(t: 5).s)\n" },
    { .name = "default values and operators", .src =
          "let x = 2\n"
          "let s: String = \"a\\(x)\" + \"b\\(x)\"\n"
          "print(s)\n"
          "print(\"c\\(x)\" as String + \"d\")\n",
      .refuse = "needs type",
      .run_refused = true },
    { .name = "own String type", .src =
          "struct String: ExpressibleByStringInterpolation { init(stringLiteral: Swift.String) { }; init(stringInterpolation: DefaultStringInterpolation) { } }\n"
          "let s: String = \"a\\(1)\"\n"
          "print(type(of: s) == String.self)\n",
      .refuse = "needs type",
      .run_refused = true },
    { .name = "builder members stay", .src =
          "@resultBuilder struct B { static func buildBlock(_ p: String...) -> String { p.joined(separator: \"+\") } }\n"
          "protocol V { @B var body: String { get } }\n"
          "struct A: V { let n = 1; var body: String { \"a\\(n)\"; \"b\\(n)\" } }\n"
          "print(A().body)\n",
      .refuse = "needs type",
      .run_refused = true },
    { .name = "deinit order of temporaries", .src =
          "final class T: CustomStringConvertible { let n: Int; init(_ n: Int) { self.n = n }; deinit { print(\"free\", n) }; var description: String { \"T\\(n)\" } }\n"
          "func f() -> String { return \"\\(T(1))\\(T(2))\" }\n"
          "print(f())\n",
      .opt = true },
    { .name = "autoclosure and escaping", .src =
          "func lazyly(_ s: @autoclosure () -> String) { print(\"before\"); print(s()) }\n"
          "var n = 1\n"
          "lazyly(\"n\\(n)\" as String)\n"
          "let c = { () -> String in \"c\\(n)\" }\n"
          "n = 5\n"
          "print(c())\n" },
    { .name = "function name and unicode", .src =
          "func f(é: Int) -> String { return \"\\(é)→\\(#function)é\" }\n"
          "print(f(é: 1))\n" },
    { .name = "switch and if values", .src =
          "func f(_ n: Int) -> String { switch n { case 0: return \"zero\"; case let k where k < 5: return \"small \\(k)\"; default: return \"big \\(n)\" } }\n"
          "func g(_ n: Int?) -> String { guard let n else { return \"none\" }; return \"some \\(n)\" }\n"
          "print(f(0), f(3), f(9), g(nil), g(1))\n" },
    { .name = "long text", .src =
          "let n = 1\n"
          "let s: String = \"\\(n)0123456789012345678901234567890123456789\\(n)0123456789012345678901234567890123456789012345678901234567890123456789\\(n)\\(n)\\(n)\\(n)\\(n)\\(n)\\(n)\\(n)\"\n"
          "print(s)\n",
      .has = { "literalCapacity: 110, interpolationCount: 10" } },
    { .name = "string in a macro argument", .src =
          "import Foundation\n"
          "let n = 2\n"
          "precondition(n == 2, \"n is \\(n)\")\n"
          "assert(n == 2, \"n is \\(n)\")\n"
          "print(\"ok \\(n)\" as String)\n",
      .refuse = "needs type",
      .run_refused = true },
    { .name = "quotes and brackets in parts", .src =
          "let d = [\"a)\": 1, \"\\\"\": 2]\n"
          "print(\"\\(d[\"a)\"]!) \\(d[\"\\\"\"]!) \\(\"(\")\\(\")\" + \"}\")\" as String)\n" },
    { .name = "shadowed names", .src =
          "func f() -> String { let string0 = 1; let i = 2; return \"\\(string0)\\(i)\" }\n"
          "print(f())\n" },
    { .name = "property initial values and lazies", .src =
          "struct S { static let a: String = \"a\\(1)\"; var b: String = \"b\\(S.a)\"; lazy var c: String = \"c\\(b)\" }\n"
          "var s = S(); print(s.b, s.c)\n" },
    { .name = "nested functions and returns", .src =
          "func f() -> Int { func g() -> String { return \"g\\(1)\" }; let h: () -> String = { return \"h\" }; return g().count + h().count + \"x\\(2)\".count }\n"
          "print(f())\n" },
    { .name = "substring place", .src =
          "let s: Substring = \"a\\(1)\"; let c: Character = \"z\"\n"
          "print(s, c, type(of: s))\n",
      .refuse = "needs type",
      .run_refused = true },
    { .name = "nothing to do in interpolation", .src =
          "print(\"plain\", 1); let s = \"none\"; print(s)\n",
      .untouched = true },
    { .name = "strings with await in operators", .src =
          "func f(_ n: Int?) async -> Int { n ?? 9 }\n"
          "func g() async -> String { return \"a\\(await f(1) + 1)b\\(await f(nil))\".uppercased() }\n"
          "print(await g())\n" },
    { .name = "try with a mark in the middle of an expression", .src =
          "func f() throws -> Int { 3 }\n"
          "func g() throws -> Int { return 1 + \"\\(try f())x\".count }\n"
          "print(try g())\n" },
    { .name = "conditional code", .src =
          "func f() -> String {\n"
          "#if os(macOS)\n"
          "    return \"mac\\(1)\"\n"
          "#else\n"
          "    return \"other\\(2)\"\n"
          "#endif\n"
          "}\n"
          "print(f())\n" },
    { .name = "multi-line with blank lines, tabs and quotes", .src =
          "let n = 1\n"
          "let s: String = \"\"\"\n"
          "	tab \\(n)\n"
          "\n"
          "	  two \"\" \" \\\"\"\" \\(n)\\t|\n"
          "	\\(n)\n"
          "	\n"
          "	\"\"\"\n"
          "print(s, s.count)\n",
      .mode = 56 },
    { .name = "carriage returns in the source", .src =
          "let n = 1; let s: String = \"a\\r\\n\\(n)\\r\\n\"; print(s.utf8.count, s.count)\n" },
    { .name = "strings in patterns of access", .src =
          "struct S { var d: [String: Int] = [\"k1\": 5]; func at(_ n: Int) -> Int? { d[\"k\\(n)\" as String] }; mutating func set(_ n: Int) { d[\"k\\(n)\" as String] = n } }\n"
          "var s = S(); s.set(2); print(s.at(1)!, s.at(2)!, s.at(3) == nil)\n" },
    { .name = "async let variables stay", .src =
          "func f(_ n: Int) async -> Int { n }\n"
          "func g() async { async let a = f(1); let s: String = \"v\\(await a)\"; print(s); let b = \"x\"; print(\"b\\(b)\" as String) }\n"
          "await g()\n",
      .refuse = "cannot capture an `async let`",
      .run_refused = true },
    { .name = "recursion and generics in the string", .src =
          "indirect enum Tree: CustomStringConvertible { case leaf(Int), node(Tree, Tree)\n"
          "    var description: String { switch self { case .leaf(let n): return \"\\(n)\"; case let .node(l, r): return \"(\\(l) \\(r))\" } } }\n"
          "print(Tree.node(.leaf(1), .node(.leaf(2), .leaf(3))))\n" },
    { .name = "throwing closure value", .src =
          "let f: (Int) throws -> String = { (n: Int) throws -> String in return \"n\\(try g(n))\" }\n"
          "func g(_ n: Int) throws -> Int { n + 1 }\n"
          "print(try f(1))\n" },
    { .name = "escapes next to raw delimiters", .src =
          "let n = 3\n"
          "let s: String = #\"a\\#u{41}\\#t\\#(n)\"b\" \\\\ \\n \"#, t: String = #\"\"\\#(n)\"\"#\n"
          "print(s, t)\n" },
    { .name = "strings in closures that a builder may take", .src =
          "@resultBuilder struct B { static func buildBlock(_ p: String...) -> String { p.joined(separator: \"+\") } }\n"
          "func b(@B _ f: () -> String) { print(f()) }\n"
          "let n = 1\n"
          "b { \"a\\(n)\"; \"b\" }\n"
          "let c: () -> String = { () -> String in \"c\\(n)\" }\n"
          "print(c())\n",
      .refuse = "needs type",
      .run_refused = true },
    { .name = "noncopyable and consumed values", .src =
          "struct N: ~Copyable { let n: Int }\n"
          "func f(_ v: borrowing N) -> String { return \"n\\(v.n)\" }\n"
          "func g(_ v: consuming N) -> String { return \"g\\(v.n)\" }\n"
          "print(f(N(n: 1)), g(N(n: 2)))\n" },
    { .name = "weak, unowned and captured self", .src =
          "final class C { let n = 3; lazy var f: () -> String = { [unowned self] in return \"f\\(self.n)\" as String }; func g() -> () -> String { { [weak self] () -> String in return \"g\\(self?.n ?? 0)\" } }; deinit { print(\"free\") } }\n"
          "do { let c = C(); print(c.f(), c.g()()) }\n",
      .opt = true },
};

static const DsCase k_value_cases[] = {
    { .name = "value of a string", .src =
          "var s = \"\", n = 2\n"
          "s = \"a\\(n)\"\nprint(s)\n"
          "s = \"\\(n)\\(s)\\u{e9}\\n\"\nprint(s, s.utf8.count)\n"
          "func f(_ x: Int) -> String? { return \"<\\(x)>\" }\nprint(f(3)!)\n",
      .has = { "literalCapacity: 3, interpolationCount: 2" }, .hasnt = { "\\(" }, .opt = true },
    { .name = "value with try and await", .src =
          "enum E: Error { case big }\n"
          "func t(_ x: Int) throws(E) -> Int { print(\"t\", x); if x > 2 { throw .big }; return x }\n"
          "func w(_ x: Int) async -> Int { await Task.yield(); return x * 10 }\n"
          "func a(_ x: Int) throws(E) -> String { return \"\\(try t(x)),\\(try t(x + 1))\" }\n"
          "func b(_ x: Int) async throws -> String { async let y = w(x); return \"\\(try t(x))-\\(await w(x))-\\(await y)\" }\n"
          "for i in 1...3 { do { print(try a(i)) } catch { switch error { case .big: print(\"big\") } } }\n"
          "print(try await b(1)); print((try? await b(7)) ?? \"none\")\n",
      .hasnt = { "\\(" } },
    { .name = "value in an initializer", .src =
          "struct S { let a: String, b: Int, c: String\n"
          "    init(_ n: Int) { b = n; a = \"b is \\(b)\"; c = \"\\(a), \\(a.count)\" } }\n"
          "class C { let n: Int; let t: String; init(n: Int) { self.n = n; self.t = \"t\\(self.n)\" } }\n"
          "print(S(4), C(n: 5).t)\n",
      .hasnt = { "\\(" } },
    { .name = "value in a closure with $0", .src =
          "let f: (Int, Int) -> String = { return \"\\($0)+\\($1)=\\($0 + $1)\" }\n"
          "print(f(1, 2), [3, 4].map { return \"n\\($0)\" })\n",
      .hasnt = { "\\(" } },
    { .name = "value of another type", .src =
          "struct L: ExpressibleByStringInterpolation { var parts: [String]\n"
          "    struct StringInterpolation: StringInterpolationProtocol { var parts: [String]\n"
          "        init(literalCapacity: Int, interpolationCount: Int) { parts = [String(literalCapacity), String(interpolationCount)] }\n"
          "        mutating func appendLiteral(_ s: String) { parts.append(s) }\n"
          "        mutating func appendInterpolation(_ x: Int, pad: Int = 0) { parts.append(String(repeating: \" \", count: pad) + String(x)) }\n"
          "        mutating func appendInterpolation() { parts.append(\"nothing\") } }\n"
          "    init(stringLiteral s: String) { parts = [s] }\n"
          "    init(stringInterpolation i: StringInterpolation) { parts = i.parts } }\n"
          "var l: L = \"x\"\nl = \"a\\(1)b\\(2, pad: 3)\\()\" as L\nprint(l.parts)\n",
      .has = { "L.StringInterpolation(literalCapacity: 2, interpolationCount: 3)" }, },
    { .name = "value nested in a value", .src =
          "var s = \"\", o: Int? = 4\nfunc id(_ s: String) -> String { return s }\n"
          "func g() -> String { return id(\"x\") }\n"
          "s = \"\\(o.map { x -> String in return \"in\\(x)\" } ?? \"none\")!\"\nprint(s, g())\n",
      .hasnt = { "\\(" } },
};

int main(int argc, char **argv) {
    int failed = ds_run_cases("interp", k_string_cases, DS_COUNT(k_string_cases), strings, argc, argv);
    return ds_run_cases("value", k_value_cases, DS_COUNT(k_value_cases), string_values, argc, argv) || failed;
}
