/* Observers and lazy properties: every program runs before and after the pass, compiled by the reference compiler. */

#include "desugar_harness.h"

/* The files alone do not say that a class of another module has no coding. */
static bool (*g_files_say)(void *ctx, const AstDecl *type, bool *known);

static bool codable_or_object(void *ctx, const AstDecl *type, bool *known) {
    for (uint32_t i = 0; type->kind == DECL_CLASS && i < type->as.type_decl.inherit_count; i++) {
        const AstType *t = type->as.type_decl.inherits[i];
        if (t->kind == TYPE_NAMED && sv_eq_cstr(t->as.named.name.name, "NSObject")) {
            *known = true;
            return false;
        }
    }
    return g_files_say(ctx, type, known);
}

static bool accessors(DsCtx *c, SourceFile *sf) {
    DsFacts with_object = *c->facts;
    const DsFacts *files = c->facts;
    g_files_say = files->is_codable;
    with_object.is_codable = codable_or_object;
    c->facts = &with_object;
    bool ok = ds_observers_and_lazy(c, sf);
    c->facts = files;
    return ok;
}

static const DsCase k_accessor_cases[] = {
    { .name = "both observers", .src =
          "struct S {\n"
          "    var x: Int = 1 {\n"
          "        willSet { print(\"will\", x, newValue) }\n"
          "        didSet { print(\"did\", oldValue, x) }\n"
          "    }\n"
          "}\n"
          "var s = S()\n"
          "s.x = 2\n"
          "s.x += 5\n"
          "print(s.x, S(x: 9).x, S().x)\n",
      .has = { "@storageRestrictions", "private var", "let oldValue: Int" },
      .hasnt = { "willSet", "didSet" },
      .mode = 56,
      .opt = true },
    { .name = "simple didSet changes in place", .src =
          "final class Box { var items: [Int] = [1, 2, 3] { didSet { print(\"did\", items.count) } } }\n"
          "let b = Box()\n"
          "b.items.append(4)\n"
          "b.items[0] = 9\n"
          "b.items = []\n"
          "print(b.items)\n",
      .has = { "_modify", "yield &self." },
      .hasnt = { "let oldValue" },
      .mode = 56,
      .opt = true },
    { .name = "old value read only when used", .src =
          "final class Tracker {\n"
          "    var n: Int = 0 { didSet { print(\"n\", n) } }\n"
          "    var m: Int = 0 { didSet { print(\"m\", oldValue, m) } }\n"
          "    var k: Int = 0 { didSet(before) { print(\"k\", k) } }\n"
          "    var j: Int = 0 { didSet(before) { print(\"j\", before, j) } }\n"
          "}\n"
          "let t = Tracker()\n"
          "t.n = 1; t.m = 2; t.k = 3; t.j = 4; t.n += 1; t.m += 1; t.k += 1; t.j += 1\n"
          "print(t.n, t.m, t.k, t.j)\n",
      .has = { "let before: Int" },
      .opt = true },
    { .name = "old value of a class instance keeps it alive", .src =
          "final class Token { let id: Int; init(_ id: Int) { self.id = id }; deinit { print(\"gone\", id) } }\n"
          "final class Holder {\n"
          "    var a: Token? = Token(1) { didSet { print(\"a set\") } }\n"
          "    var b: Token? = Token(2) { didSet { print(\"b set\", oldValue?.id ?? 0) } }\n"
          "    var c: Token? = Token(3) { willSet { print(\"c will\", newValue == nil) } }\n"
          "}\n"
          "let h = Holder()\n"
          "h.a = nil\n"
          "print(\"-\")\n"
          "h.b = nil\n"
          "print(\"-\")\n"
          "h.c = nil\n"
          "print(\"end\")\n",
      .opt = true },
    { .name = "not called in init", .src =
          "class C {\n"
          "    var x: Int { didSet { print(\"did\", x) } }\n"
          "    var y: Int = 5 { willSet { print(\"will\", newValue) } }\n"
          "    init(_ v: Int) {\n"
          "        x = v\n"
          "        self.x += 1\n"
          "        y = v * 2\n"
          "        bump(&x)\n"
          "        change()\n"
          "        let f = { self.x = 100 }\n"
          "        f()\n"
          "        func local() { y = 7 }\n"
          "        local()\n"
          "    }\n"
          "    convenience init() { self.init(1); x = 50; print(\"convenience\", x) }\n"
          "    func change() { x = 10 }\n"
          "    deinit { x = 0; print(\"deinit\", x) }\n"
          "}\n"
          "func bump(_ v: inout Int) { v += 1 }\n"
          "do { let c = C(3); print(c.x, c.y) }\n"
          "do { let c = C(); c.x = 4 }\n",
      .mode = 56,
      .opt = true },
    { .name = "other instance in init", .src =
          "final class N {\n"
          "    var v: Int = 0 { didSet { print(\"did\", v) } }\n"
          "    init(_ o: N?) { v = 1; o?.v = 5; if let o { o.v += 1 } }\n"
          "}\n"
          "let a = N(nil), b = N(a)\n"
          "print(a.v, b.v)\n" },
    { .name = "defer in an init", .src =
          "struct S {\n"
          "    var x: Int { didSet { print(\"did\", x) } }\n"
          "    init() { x = 1; defer { x = 2; print(\"deferred\", x) }; x = 3 }\n"
          "}\n"
          "print(S().x)\n",
      .mode = 56 },
    { .name = "own property in its observer", .src =
          "struct Clamp {\n"
          "    static let limit = 10\n"
          "    var v: Int = 0 { didSet { if v > Clamp.limit { v = Clamp.limit }; self.v += 0; print(\"v\", oldValue, v) } }\n"
          "    var w: Int = 0 { willSet { print(\"w\", w, newValue) } didSet { w = min(w, 3) } }\n"
          "}\n"
          "var c = Clamp()\n"
          "c.v = 50\n"
          "c.v -= 4\n"
          "c.w = 8\n"
          "print(c.v, c.w)\n",
      .mode = 56,
      .opt = true },
    { .name = "own property through a closure or another instance", .src =
          "final class D {\n"
          "    var depth: Int = 0 { didSet { if depth < 3 { let up = { self.depth += 1 }; up() }; print(\"d\", depth) } }\n"
          "    var twin: D?\n"
          "    var v: Int = 0 { didSet { print(\"v\", v); if let twin, twin.v != v { twin.v = v } } }\n"
          "}\n"
          "let d = D(), e = D()\n"
          "d.depth = 1\n"
          "d.twin = e; e.twin = d\n"
          "d.v = 4\n"
          "print(d.depth, e.v)\n" },
    { .name = "names that hide the property", .src =
          "struct S {\n"
          "    var x: Int = 0 { didSet { let x = 5; print(x, self.x); if x > 2 { let y = x; print(y) } } }\n"
          "    var y: Int = 0 { didSet { for y in 0..<2 { print(y) }; print(y) } }\n"
          "    var z: Int? = nil { didSet { if let z { print(\"z\", z) }; guard let z else { print(\"none\"); return }; print(z + 1) } }\n"
          "}\n"
          "var s = S()\n"
          "s.x = 1; s.y = 7; s.z = 3; s.z = nil\n" },
    { .name = "return leaves only the observer", .src =
          "nonisolated(unsafe) var log: [String] = []\n"
          "struct S {\n"
          "    var x: Int = 0 {\n"
          "        willSet { if newValue == 1 { return }; log.append(\"will \\(newValue)\") }\n"
          "        didSet {\n"
          "            for i in 0..<3 { if i == x { return note(\"found\") } }\n"
          "            defer { log.append(\"deferred\") }\n"
          "            guard x != 5 else { return }\n"
          "            log.append(\"did\")\n"
          "        }\n"
          "    }\n"
          "    func note(_ s: String) { log.append(s) }\n"
          "}\n"
          "var s = S()\n"
          "s.x = 1; s.x = 5; s.x = 6\n"
          "print(log, s.x)\n",
      .mode = 56,
      .opt = true },
    { .name = "return inside closures stays", .src =
          "final class S { var x: Int = 0 { didSet { let f = { () -> Int in return self.x + 1 }; func g() -> Int { return 2 }; print(f(), g()) } } }\n"
          "let s = S(); s.x = 4\n" },
    { .name = "parameter names", .src =
          "struct S {\n"
          "    var x: Int = 0 { willSet(next) { print(next, x) } didSet(last) { print(last, x) } }\n"
          "    var y: Int = 0 { willSet(oldValue) { print(oldValue) } didSet(newValue) { print(newValue) } }\n"
          "}\n"
          "var s = S(); s.x = 3; s.y = 4\n" },
    { .name = "body declares the parameter name again", .src =
          "struct S { var x: Int = 0 { willSet { let newValue = newValue * 2; print(newValue) } didSet { let old = oldValue; let oldValue = \"s\"; print(old, oldValue) } } }\n"
          "var s = S(); s.x = 3; s.x = 4\n" },
    { .name = "override", .src =
          "class A { var x: Int = 1 { didSet { print(\"A did\", oldValue, x) } }; var y: Int { get { 7 } set { print(\"A set\", newValue) } } }\n"
          "class B: A {\n"
          "    override var x: Int { willSet { print(\"B will\", newValue) } didSet { print(\"B did\", oldValue, x) } }\n"
          "    override var y: Int { didSet { print(\"B y\", oldValue) } }\n"
          "    override init() { super.init(); x = 5 }\n"
          "}\n"
          "class C: B { override var x: Int { didSet { print(\"C did\", x) } } }\n"
          "let b = B()\n"
          "b.x = 2; b.y = 3; b.x += 1\n"
          "let a: A = C()\n"
          "a.x = 10\n"
          "a.y += 1\n",
      .has = { "super.x" },
      .mode = 56,
      .opt = true },
    { .name = "final and access levels", .src =
          "public class P {\n"
          "    public private(set) var a: Int = 0 { didSet { print(\"a\", a) } }\n"
          "    public final var b: Int = 0 { didSet { print(\"b\", b) } }\n"
          "    fileprivate var c: String = \"\" { willSet { print(\"c\", newValue) } }\n"
          "    @inline(never) public func go() { a += 1; b += 1; c += \"x\" }\n"
          "}\n"
          "let p = P(); p.go(); p.go(); print(p.a, p.b, p.c)\n" },
    { .name = "globals and statics", .src =
          "var g: Int = 1 { willSet { print(\"g will\", newValue) } didSet { print(\"g did\", oldValue, g) } }\n"
          "g = 5\n"
          "g += 1\n"
          "struct S { @MainActor static var shared: Int = 2 { didSet { print(\"shared\", shared) } }\n"
          "    nonisolated(unsafe) static var other: [Int] = [] { didSet { print(\"other\", oldValue.count, other.count); Self.count += 1 } }\n"
          "    nonisolated(unsafe) static var count = 0 }\n"
          "await MainActor.run { S.shared = 4; S.shared *= 2; print(S.shared) }\n"
          "S.other.append(1)\n"
          "S.other = [1, 2, 3]\n"
          "print(S.other, S.count, g)\n",
      .mode = 56 },
    { .name = "class static", .src =
          "class A { nonisolated(unsafe) class var made: Int { get { 1 } set { print(\"set\", newValue) } }\n"
          "    nonisolated(unsafe) static var n: Int = 0 { didSet { print(\"n\", n) } } }\n"
          "class B: A { override nonisolated(unsafe) class var made: Int { didSet { print(\"B\", oldValue) } } }\n"
          "B.made = 4; A.made = 5; B.n = 3; A.n += 1\n" },
    { .name = "locals", .src =
          "func f() -> Int {\n"
          "    var x: Int = 1 { willSet { print(\"will\", newValue) } didSet { print(\"did\", oldValue, x) } }\n"
          "    x = 2\n"
          "    x += 3\n"
          "    let add = { x += 10 }\n"
          "    add()\n"
          "    var q: Int? { didSet { print(\"q\", q ?? -1) } }\n"
          "    q = 4\n"
          "    if x > 3 { var x: String = \"a\" { didSet { print(x) } }; x += \"b\" }\n"
          "    switch x { case 15: var z: Int = 0 { didSet { print(\"z\", z) } }; z = 1; default: break }\n"
          "    return x\n"
          "}\n"
          "print(f())\n",
      .mode = 56,
      .opt = true },
    { .name = "inout access", .src =
          "func twice(_ v: inout Int) { print(\"in\", v); v *= 2; v += 1; print(\"out\") }\n"
          "struct S { var x: Int = 3 { didSet { print(\"x\", x) } }; var y: Int = 3 { willSet { print(\"y\", newValue) } }; var z: Int = 3 { didSet { print(\"z\", oldValue, z) } } }\n"
          "var s = S()\n"
          "twice(&s.x); twice(&s.y); twice(&s.z)\n"
          "var k = 8; swap(&s.x, &k); swap(&k, &s.y); swap(&s.z, &k)\n"
          "print(s.x, s.y, s.z, k)\n",
      .opt = true },
    { .name = "throwing inout access", .src =
          "struct E: Error { }\n"
          "func fail(_ v: inout [Int]) throws { v.append(1); throw E() }\n"
          "struct S { var x: [Int] = [] { didSet { print(\"x\", x) } }; var y: [Int] = [] { didSet { print(\"y\", oldValue, y) } }; var z: [Int] = [] { willSet { print(\"z\", newValue) } } }\n"
          "var s = S()\n"
          "try? fail(&s.x); try? fail(&s.y); try? fail(&s.z)\n"
          "print(s.x, s.y, s.z)\n",
      .opt = true },
    { .name = "nested values and mutating methods", .src =
          "struct In { var a = 1, b = 2; mutating func flip() { swap(&a, &b) } }\n"
          "struct Out { var i: In = In() { didSet { print(\"i\", i.a, i.b) } }; var j: In = In() { didSet { print(\"j\", oldValue.a, j.a) } } }\n"
          "var o = Out()\n"
          "o.i.a = 5; o.i.flip(); o.j.b = 8; o.j.flip(); o.i = In()\n"
          "print(o.i, o.j)\n" },
    { .name = "generics and where", .src =
          "struct Stack<Element> where Element: CustomStringConvertible {\n"
          "    var items: [Element] = [] { didSet { print(items.map(\\.description), oldValue.count) } }\n"
          "    var top: Element? { didSet { print(top?.description ?? \"none\") } }\n"
          "    init(top: Element?) { self.top = top }\n"
          "}\n"
          "extension Stack where Element == Int { mutating func addAll() { items.append(items.reduce(0, +)); top = items.last } }\n"
          "var s = Stack<Int>(top: 4)\n"
          "s.items = [1, 2]; s.addAll(); s.top = nil\n" },
    { .name = "nested types and extensions with inits", .src =
          "enum Space { struct S { struct In { var v: Int { didSet { print(\"v\", v) } } } } }\n"
          "extension Space.S.In { init(double: Int) { self.init(v: 0); v = double * 2; self.v += 1 } }\n"
          "extension Space.S.In { init?(text: String) { guard let v = Int(text) else { return nil }; self.v = v } }\n"
          "var a = Space.S.In(double: 4)\n"
          "a.v = 1\n"
          "print(a.v, Space.S.In(text: \"7\")!.v, Space.S.In(text: \"x\") as Any)\n" },
    { .name = "memberwise init", .src =
          "struct A { var a: Int { didSet { print(\"a\") } }; let b: String; var c: Int? { didSet { print(\"c\") } }; var d: Int = 4 { willSet { print(\"d\") } }; var e: Int! { didSet { print(\"e\") } } }\n"
          "let all = A(a: 1, b: \"x\", c: 2, d: 3, e: 5), few = A(a: 1, b: \"y\")\n"
          "print(all.a, all.b, all.c ?? 0, all.d, all.e ?? 0, few.c ?? 0, few.d, few.e ?? 0)\n"
          "struct P { private var hidden: Int = 1 { didSet { print(\"hidden\", hidden) } }; var open: Int; mutating func up() { hidden += 1 } }\n"
          "var p = P(open: 3); p.up(); print(p.open)\n"
          "struct D { var x: Int = 1 { didSet { } }; var y: Int? { didSet { } } }\n"
          "print(D().x, D().y as Any, D(y: 3).y as Any)\n",
      .mode = 56 },
    { .name = "weak and unowned", .src =
          "final class T { let n: Int; init(_ n: Int) { self.n = n }; deinit { print(\"free\", n) } }\n"
          "final class H {\n"
          "    weak var w: T? { didSet { print(\"w\", w?.n ?? -1, oldValue?.n ?? -1) } }\n"
          "    unowned var u: T { didSet { print(\"u\", u.n) } }\n"
          "    init(_ t: T) { u = t }\n"
          "}\n"
          "var t1: T? = T(1); let t2 = T(2)\n"
          "let h = H(t2)\n"
          "h.w = t1; h.w = t2; h.w = t1; t1 = nil\n"
          "print(h.w == nil); h.u = t2\n" },
    { .name = "actors and global actors", .src =
          "actor Counter { var n: Int = 0 { didSet { print(\"n\", oldValue, n) } }; func up() { n += 1 }; init(start: Int) { n = start } }\n"
          "@MainActor final class Model { var title: String = \"\" { didSet { print(\"title\", title) } }; nonisolated init() { } }\n"
          "let c = Counter(start: 5)\n"
          "await c.up()\n"
          "let m = Model(); m.title = \"a\"; m.title += \"b\"\n"
          "print(await c.n)\n" },
    { .name = "function types and tuples", .src =
          "struct S {\n"
          "    var f: (Int) -> Int = { $0 + 1 } { didSet { print(\"f\", f(1), oldValue(1)) } }\n"
          "    var t: (a: Int, b: String) = (1, \"x\") { didSet { print(\"t\", t.a, t.b, oldValue.b) } }\n"
          "    var d: [String: [Int]] = [:] { didSet { print(d.count) } }\n"
          "}\n"
          "var s = S(); s.f = { $0 * 10 }; s.t.a = 5; s.t = (2, \"z\"); s.d[\"a\", default: []].append(3)\n"
          "print(s.d)\n" },
    { .name = "in place keeps one copy", .src =
          "final class Ref { }\n"
          "struct Cow { var r = Ref(); mutating func unique() -> Bool { isKnownUniquelyReferenced(&r) } }\n"
          "final class H { var a: Cow = Cow() { didSet { _ = 0 } }; var b: Cow = Cow() { didSet { _ = oldValue } } }\n"
          "let h = H(); print(h.a.unique(), h.b.unique())\n",
      .opt = true },
    { .name = "names bound by patterns hide the property", .src =
          "enum E: @unchecked Sendable { case a(Int), b(String, Any) }\n"
          "struct S {\n"
          "    var x: Int = 0 { didSet {\n"
          "        if case let .a(x) = E.a(5) { print(\"a\", x) }\n"
          "        if case .b(let x, _) = E.b(\"s\", 1) { print(\"b\", x) }\n"
          "        if case let .b(_, x as Int) = E.b(\"s\", 7) { print(\"cast\", x) }\n"
          "        switch (1, 2) { case let (x, y) where x < y: print(\"t\", x) default: break }\n"
          "        do { throw E.a(3) } catch E.a(let x) { print(\"c\", x) } catch { print(x) }\n"
          "        while case let x? = Optional(4) { print(\"w\", x); break }\n"
          "        print(x)\n"
          "    } }\n"
          "}\n"
          "extension E: Error { }\n"
          "var s = S(); s.x = 1\n" },
    { .name = "protocol requirement and key path", .src =
          "protocol HasSize { var size: Int { get set } }\n"
          "struct A: HasSize { var size: Int = 0 { didSet { print(\"size\", size) } } }\n"
          "func grow<T: HasSize>(_ t: inout T) { t.size += 1; t[keyPath: \\.size] = 7 }\n"
          "var a = A(); grow(&a); a[keyPath: \\A.size] += 1; var e: any HasSize = a; e.size = 3; print(a.size, e.size)\n" },
    { .name = "equatable and hashable", .src =
          "struct A: Hashable { var x: Int = 0 { didSet { print(\"x\") } }; var y: String }\n"
          "var a = A(x: 1, y: \"s\"), b = a\n"
          "b.x = 2\n"
          "print(a == b, a == A(x: 1, y: \"s\"), Set([a, b, a]).count)\n" },
    { .name = "attributes stay", .src =
          "struct S {\n"
          "    @available(macOS 10.15, *) var a: Int = 0 { didSet { print(\"a\", a) } }\n"
          "    @available(*, deprecated, message: \"old\") var b: Int = 1 { didSet { print(\"b\", b) } }\n"
          "}\n"
          "var s = S(); s.a = 2; s.b = 3\n",
      .has = { "@available(*, deprecated, message: \"old\")" } },
    { .name = "conditional members", .src =
          "struct S {\n"
          "#if os(macOS)\n"
          "    var x: Int = 1 { didSet { print(\"mac\", x) } }\n"
          "#else\n"
          "    var x: Int = 2 { didSet { print(\"other\", x) } }\n"
          "#endif\n"
          "    init() { x = 4 }\n"
          "}\n"
          "var s = S(); s.x = 3\n",
      .hasnt = { "didSet" } },
    { .name = "lazy", .src =
          "func make(_ n: Int) -> Int { print(\"make\", n); return n }\n"
          "struct S { lazy var a: Int = make(1); var b = 2; lazy var c: Int = make(3) }\n"
          "var s = S()\n"
          "print(\"start\")\n"
          "print(s.a, s.a)\n"
          "s.c = 9\n"
          "print(s.c)\n"
          "s.a += 1\n"
          "print(s.a, s.b)\n",
      .has = { "mutating get" },
      .hasnt = { "lazy var" },
      .mode = 56,
      .opt = true },
    { .name = "lazy in a class", .src =
          "class C {\n"
          "    let n: Int\n"
          "    lazy var twice: Int = { print(\"computing\"); return n * 2 }()\n"
          "    lazy var me: () -> Int = { [unowned self] in self.n + 1 }\n"
          "    lazy var name: String = describe()\n"
          "    lazy var opt: Int? = { print(\"opt\"); return nil }()\n"
          "    init(_ n: Int) { self.n = n }\n"
          "    init(set n: Int) { self.n = n; twice = 5 }\n"
          "    func describe() -> String { \"C\\(n)\" }\n"
          "    deinit { print(\"deinit\") }\n"
          "}\n"
          "do {\n"
          "    let c = C(4)\n"
          "    print(c.twice, c.twice, c.me(), c.name, c.opt as Any, c.opt as Any)\n"
          "    c.opt = nil\n"
          "    print(c.opt as Any, C(set: 1).twice)\n"
          "}\n",
      .mode = 56,
      .opt = true },
    { .name = "lazy without a type", .src =
          "struct S { lazy var n = 5; lazy var a = [1, 2]; lazy var s = \"x\" }\n"
          "var s = S(); s.a.append(3); print(s.n, s.a, s.s)\n" },
    { .name = "lazy with observers", .src =
          "func make() -> Int { print(\"make\"); return 1 }\n"
          "struct S {\n"
          "    lazy var a: Int = make() { didSet { print(\"a\", a) } }\n"
          "    lazy var b: Int = make() { didSet { print(\"b\", oldValue, b) } }\n"
          "    lazy var c: Int = make() { willSet { print(\"c\", newValue) } }\n"
          "}\n"
          "var s = S()\n"
          "s.a = 2; s.b = 3; s.c = 4; s.a += 1; s.b += 1; s.c += 1\n"
          "print(s.a, s.b, s.c)\n",
      .opt = true },
    { .name = "lazy local", .src =
          "func f(_ on: Bool) { lazy var x: Int = { print(\"now\"); return 3 }(); print(\"before\"); if on { print(x, x) }; lazy var y: Int = x + 1; y += 1; print(y) }\n"
          "f(true); f(false)\n" },
    { .name = "lazy generic, final, private", .src =
          "final class Cache<K: Hashable, V> {\n"
          "    let make: (K) -> V\n"
          "    init(_ m: @escaping (K) -> V) { make = m }\n"
          "    private lazy var store: [K: V] = [:]\n"
          "    lazy private(set) var hits: Int = 0\n"
          "    subscript(k: K) -> V { if let v = store[k] { hits += 1; return v }; let v = make(k); store[k] = v; return v }\n"
          "}\n"
          "let c = Cache<String, Int> { print(\"m\", $0); return $0.count }\n"
          "print(c[\"ab\"], c[\"ab\"], c[\"abc\"], c.hits)\n" },
    { .name = "lazy unwrapped optional", .src =
          "final class V { lazy var a: Int! = { print(\"a\"); return 3 }(); lazy var b: String! = nil }\n"
          "let v = V(); print(v.a + 1, v.a!, v.b as Any); v.b = \"x\"; print(v.b!)\n" },
    { .name = "lazy main actor", .src =
          "@MainActor final class M { lazy var t: [Int] = { print(\"t\"); return [1] }(); func go() { t.append(2); print(t) } }\n"
          "M().go()\n" },
    { .name = "lazy in an extension of a protocol user", .src =
          "class Base { lazy var a: Int = 1; func show() { print(a) } }\n"
          "class Sub: Base { override func show() { a += 5; super.show() } }\n"
          "Sub().show()\n" },
    { .name = "shorthand getters", .src =
          "struct S { var n = 3; var twice: Int { n * 2 }; subscript(i: Int) -> Int { n + i }; subscript(s: String) -> Int { let k = s.count; return k + n }; static subscript(b: Bool) -> Int { 1 } }\n"
          "let s = S(); print(s.twice, s[2], s[\"ab\"], S[true])\n",
      .mode = 56 },
    { .name = "nothing to do", .src =
          "struct S { var a = 1; var b: Int { get { a } set { a = newValue } }; subscript(i: Int) -> Int { get { i } } }\n"
          "struct R { var s = 1; var m: Int { _read { yield s } _modify { yield &s } } }\n"
          "struct I { var a: Int; var b: Int { @storageRestrictions(initializes: a) init(v) { a = v } get { a } set { a = newValue } }; init(_ n: Int) { b = n } }\n"
          "var r = R(); r.m += 2; print(S().b, S()[4], r.m, I(3).b)\n",
      .untouched = true },
    { .name = "refuse a wrapped property", .src =
          "@propertyWrapper struct W { var wrappedValue: Int }\n"
          "struct S { @W var x: Int = 1 { didSet { print(x) } } }\n",
      .refuse = "property wrapper has to be expanded" },
    { .name = "refuse derived coding", .src =
          "struct S: Codable { var x: Int = 1 { didSet { print(x) } } }\n",
      .refuse = "derives its coding" },
    { .name = "refuse derived coding in an extension", .src =
          "protocol Saved: Codable { }\n"
          "struct S { var x: Int = 1 { didSet { print(x) } } }\n"
          "extension S: Saved { }\n",
      .refuse = "derives its coding" },
    { .name = "coding written by hand", .src =
          "struct S: Codable { var x: Int = 1 { didSet { print(x) } }\n"
          "    init() { }\n"
          "    init(from d: Decoder) throws { x = try d.singleValueContainer().decode(Int.self) }\n"
          "    func encode(to e: Encoder) throws { var c = e.singleValueContainer(); try c.encode(x) } }\n"
          "var s = S(); s.x = 2; print(s.x)\n" },
    { .name = "refuse a missing type", .src =
          "func pick() -> Int { 1 }\n"
          "func pick(_ a: Int = 0) -> Int { 2 }\n"
          "struct S { var x = pick() { didSet { print(x) } } }\n",
      .refuse = "needs the type",
      .skip_original = true },
    { .name = "refuse a condition that may hide the name", .src =
          "struct S { var x: Int = 1 { didSet {\n"
          "#if DEBUG\n"
          "    let x = 2\n"
          "#endif\n"
          "    print(x) } } }\n",
      .refuse = "cannot tell where" },
    { .name = "refuse an extension of an alias", .src =
          "struct S { var x: Int { didSet { print(x) } } }\n"
          "typealias T = S\n"
          "extension T { init(a: Int) { self.init(x: 0); x = a } }\n",
      .refuse = "this extension" },
    { .name = "everything together", .src =
          "@MainActor\n"
          "class Store<Item: Equatable> {\n"
          "    struct Page { var items: [Item] = [] { didSet { changes += 1; if items.count > 2 { items.removeFirst() } } }; var changes = 0 }\n"
          "    var page: Page = Page() { willSet { guard newValue.items != page.items else { return print(\"same\") }; print(\"change\") } didSet { print(oldValue.items.count, page.items.count) } }\n"
          "    private(set) lazy var first: Page = { print(\"lazy\"); return page }()\n"
          "    init(_ i: Item) { page.items.append(i); page.items.append(i) }\n"
          "    func add(_ i: Item) { page.items.append(i) }\n"
          "}\n"
          "@MainActor func run() { let s = Store(1); s.add(2); s.add(3); s.add(4); print(s.first.items, s.page.changes); let p = s.page; s.page = p }\n"
          "await run()\n",
      .mode = 56,
      .opt = true },
    { .name = "dynamic and observed by keys", .src =
          "import Foundation\n"
          "final class K: NSObject { @objc dynamic var x: Int = 0 { didSet { print(\"did\", oldValue, x) } }; @objc var y: String = \"\" { willSet { print(\"y\", newValue) } }; override init() { super.init(); x = 1 } }\n"
          "let k = K()\n"
          "let o = k.observe(\\.x, options: [.old, .new]) { _, c in print(\"kvo\", c.oldValue!, c.newValue!) }\n"
          "k.x = 5; k.setValue(7, forKey: \"x\"); k.setValue(\"s\", forKey: \"y\"); o.invalidate(); print(k.x)\n",
      .mode = 56 },
    { .name = "static in an extension and in a generic user", .src =
          "extension Int { nonisolated(unsafe) static var hits: Int = 0 { didSet { print(\"hits\", hits, self) } } }\n"
          "enum E { nonisolated(unsafe) static var names: [String] = [\"a\"] { willSet { print(names, newValue) } } }\n"
          "Int.hits += 2; E.names.append(\"b\")\n" },
    { .name = "global actor on one member", .src =
          "@globalActor actor Work { static let shared = Work() }\n"
          "final class C: Sendable { @Work var n: Int = 0 { didSet { print(\"n\", n) } }; @Work func up() { n += 1 }; init() { } }\n"
          "let c = C(); await c.up(); await c.up(); print(await c.n)\n" },
    { .name = "overriding in three generic levels", .src =
          "class A<T> { var v: T { didSet { print(\"A\", v) } }; init(_ v: T) { self.v = v } }\n"
          "class B<T: Equatable>: A<[T]> { override var v: [T] { willSet { print(\"B\", newValue == v) } }; override init(_ v: [T]) { super.init(v); self.v = v + v } }\n"
          "final class C: B<Int> { final override var v: [Int] { didSet { if v.count > 3 { v = [] } ; print(\"C\", oldValue.count, v.count) } } }\n"
          "let c = C([1]); c.v = [1, 2]; c.v.append(3); let b: B<Int> = c; b.v.removeAll()\n",
      .opt = true },
    { .name = "observer that sets another observed property", .src =
          "struct S { var a: Int = 0 { didSet { b = a * 2; self.c += 1 } }; var b: Int = 0 { didSet { print(\"b\", oldValue, b) } }; var c: Int = 0 { willSet { print(\"c\", newValue) } } }\n"
          "var s = S(); s.a = 2; s.a += 1; print(s.a, s.b, s.c)\n" },
    { .name = "init that assigns self, delegates and fails", .src =
          "struct S { var x: Int { didSet { print(\"did\", x) } }; let t: String\n"
          "    init(_ x: Int) { self.x = x; t = \"t\" }\n"
          "    init?(s: String) { guard let n = Int(s) else { return nil }; self.init(n); x += 1; self.x *= 2 }\n"
          "    init(copy: S) { self = copy; x = copy.x + 100 } }\n"
          "print(S(1).x, S(s: \"4\")!.x, S(s: \"q\") == nil, S(copy: S(3)).x)\n"
          "extension S: Equatable { }\n",
      .mode = 56,
      .opt = true },
    { .name = "local function parameters named like the property in init", .src =
          "final class C { var x: Int = 1 { didSet { print(\"did\", x) } }; var y: Int { didSet { print(\"y\", y) } }\n"
          "    init(x: Int) { y = x; self.x = x + 1; for y in 0..<1 { print(y) }; if let y = Optional(3) { print(y) }; y += 1; [1].forEach { y += $0 }; print(self.x, y) } }\n"
          "_ = C(x: 5)\n" },
    { .name = "lazy captures self and is reset", .src =
          "struct S { var n: Int; lazy var sum: Int = (0...n).reduce(0) { $0 + $1 }; lazy var text: String = { var s = \"\"; for i in 0..<n { s += \"\\(i)\" }; return s }(); lazy var pair: (Int, String) = (sum, text) }\n"
          "var s = S(n: 4); print(s.pair, s.sum); s.n = 2; print(s.sum, s.text); var t = s; t.sum = 0; print(s.sum, t.sum)\n",
      .opt = true },
    { .name = "lazy inout access", .src =
          "func bump(_ x: inout Int) { print(\"bump\", x); x += 1 }\n"
          "final class C { lazy var n: Int = { print(\"init n\"); return 4 }(); lazy var o: Int? = 3 }\n"
          "let c = C(); bump(&c.n); bump(&c.n); c.o! += 1; c.o?.negate(); print(c.n, c.o as Any)\n",
      .opt = true },
    { .name = "lazy override and subclass", .src =
          "class A { lazy var x: Int = 1; var y: Int { 5 } }\n"
          "class B: A { lazy var z: Int = x + y; override var y: Int { super.y * 2 } }\n"
          "let b = B(); b.x = 4; print(b.z, b.y)\n" },
    { .name = "throwing and async callers around observers", .src =
          "struct E: Error { }\n"
          "final class C { var x: Int = 0 { didSet { do { if x > 1 { throw E() }; print(\"ok\") } catch { print(\"caught\", error, oldValue) } } } }\n"
          "let c = C(); c.x = 1; c.x = 2\n" },
    { .name = "observers with labels and nested functions", .src =
          "struct S { var x: [Int] = [] { didSet {\n"
          "    func count(_ x: [Int]) -> Int { if x.isEmpty { return 0 }; return 1 + count(Array(x.dropFirst())) }\n"
          "    outer: for i in x { for j in oldValue where i == j { print(\"kept\", i); continue outer }; print(\"new\", i) }\n"
          "    print(count(x)); struct Local { var x = 1 }; print(Local().x)\n"
          "} } }\n"
          "var s = S(); s.x = [1]; s.x = [1, 2]\n" },
    { .name = "noncopyable owner", .src =
          "struct N: ~Copyable { var x: Int = 1 { didSet { print(\"x\", oldValue, x) } }; var l: Int { x + 1 }; init() { x = 5 }; deinit { print(\"gone\", x) } }\n"
          "do { var n = N(); n.x += 1; print(n.l) }\n" },
    { .name = "init only under a condition", .src =
          "struct S { var x: Int = 1 { didSet { print(\"x\", x) } }; let y: Int\n"
          "#if os(macOS)\n"
          "    init(q: Int) { y = q; x += q }\n"
          "#endif\n"
          "}\n"
          "var s = S(q: 3); s.x += 1\n" },
    { .name = "enum statics, tuples and closures as observed values", .src =
          "enum E { nonisolated(unsafe) static var f: () -> Int = { 1 } { didSet { print(oldValue(), f()) } }; nonisolated(unsafe) static var t: (Int, [Int]) = (1, []) { didSet { print(t.1.count) } } }\n"
          "E.f = { 2 }; E.t.1.append(4); E.t = (0, [1, 2])\n",
      .mode = 56 },
    { .name = "a type parameter of the owner in the observer", .src =
          "struct Box<T> { typealias Pair = (T, T); var p: Pair { willSet { print(newValue) } didSet { let _: T = p.0; print(T.self) } }; struct In { var q: T? { didSet { print(q as Any) } } } }\n"
          "var b = Box(p: (1, 2)); b.p.0 = 5; var i = Box<String>.In(); i.q = \"a\"; i = .init(q: \"z\"); print(i.q!)\n" },
    { .name = "observers that use defer, throw helpers and labels in switch", .src =
          "struct S { var x: Int = 0 { didSet { defer { print(\"end\") }; pick: switch x { case 1: break pick; case 2: do { return }; default: if x > 5 { x = 5; return }; print(\"d\", x) }; print(\"tail\") } } }\n"
          "var s = S(); for i in [1, 2, 3, 9] { s.x = i }; print(s.x)\n",
      .opt = true },
    { .name = "subscripts and members of observed values", .src =
          "final class C { var d: [String: Int] = [:] { didSet { print(d.sorted { $0.key < $1.key }.map(\\.value), oldValue.count) } }; var o: C? { didSet { print(o == nil) } } ; static func == (a: C, b: C) -> Bool { a === b } }\n"
          "let c = C(); c.d[\"a\"] = 1; c.d[\"b\", default: 5] += 1; c.d[\"a\"] = nil; c.o = C(); c.o?.d[\"k\"] = 2; c.o = nil\n" },
    { .name = "wrapped names and keywords", .src =
          "struct S { var `class`: Int = 1 { didSet { print(`class`, oldValue) } }; lazy var `default`: Int = `class` + 1; init() { `class` = 4 } }\n"
          "var s = S(); s.class = 7; print(s.default)\n" },
};

/* A coding that only another file shows. */
static bool check_coding_elsewhere(void) {
    static const char k_other[] = "protocol Saved: Codable { }\nprotocol Named { var name: String { get } }\n"
                                  "extension Late: Decodable { }\n";
    static const struct { const char *src, *why; } k_uses[] = {
        { "struct S: Saved { var x: Int = 1 { didSet { print(x) } } }\n", "derives its coding" },
        { "struct Late { var x: Int = 1 { didSet { print(x) } } }\n", "derives its coding" },
        { "struct S: Foreign { var x: Int = 1 { didSet { print(x) } } }\n", "not known whether" },
        { "struct S: Named { var name = \"\"; var x: Int = 1 { didSet { print(x) } } }\n", NULL },
        { "struct S: Equatable, Sendable { var x: Int = 1 { didSet { print(x) } } }\n", NULL },
        { "class A { }\nclass B: A { var x: Int = 1 { didSet { print(x) } } }\n", NULL },
    };
    bool all = true;
    for (uint32_t i = 0; i < DS_COUNT(k_uses); i++) {
        Arena arena;
        arena_init(&arena, 1 << 16);
        ParseResult pr;
        SourceFile *files[2];
        files[0] = parse_source_file(&arena, k_uses[i].src, (uint32_t)strlen(k_uses[i].src), &pr);
        files[1] = parse_source_file(&arena, k_other, (uint32_t)strlen(k_other), &pr);
        DsCtx c;
        ds_init(&c, &arena, ds_facts_from_files(&arena, files, 2));
        bool done = accessors(&c, files[0]);
        const char *why = c.refusal_count ? c.refusals[0].why : "nothing";
        bool ok = k_uses[i].why ? !done && strstr(why, k_uses[i].why) : done && c.rewrites == 1;
        if (!ok) printf("FAIL coding in another file: %s   refused: %s\n", k_uses[i].src, why);
        all &= ok;
        arena_free(&arena);
    }
    if (all) printf("ok   a coding that another file shows (%u)\n", DS_COUNT(k_uses));
    return all;
}

static const DsCase k_lazy_cases[] = {
    { .name = "lazy alone, observed ones stay", .mode = 56,
      .has = { "lazy_storage_$_a", "var b: Int = 2 {", "didSet" }, .hasnt = { "lazy var", "observed_storage_" },
      .src =
          "func make(_ n: Int) -> Int { print(\"make\", n); return n }\n"
          "struct S { lazy var a: Int = make(1); var b: Int = 2 { didSet { print(\"b\", oldValue, b) } }; init() { b = 5 } }\n"
          "var s = S(); s.b = 3; print(s.a, s.a); s.a = 9; print(s.a, s.b)\n"
    },
    { .name = "lazy alone, with observers", .has = { "lazy_storage_$_a" }, .hasnt = { "lazy var" },
      .src =
          "final class C { lazy var a: Int = 4 { didSet { print(\"did\", oldValue, a) } }; nonisolated(unsafe) static var n = 1 { willSet { print(\"n\", newValue) } } }\n"
          "let c = C(); c.a = 5; c.a += 1; C.n = 2; print(c.a, C.n)\n"
    },
    { .name = "lazy alone, in a type with a coding of its own",
      .src =
          "struct S: Codable { var n: Int; lazy var a: Int = n + 1; enum CodingKeys: String, CodingKey { case n }\n"
          "  init(n: Int) { self.n = n }\n"
          "  init(from d: any Decoder) throws { n = try d.container(keyedBy: CodingKeys.self).decode(Int.self, forKey: .n) }\n"
          "  func encode(to e: any Encoder) throws { var k = e.container(keyedBy: CodingKeys.self); try k.encode(n, forKey: .n) } }\n"
          "var s = S(n: 3); print(s.a)\n"
    },
    { .name = "lazy alone, local and a subscript",
      .src =
          "struct S { let l = [1, 2]; subscript(i: Int) -> Int { l[i] } }\n"
          "func f() { lazy var x: Int = { print(\"now\"); return 3 }(); print(\"before\"); print(x, S()[1]) }\n"
          "f()\n"
    },
};

int main(int argc, char **argv) {
    bool ok = check_coding_elsewhere();
    ok &= ds_run_cases("lazy", k_lazy_cases, DS_COUNT(k_lazy_cases), ds_lazy, argc, argv) == 0;
    return ds_run_cases("accessor", k_accessor_cases, DS_COUNT(k_accessor_cases), accessors, argc, argv) || !ok;
}
