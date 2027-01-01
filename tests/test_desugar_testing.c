/* Tests of the testing library's macros. The reference compiler expands the same programs and prints the expansions
 * (-dump-macro-expansions); both sets have to be equal, positions in the file included. Then programs with tests that
 * pass and tests that fail run before and after the pass and have to report the same. */

#include "desugar_macro_fixtures.h"
#include "macro_expand.h"

typedef struct Case {
    const char *name;
    const char *src;
    const char *refuse;     /* a part of the reason, if it has to be refused; it is not compared then */
} Case;

static const Case k_cases[] = {
    { "conditions",
        "import Testing\n"
        "import Foundation\n"
        "struct P { var n = 1; var o: Int?; var s = \"a\"; var l = [1, 2]; var q: Q? = Q(); var f: (Int) -> Bool = { $0 == 1 }\n"
        "  func has(_ x: Int, and y: Int = 0) -> Bool { x == n }; func thr() throws -> Bool { true }; func asy() async -> Bool { true }\n"
        "  mutating func mut(_ x: Int) -> Bool { n = x; return true }; static func st(_ x: Int) -> Bool { true }; subscript(i: Int) -> Bool { true }\n"
        "  func io(_ x: inout Int) -> Bool { true }; func clos(_ c: () -> Bool) -> Bool { c() }; func opt() -> Int? { 1 }; var b: Bool { true }; func gen<T>(_ t: T.Type) -> Bool { true } \n"
        "  func vari(_ x: Int...) -> Bool { true } }\n"
        "struct Q { var b = true; var z = 1; func h(_ x: Int) -> Bool { true }; func o() -> Int? { 1 } }\n"
        "enum E: Error { case a }\n"
        "func free(_ x: Int, y: Int) -> Bool { true }\n"
        "func boom() throws { throw E.a }\n"
        "class K { var b = true; func me() -> Bool { true } }\n"
        "infix operator <+>: ComparisonPrecedence\n"
        "func <+> (a: Int, b: Int) -> Bool { true }\n"
        "@MainActor func probe(any: Any, k: K?) async throws {\n"
        "  var p = P(); var i = 1; let t = (1, true); let bb = true\n"
        "  /*01*/ #expect(bb)\n"
        "  /*02*/ #expect(p.b)\n"
        "  /*03*/ #expect(!p.b)\n"
        "  /*04*/ #expect(!(p.n == 1))\n"
        "  /*05*/ #expect((p.n == 1))\n"
        "  /*06*/ #expect(p.q?.b == true)\n"
        "  /*07*/ #expect(p.q!.b)\n"
        "  /*08*/ #expect(p.has(1, and: 2))\n"
        "  /*10*/ #expect(p.io(&i))\n"
        "  /*11*/ #expect(P.st(1))\n"
        "  /*12*/ #expect(free(1, y: 2))\n"
        "  /*13*/ #expect(p.f(1))\n"
        "  /*14*/ #expect(p[0])\n"
        "  /*15*/ #expect(p.l.contains { $0 == 1 })\n"
        "  /*16*/ #expect(p.l.contains(where: { $0 == 1 }))\n"
        "  /*17*/ #expect(p.clos { true })\n"
        "  /*18*/ #expect(any is Int)\n"
        "  /*19*/ #expect((any as? Int) != nil)\n"
        "  /*20*/ #expect(any as? Int == 1)\n"
        "  /*21*/ #expect(try p.thr())\n"
        "  /*22*/ #expect(try p.thr() == true)\n"
        "  /*23*/ #expect(await p.asy())\n"
        "  /*24*/ #expect(p.n < 2 || p.n > 3 && bb)\n"
        "  /*25*/ #expect(p.n == 1 ? true : false)\n"
        "  /*26*/ #expect(p.n <+> 2)\n"
        "  /*27*/ #expect(t.1)\n"
        "  /*28*/ #expect(p.gen(Int.self))\n"
        "  /*29*/ #expect(p.vari(1, 2, 3))\n"
        "  /*30*/ #expect(p.l.isEmpty == false)\n"
        "  /*31*/ #expect(p.l == [1, 2])\n"
        "  /*32*/ #expect(p.s == \"a\\(p.n)b\")\n"
        "  /*33*/ #expect(p.s   ==\n"
        "      \"a\" /* c */ , \"x\")\n"
        "  /*34*/ #expect(k?.b == true, \"m\\(1)\", sourceLocation: SourceLocation(fileID: \"a/b\", filePath: \"c\", line: 1, column: 1))\n"
        "  /*35*/ #expect(Bool(true))\n"
        "  /*36*/ #expect(false == p.b, Comment(\"x\"))\n"
        "  /*37*/ #expect({ true }())\n"
        "  /*38*/ #expect(k != nil && k!.b)\n"
        "  /*39*/ #expect([1, 2].contains(p.n))\n"
        "  /*40*/ #expect(p.n is Int == false)\n"
        "  /*41*/ #expect(p.s.hasPrefix(\"a\"), \"one\", )\n"
        "  /*42*/ #expect(K.self == K.self)\n"
        "  /*43*/ #expect(.init(1) == p.n)\n"
        "  /*44*/ #expect(-p.n == -1)\n"
        "  /*45*/ #expect(p.s.count == 1 && p.s.lowercased().hasSuffix(\"a\"))\n"
        "  /*46*/ #expect(1...3 ~= p.n)\n"
        "  /*47*/ #expect(k === k)\n"
        "  /*49*/ #expect(true as Bool)\n"
        "  /*50*/ #expect(p.q?.h(1) == true)\n"
        "  /*51*/ #expect(Swift.max(1, 2) == 2)\n"
        "  /*52*/ #expect(\\P.n == \\P.n)\n"
        "  let r1 = try #require(p.o)\n"
        "  let r2 = try #require(p.q?.o())\n"
        "  let r3 = try #require(any as? Int)\n"
        "  let r4 = try #require(p.opt(), \"msg\")\n"
        "  let r5 = try #require(k)\n"
        "  let r6 = try #require(URL(string: \"a\"))\n"
        "  let r7 = try #require(p.l.first { $0 > 0 })\n"
        "  let r8 = try await #require(try await fut())\n"
        "  let r9 = try #require(p.l.first as Int?)\n"
        "  let r10 = try #require(p.q as Q?).b\n"
        "  try #require(bb)\n"
        "  try #require(p.b == true, \"u\")\n"
        "  try #require(!p.l.isEmpty)\n"
        "  try #require(any is Int)\n"
        "  #expect(throws: E.self) { try boom() }\n"
        "  #expect(throws: E.a, \"c\") { try boom() }\n"
        "  #expect(throws: Never.self) { try p.thr() }\n"
        "  #expect(throws: (any Error).self, \"x\\(1)\", performing: { try boom() })\n"
        "  let e1 = #expect(throws: E.self) { try boom() }\n"
        "  let e2 = try #require(throws: E.self) { try boom() }\n"
        "  await #expect(throws: E.a) { try await fut() }\n"
        "  #expect { try boom() } throws: { e in e is E }\n"
        "  _ = (r1, r2, r3, r4, r5, r6, r7, r8, r9, r10, e1, e2)\n"
        "}\n"
        "func fut() async throws -> Int? { 1 }\n"
        "extension Int { var isPositive: Bool { self > 0 } }\n", NULL },
    { "conditions: comments, literals, optional chains",
        "import Testing\n"
        "struct P { var n = 1; var o: Int?; var s = \"a\"; var l = [1, 2]; var q: Q? = Q(); var t = (a: 1, b: true)\n"
        "  func has(_ x: Int, and y: Int = 0) -> Bool { x == n }; func thr() throws -> Bool { true }; func asy() async -> Bool { true }\n"
        "  func clos(_ c: () throws -> Bool) -> Bool { true }; func two(_ x: Int, _ c: () -> Bool, d: () -> Int) -> Bool { c() }; var b: Bool { true }; func gen<T>(_ t: T) -> Bool { true }\n"
        "  func io(_ x: inout Int, _ y: Int) -> Bool { true } }\n"
        "struct Q { var b = true; var z: Int? = 1; func h(_ x: Int) -> Bool { true }; func o() -> Int? { 1 }; var r: R? = nil }\n"
        "struct R { var w: Int?; func u() -> Int? { 1 } }\n"
        "enum E: Error, Equatable { case a, b(Int) }\n"
        "func boom() throws { throw E.a }\n"
        "func free<T>(_ x: T) -> Bool { true }\n"
        "class Base { func m() -> Bool { true } ; var v: Bool { true } }\n"
        "class K: Base { var b = true; override func m() -> Bool { #expect(self.b); #expect(b); #expect(self.x(1)); #expect(x(1)); return true }; func x(_ i: Int) -> Bool { true } }\n"
        "@MainActor func probe(any: Any, k: K?) async throws {\n"
        "  let p = P(); var i = 1; let bb = true; let msg: Comment? = \"m\"\n"
        "  // line one\n"
        "  // line two\n"
        "  #expect(bb)\n"
        "  // far\n"
        "\n"
        "  // near\n"
        "  #expect(bb)\n"
        "  /// doc\n"
        "  #expect(bb) // trailing\n"
        "  /* a */ /* b */ #expect(bb)\n"
        "  /** db */\n"
        "  #expect(bb)\n"
        "  // before try\n"
        "  try #require(bb)\n"
        "  // before let\n"
        "  let c1 = try #require(p.o)\n"
        "  #expect(p.has(\n"
        "    1 // one\n"
        "    , and: 2))\n"
        "  #expect(p.l == [\n"
        "    1,\n"
        "    2\n"
        "  ])\n"
        "  #expect(p.s == \"\"\"\n"
        "    multi\n"
        "    \"\"\")\n"
        "  #expect(p.s == \"q\\\"uo\\\\te\")\n"
        "  #expect(p.s == #\"raw\"#)\n"
        "  #expect(\"a\\nb\" == p.s)\n"
        "  try #expect(p.thr())\n"
        "  try #require(p.thr() == true)\n"
        "  await #expect(p.asy())\n"
        "  #expect(p.clos { try p.thr() })\n"
        "  #expect(p.clos({ try p.thr() }))\n"
        "  #expect((try? p.thr()) == true)\n"
        "  #expect(try! p.thr())\n"
        "  #expect(p.two(1) { true } d: { 2 })\n"
        "  #expect(p.two(1, { true }) { 2 })\n"
        "  #expect(p.two(1, { true }, d: { 2 }))\n"
        "  #expect(!(!bb))\n"
        "  #expect(!bb)\n"
        "  #expect(((bb)))\n"
        "  #expect(!(p.has(1)))\n"
        "  #expect(!p.has(1), msg)\n"
        "  #expect(p.q?.h(1) ?? false)\n"
        "  #expect(p.q!.h(1))\n"
        "  #expect(p.t.b)\n"
        "  #expect(free(1))\n"
        "  #expect(p.gen(1 as Int))\n"
        "  #expect(p.gen((1, 2)))\n"
        "  #expect(p.gen(!bb))\n"
        "  #expect(p.gen(nil as Int?))\n"
        "  #expect(p.io(&i, 2))\n"
        "  #expect(#line > 1)\n"
        "  #expect([1].isEmpty)\n"
        "  #expect(\"abc\".isEmpty)\n"
        "  #expect(\"abc\".hasPrefix(\"a\"))\n"
        "  #expect([1: 2].isEmpty)\n"
        "  #expect((1...3).contains(2))\n"
        "  #expect(P().b)\n"
        "  #expect(P().has(1))\n"
        "  #expect(P(n: 1).l.contains(1))\n"
        "  #expect(p.l[0] > 0)\n"
        "  #expect(p.l.sorted().first == 1)\n"
        "  #expect(p.l.count.isMultiple(of: 2))\n"
        "  #expect(p.n == 1, \"a\", sourceLocation: #_sourceLocation)\n"
        "  #expect(p.n == -1)\n"
        "  #expect(p.n is Int)\n"
        "  #expect(!(p.n is Int))\n"
        "  #expect(1 < 2, \"\"\"\n"
        "    multi\n"
        "    \"\"\")\n"
        "  #expect(1 < 2, msg)\n"
        "  #expect(1 < 2, \"\\(p.n)\")\n"
        "  let c2 = try #require(p.q?.z)\n"
        "  let c3 = try #require(p.q?.r?.w)\n"
        "  let c4 = try #require(p.q?.r?.u(), \"m\")\n"
        "  let c5 = try #require(p.q?.o()?.description)\n"
        "  let c6 = try #require(p.q?.r).w\n"
        "  let c7 = try #require(Int(\"1\"))\n"
        "  let c8 = try #require(p.l.first)\n"
        "  let c9 = try #require(p.l.first(where: { $0 > 0 }))\n"
        "  let d1 = try #require(any as? [String: Any])\n"
        "  let d2 = try #require(any as? K, \"k\")\n"
        "  let d3 = try #require(p.o ?? p.q?.z)\n"
        "  let d4 = try #require([1: 2][1])\n"
        "  let d5 = try #require(p.q?.r == nil ? 1 : nil)\n"
        "  let d6 = try #require(bb ? p.o : nil)\n"
        "  let d7 = try await #require(p.asy() ? 1 : nil)\n"
        "  #expect(throws: E.b(1)) { try boom() }\n"
        "  try #require(throws: E.a) { try boom() }\n"
        "  #expect(throws: E.self, \"x\", sourceLocation: #_sourceLocation) { try boom() }\n"
        "  #expect(throws: E.self, performing: boom)\n"
        "  await #expect(throws: E.self) { try await Task.sleep(for: .seconds(1)) }\n"
        "  // cm\n"
        "  #expect(throws: E.self) {\n"
        "    let x = 1\n"
        "    // inner\n"
        "    try boom(); _ = x\n"
        "  }\n"
        "  _ = (c1, c2, c3, c4, c5, c6, c7, c8, c9, d1, d2, d3, d4, d5, d6, d7)\n"
        "}\n", NULL },
    { "conditions: marks around them, other callees",
        "import Testing\n"
        "struct P: Sendable { var n = 1; var b = true; var o: Int? = 1; var arr: [@Sendable (Int) -> Bool] = []; var fo: (@Sendable (Int) -> Bool)? = nil; static let shared = P(); func has(_ x: Int) -> Bool { true }; func oo() -> Int? { 1 }; func thr() throws -> Bool { true }; func asy() async -> Bool { true }; func aso() async -> Int? { 1 } \n"
        " func big(_ a: Int, _ b: Int, _ c: Int, _ d: Int, _ e: Int, _ f: Int, _ g: Int, _ h: Int, _ i: Int, _ j: Int, _ k: Int) -> Bool { true } }\n"
        "func w<T>(_ c: () async throws -> T) async throws -> T { try await c() }\n"
        "func ws<T>(_ c: () throws -> T) rethrows -> T { try c() }\n"
        "func gg<T>(_ t: T) -> Bool { true }\n"
        "func idb(_ x: Void) throws -> Int { 1 }\n"
        "struct G<T> { static var y: Bool { true }; static func z(_ x: Int) -> Bool { true }; init(_ t: T) {}; var ok: Bool { true } }\n"
        "@MainActor func probe(k: P?, any: Any) async throws {\n"
        "  let p = P()\n"
        "  /*A1*/ try await w { #expect(p.b) }\n"
        "  /*A2*/ try await w { try await w { #expect(p.has(1)) } }\n"
        "  _ = try idb(#expect(p.b))\n"
        "  /*A4*/ _ = try await (1, #expect(p.b))\n"
        "  do { // same line\n"
        "    #expect(p.b)\n"
        "  }\n"
        "  do { /* blk */ #expect(p.b) }\n"
        "  let u1 = try await #require(p.aso())\n"
        "  let u2 = try await #require(k).o\n"
        "  let u3 = try await #require(p.oo())\n"
        "  let u4 = try #require(p.oo()) + #require(p.oo())\n"
        "  #expect(G<Int>.y)\n"
        "  #expect(G<Int>.z(1))\n"
        "  #expect(G(1).ok)\n"
        "  #expect(p.arr[0](1))\n"
        "  #expect(p.fo!(1))\n"
        "  #expect(p.fo?(1) == nil)\n"
        "  #expect(.random())\n"
        "  #expect(!.random())\n"
        "  #expect(p.o! == 1)\n"
        "  #expect(p.has(1) ? true : false)\n"
        "  #expect(p.big(1,2,3,4,5,6,7,8,9,10,11))\n"
        "  #expect(p.has(p.has(2) ? 1 : 2))\n"
        "  #expect((p.b, p.b) == (true, true))\n"
        "  #expect(P.shared.b)\n"
        "  #expect(p.o.map { $0 > 1 } == false)\n"
        "  #expect(!p.b == false)\n"
        "  #expect(p.n + 1 == 2)\n"
        "  #expect(p.n == 1 as Int)\n"
        "  #expect(p.b as Bool)\n"
        "  #expect(any as! Bool)\n"
        "  #expect(p.has(/* in */ 1))\n"
        "  #expect(p.n /* l */ == /* r */ 1 /* e */)\n"
        "  #expect(/* st */ p.b)\n"
        "  #expect(p.b, /* cm */ \"x\" /* y */)\n"
        "  #expect(p\n"
        "    .has(1))\n"
        "  #expect(p.n\n"
        "    == 1)\n"
        "  #expect(\"a\" == \"b\")\n"
        "  #expect(1 == 1)\n"
        "  #expect(\"a\" is String)\n"
        "  #expect(\"é\\u{41}\" == \"\\(1)\")\n"
        "  #expect(p.n == 0b11)\n"
        "  #expect(1.5 == 1.5)\n"
        "  #expect(nil == p.o)\n"
        "  #expect(p.`b`)\n"
        "  #expect(p.`has`(1))\n"
        "  #expect(p.has( 1 ))\n"
        "  #expect(p.b == !p.b)\n"
        "  #expect(P.has(p)(1))\n"
        "  // a\n"
        "  /* b */\n"
        "  // c\n"
        "  #expect(p.b)\n"
        "  let y = #expect(throws: (any Error).self) { try p.thr() }\n"
        "  let v = await #expect(throws: (any Error).self) { try p.thr() }\n"
        "  try await #require(throws: (any Error).self) { try p.thr() }\n"
        "  try #expect(throws: (any Error).self) { try p.thr() }\n"
        "  #expect(throws: E.self) { () -> Int in 1 }\n"
        "  #expect(performing: { try p.thr() }, throws: { _ in true })\n"
        "  #expect(\"m\", performing: { try p.thr() }, throws: { _ in true })\n"
        "  #expect(\"m\") { try p.thr() } throws: { _ in true }\n"
        "  #expect(throws: P.err) { try p.thr() }\n"
        "  try #expect(p.b)\n"
        "  _ = (u1,u2,u3,u4,y,v)\n"
        "}\n"
        "enum E: Error, Equatable { case a }\n"
        "extension P { static var err: E { .a } }\n"
        "func inner() throws { func f() { #expect(P().b) }; try ws { if true { #expect(P().b) } } }\n", NULL },
    { "tests and suites",
        "import Testing\n"
        "import Foundation\n"
        "extension Tag { @Tag static var slow: Self }\n"
        "// c1\n"
        "@Suite struct A { init() async throws {}\n"
        "  @Test func sync() {}\n"
        "  @Test func thr() throws {}\n"
        "  @Test func asy() async {}\n"
        "  @Test static func stat() {}\n"
        "  @Test mutating func mut() {}\n"
        "  @Test(.disabled(\"x\")) func dis() async throws {}\n"
        "  @Test(\"dn\") func named() {}\n"
        "  @Test(arguments: [1, 2], [\"a\", \"b\"]) func two(_ x: Int, y z: String) {}\n"
        "  @Test(\"z\", .tags(.slow), .timeLimit(.minutes(1)), arguments: zip([1], [\"a\"])) func zipp(x: Int, y: String) async {}\n"
        "  @Test(arguments: [(1, 2)]) func tup(a: Int, b: Int) {}\n"
        "  @MainActor @Test func iso() {}\n"
        "  @Test @available(macOS 15, *) func avail() {}\n"
        "  // comment on test\n"
        "  @Test func `back tick`() {}\n"
        "  @Test private func priv() {}\n"
        "  @Test func ret() -> Int { 1 }\n"
        "  @Test(arguments: [[1]]) func arr(x: [Int], ) {}\n"
        "  @Test(arguments: [\"a\": 1]) func dict(k: String, v: Int) {}\n"
        "  @Test(arguments: [1, 2]) @MainActor func isoArg(x: Int?) {}\n"
        "  @Suite(\"in\") struct Inner { @Test func deep() {} }\n"
        "}\n"
        "struct Plain { @Test func p() {} }\n"
        "final class C { deinit {} ; @Test func inClass() {} }\n"
        "actor Ac { @Test func inActor() {} }\n"
        "@MainActor struct M { @Test func inMain() {} }\n"
        "@MainActor @Suite(.serialized, .tags(.slow)) struct M2 { let x: Int; init() { x = 1 }; @Test func t() {} }\n"
        "extension A { @Test func ext() throws {} }\n"
        "extension A.Inner { @Test func ext2() {} }\n"
        "@Suite final class CS { }\n"
        "enum NS { @Suite struct Nest { @Test func n() {} } }\n"
        "@Test(arguments: 1...3) func top(x: Int) throws {}\n"
        "/// doc for t\n"
        "@Test(.bug(\"http://a\"), .enabled(if: true)) func many() {}\n"
        "#if DEBUG\n"
        "@Test func inif() {}\n"
        "#endif\n", NULL },
    { "tests: parameters, places, availability",
        "import Testing\n"
        "@Suite struct A {\n"
        "  @Test func throwsTyped() throws(E) {}\n"
        "  @Test nonisolated func nonisol() {}\n"
        "  @Test nonisolated(nonsending) func nonsend() async {}\n"
        "  @Test @concurrent func conc() async {}\n"
        "  @Test static func sthr() async throws {}\n"
        "  @Test\n"
        "  // between\n"
        "  func multi() {\n"
        "  }\n"
        "  @Test func `func`() {}\n"
        "  /* blk */ @Test func blk() {}\n"
        "  // far\n"
        "\n"
        "  // near\n"
        "  @Test func nr() {}\n"
        "  let z = 1; @Test func semi() {}\n"
        "  @Test(\"a\", .serialized, arguments: [1, 2]) func disp(x: Int) {}\n"
        "  @Test(.enabled(if: true, \"why\")) func en() {}\n"
        "  @Test(#\"raw \"q\"\"#) func rawname() {}\n"
        "  @Test func `raw id with, stuff`() {}\n"
        "  @Test(arguments: [1], [2]) func pair(x: Int, y: Int) async {}\n"
        "  @Test(arguments: { [1] }()) func clos(x: Int) async {}\n"
        "  @Test(arguments: try mk()) func tryarg(x: Int) async {}\n"
        "  @Test(arguments: await mka()) func awarg(x: Int) async {}\n"
        "}\n"
        "func mk() throws -> [Int] { [1] }\n"
        "func mka() async -> [Int] { [1] }\n"
        "enum E: Error, CaseIterable { case a, b }\n"
        "@Test(arguments: E.allCases) func cases(e: E) { }\n"
        "@Test(arguments: [E.a, .b]) func cases2(_ e: E) { }\n"
        "enum Outer { struct T { @Test func inOuter() {} } }\n"
        "extension Outer { struct U { @Test func inExtNested() {} } ; @Suite struct V {} }\n"
        "extension Outer.T { @Test static func st() {} }\n"
        "struct Gen<T> { }\n"
        "@globalActor actor GA { static let shared = GA() }\n"
        "@GA struct Iso { @Test func a() {}; @Test nonisolated func b() {} }\n"
        "@GA @Test func topIso() {}\n"
        "@MainActor final class MC { init() async {} ; @Test func c() async {} }\n"
        "extension Tag { @Tag static var one: Tag; @Tag static var two: Self; enum Sub {} }\n"
        "extension Tag.Sub { @Tag static var three: Tag }\n"
        "@available(macOS 15, *) @Test func availTop() {}\n"
        "@available(macOS, deprecated: 13, message: \"old\") @Test func dep() {}\n"
        "@available(macOS 14, iOS 17, *) @Test func two14() {}\n", NULL },
    { "tests: comments, tags, kinds of types",
        "import Testing\n"
        "struct A { \n"
        "  // before actor\n"
        "  @MainActor @Test func c1() {}\n"
        "  @MainActor\n"
        "  // before test\n"
        "  @Test func c2() {}\n"
        "  // ws line\n"
        "   \n"
        "  @Test func c3() {}\n"
        "  // blank after\n"
        "\n"
        "  @Test func c4() {}\n"
        "  @Test /* in */ func c5() {}\n"
        "  @Test @available(macOS, introduced: 14.4, message: \"need\") func c7() {}\n"
        "  @Test @available(iOS 17, *) func c8() {}\n"
        "  @Test @available(macOS 14.4.1, *) func c9() {}\n"
        "  @Test @available(*, deprecated) func c10() {}\n"
        "  func expects() {\n"
        "    // ws line\n"
        "     \n"
        "    #expect(1 == 1)\n"
        "    // blank after\n"
        "\n"
        "    #expect(1 == 1)\n"
        "    /* multi\n"
        "       line */\n"
        "    #expect(1 == 1)\n"
        "    // tab\tx \"q\" \\ \n"
        "    #expect(1 == 1)\n"
        "    let s = \"x\"\n"
        "    #expect(s == \"\")\n"
        "    #expect(s == \"\"\"\n"
        "      a\n"
        "        b\\\n"
        "      c \"q\"\n"
        "\n"
        "      \"\"\")\n"
        "    #expect(s == \"it's\\r\")\n"
        "  }\n"
        "}\n"
        "extension Tag { @Tag static var one: Tag; @Tag static var two: Self; @Tag public static var `three x`: Tag; enum Sub {} }\n"
        "extension Tag.Sub { @Tag static var three: Tag }\n"
        "extension Tag { enum Ns { @Tag static var four: Testing.Tag } }\n"
        "@Suite(\"x\", .serialized) enum EmptySuite {}\n"
        "@Suite actor SA { @Test func a() {} }\n"
        "final class Q { @Test class func cf() {}; @Test static func sf() {} }\n"
        "@Suite private struct PS { @Test fileprivate func a() {} }\n"
        "@Suite struct WithInit { init(x: Int = 1) {}; @Test func a() {} }\n"
        "@Suite struct NoZero { init(x: Int) {}; @Test static func a() {}  }\n", NULL },
    { "tests: methods that another library could run",
        "import Testing\n"
        "class K { init() {}; @Test func testFoo() {}; @Test func test() throws {}; @Test func testAsync() async {}; @Test func testArg() {} ; @Test func testing_x() {}; @Test static func testStat() {}; @Test @MainActor func testMain() {}; @Test func testRet() -> Int { 1 } }\n"
        "extension K { @Test func testExt() {} }\n"
        "struct S { @Test func testS() {} }\n"
        "actor A { @Test func testA() {} }\n"
        "final class F { @Test(arguments: [1]) func testP(x: Int) {} ; @Test(\"n\") private func testPriv() {} }\n"
        "@Test func testTop() {}\n"
        "struct T { // same line\n"
        "  // cmt\n"
        "  @Test(.serialized, .tags()) @available(macOS 15, *) func order() {}\n"
        "  @Test(\"d\", .serialized) @available(macOS 15, *) @available(iOS 17, *) func order2() {}\n"
        "  @available(macOS, introduced: 13, deprecated: 20, message: \"m\") @Test func both() {}\n"
        "  @available(macOS 14, *) @available(*, deprecated, message: \"z\") @Test func mix() {}\n"
        "  @Suite struct `raw type` { @Test func a() {} }\n"
        "  @Suite struct `func` { @Test func a() {} }\n"
        "}\n"
        "extension Tag { @Tag static var one: Self }\n"
        "extension Testing.Tag { @Tag static var ten: Tag }\n"
        "extension S { struct Deep { @Test func inDeep() {} } }\n", NULL },
    { "errors that a closure looks at",
        "import Testing\n"
        "enum E: Error { case a }\n"
        "func go() throws { throw E.a }\n"
        "@Test func f() throws {\n"
        "  #expect { try go() } throws: { $0 is E }\n"
        "  #expect { try go() } throws: { e in e is E }\n"
        "  #expect { try go() } throws: { e in\n"
        "    let x = e is E\n"
        "    return x\n"
        "  }\n"
        "  #expect { try go() } throws: { _ = 1; return $0 is E }\n"
        "  #expect { try go() } throws: {\n"
        "    // why\n"
        "    $0 is E\n"
        "  }\n"
        "  #expect(performing: { try go() }, throws: { $0 is E })\n"
        "  #expect { try go() } throws: { $0 is E /* c */ }\n"
        "  try #require { try go() } throws: { (e: any Error) -> Bool in return e is E }\n"
        "  #expect { try go() } throws: { try go(); return $0 is E }\n"
        "  #expect { try go() } throws: { return $0 is E }\n"
        "  #expect { try go() } throws: { $0 is E; }\n"
        "  let m: (any Error) -> Bool = { $0 is E }\n"
        "  #expect(performing: { try go() }, throws: m)\n"
        "  #expect({ $0 == 1 }(1))\n"
        "  #expect { try go() } throws: { _ in \"a\" == \"b\" }\n"
        "  #expect { try go() } throws: { _ in true }\n"
        "  #expect { try go() } throws: { _ in !Bool(true) }\n"
        "}\n", NULL },
    { "quotes and backslashes in literals",
        "import Testing\n"
        "@Test func a() {\n"
        "  let s = \"x\"\n"
        "  #expect(s.contains(#\"a\"b\"#) == false)\n"
        "  #expect(!s.contains(#\"a\"b\"#))\n"
        "  #expect(!s.contains(#\"a\\b\"#))\n"
        "  #expect(!s.contains(#\"a\\#nb\"#))\n"
        "  #expect(!s.contains(##\"a#b\"##))\n"
        "  #expect(!s.contains(\"tab\\there\"))\n"
        "  #expect(!s.contains(\"nul\\0here\"))\n"
        "  #expect(!s.contains(\"u\\u{1F600}\\u{7f}\\u{1}\"))\n"
        "  #expect(!s.contains(\"'\"))\n"
        "  #expect(!s.contains(\"\\'\"))\n"
        "  #expect(!s.contains(\"\\\\\"))\n"
        "  #expect(!s.contains(\"\\\"#\"))\n"
        "  #expect(!s.contains(\"##\\\"##\"))\n"
        "}\n",
        NULL },
    { "literals over several lines",
        "import Testing\n"
        "@Test func a() {\n"
        "  let s = \"x\"\n"
        "  #expect(s != \"\"\"\n"
        "    a\n"
        "      b \"q\"\n"
        "    \\(s) end\n"
        "    \"\"\")\n"
        "  #expect(s != #\"\"\"\n"
        "    a \\n #\n"
        "    \"#)\"\n"
        "    \"\"\"#, \"why\")\n"
        "  #expect(s != #\"a\\#(s)b\"#)\n"
        "  #expect(s != ##\"a\"#b\"##)\n"
        "  #expect(\"a#b\" != s)\n"
        "  #expect(\"\"\"\n"
        "    k\n"
        "    \"\"\" != s)\n"
        "}\n",
        NULL },
    { "generic calls",
        "import Testing\n"
        "struct B<T> { var v: T; init(_ v: T) { self.v = v }; func q<U>(_ u: U) -> Bool { true }; static func mk() -> Bool { true } }\n"
        "func id<T>(_ t: T) -> T { t }\n"
        "@Test func a() {\n"
        "  #expect(id(true))\n"
        "  #expect(B<Int>(1).q(2))\n"
        "  #expect(B<[Int]>.mk())\n"
        "  #expect(B<Int>.init(1).q(\"a\"))\n"
        "  #expect(B(1).v == 1)\n"
        "  #expect(Array<Int>().isEmpty)\n"
        "  #expect([Int]().isEmpty)\n"
        "  #expect([String: Int]().isEmpty)\n"
        "  #expect(Set<Int>([1]).contains(1))\n"
        "  #expect(Optional<Int>.none == nil)\n"
        "  #expect(Dictionary<String, [Int]>().isEmpty)\n"
        "  #expect(id(id(1)) == 1)\n"
        "  #expect((1, 2) < (2, 3))\n"
        "  #expect(1 < 2)\n"
        "}\n",
        NULL },
    { "comments and literals with other line ends",
        "import Testing\r\n"
        "// comment\r\n"
        "@Test func a() {\r\n"
        "  let s = \"x\"\r\n"
        "  // one\r\n"
        "  // two\r\n"
        "  #expect(s == \"x\")\r\n"
        "  // far\r\n"
        "\r\n"
        "  // near\r\n"
        "  #expect(s ==\r\n"
        "    \"x\")\r\n"
        "  /* block\r\n"
        "     more */\r\n"
        "  #expect(!s.contains(\"\"\"\r\n"
        "    a\r\n"
        "    b\r\n"
        "    \"\"\"))\r\n"
        "  #expect(s != \"\"\"\r\n"
        "    a\r\n"
        "    b\r\n"
        "    \"\"\")\r\n"
        "}\r\n"
        "\r\n"
        "/// doc\r\n"
        "@Test func b() {\r\n"
        "}\r\n",
        NULL },
    { "comments over several lines",
        "import Testing\n"
        "@Test func a() {\n"
        "  /* a\n"
        "\n"
        "  b */\n"
        "  #expect(1 == 1)\n"
        "  /* a\n"
        "\n"
        "\n"
        "      b\n"
        "\n"
        "    c\n"
        "  */\n"
        "  #expect(1 == 2)\n"
        "    /* a\n"
        "  b\n"
        "        c */\n"
        "  #expect(1 == 3)\n"
        "  let x = 1; /* a\n"
        "    b */ #expect(1 == 4)\n"
        "  /** a\n"
        "   * b\n"
        "   */\n"
        "  #expect(1 == 5)\n"
        "  /*\n"
        "a\n"
        " b\n"
        "\tc\n"
        "  */\n"
        "  #expect(1 == 6)\n"
        "  /* a  \n"
        "     \n"
        "    b  */\n"
        "  #expect(1 == 7)\n"
        "  // x  \n"
        "  #expect(1 == 8)\n"
        "  do {\n"
        "      /* a\n"
        "         b */\n"
        "      #expect(1 == 9)\n"
        "    /* a\n"
        "         b */\n"
        "      #expect(1 == 10)\n"
        "  }\n"
        "}\n"
        "/* t\n"
        "\n"
        "   u */\n"
        "@Test func b() {}\n"
        "struct S {\n"
        "  /* t\n"
        "\n"
        "     u */\n"
        "  @Test func b() {}\n"
        "  /** t\n"
        "      u */\n"
        "  @MainActor\n"
        "  @Test func c() {}\n"
        "    /* v\n"
        "         w */\n"
        "  @Test func d() {}\n"
        "}\n",
        NULL },
    { "comments over several lines, next to others",
        "import Testing\n"
        "@Test func a() {\n"
        "  let o: Int? = 1\n"
        "/* a\n"
        " b */\n"
        "  #expect(o == 1)\n"
        "\t/* tab\n"
        "\t  b\n"
        "\tc */\n"
        "\t#expect(o == 2)\n"
        "  /* a\n"
        "    b */ #expect(o == 3)\n"
        "  /* a\n"
        "    b */ /* c\n"
        "    d */\n"
        "  #expect(o == 4)\n"
        "  if true { /* a\n"
        "    b */\n"
        "    #expect(o == 5) }\n"
        "  if true {\n"
        "    // k\n"
        "    /* a\n"
        "      b */\n"
        "    // l\n"
        "    #expect(o == 6) }\n"
        "  /* a\n"
        "    b */\n"
        "\n"
        "  #expect(o == 7)\n"
        "}\n",
        NULL },
    { "comments over several lines, white space",
        "import Testing\n"
        "@Test func a() {\n"
        "    /* a\n"
        " \n"
        "      b */\n"
        "  #expect(1 == 1)\n"
        "\t/* a\n"
        "        b\n"
        "\t  c */\n"
        "  #expect(1 == 2)\n"
        "  \t/* a\n"
        "\t  b */\n"
        "  #expect(1 == 3)\n"
        "  /* a\n"
        "\tb */\n"
        "  #expect(1 == 4)\n"
        "  /* a\n"
        "  */\n"
        "  #expect(1 == 5)\n"
        "  /* 1 */    /* a\n"
        "      b */  #expect(1 == 6)\n"
        "  // l\n"
        "     /* a\n"
        "        b */    /* c\n"
        "          d */\n"
        "  #expect(1 == 7)\n"
        "  /**/\n"
        "  #expect(1 == 8)\n"
        "  /* one line */\n"
        "  #expect(1 == 9)\n"
        "  /* a */ /* b */\n"
        "  #expect(1 == 10)\n"
        "  // tab\tin\tline\n"
        "  #expect(1 == 11)\n"
        "  /* a\n"
        "    /* b\n"
        "  c */ d */\n"
        "  #expect(1 == 12)\n"
        "  /*\n"
        "\n"
        "  */\n"
        "  #expect(1 == 13)\n"
        "  /* a\n"
        "\n"
        "   */\n"
        "  /* b\n"
        "       */\n"
        "  #expect(1 == 14)\n"
        "}\n",
        NULL },
    { "quotes, hashes and characters that are escaped",
        "import Testing\n"
        "@Test func a() {\n"
        "  let s = \"x\"\n"
        "  #expect(s != \"#️⃣\")\n"
        "  #expect(!s.contains(\"#️⃣\"))\n"
        "  #expect(!s.contains(\"a\\\"#️⃣\"))\n"
        "  #expect(!s.contains(\"a\\\\#b\"))\n"
        "  #expect(!s.contains(\"a\\\\##b\\\"#c\"))\n"
        "  #expect(!s.contains(\"a\\\\##\\\\#b\"))\n"
        "  #expect(!s.contains(\"a b\"))\n"
        "  #expect(!s.contains(\"a\\u{2028}\\u{85}\\u{b}\\u{c}\\u{2029}b\"))\n"
        "  #expect(!s.contains(\"a\\u{200d}\\u{0}\\u{1b}b\"))\n"
        "  #expect(!s.contains(\"a\\r\\nb\\rc\\n\"))\n"
        "  #expect(!s.contains(\"a\\tb\"))\n"
        "  #expect(!s.contains(\"\\u{ff}\\u{a0}\\u{80}\"))\n"
        "  #expect(!s.contains(\"\"))\n"
        "  #expect(!s.contains(\"#\"))\n"
        "  #expect(!s.contains(\"##\"))\n"
        "  // \"#\" #x\n"
        "  #expect(s == \"\\\"\\\"\\\"\")\n"
        "}\n",
        NULL },
    { "a label that needs its backticks",
        "import Testing\n"
        "@Test(arguments: [1]) func a(`self` x: Int) {}\n",
        NULL },
    { "a label that is no word",
        "import Testing\n"
        "@Test(arguments: [1]) func a(`a b` c: Int) {}\n",
        NULL },
    { "two equal names of a parameter",
        "import Testing\n"
        "@Test(arguments: [1]) func a(x `x`: Int) {}\n",
        NULL },
    { "a test named self",
        "import Testing\n"
        "@Test func `self`() {}\n",
        NULL },
    { "a test named init",
        "import Testing\n"
        "struct S { @Test func `init`() {} }\n",
        NULL },
    { "a test named _",
        "import Testing\n"
        "struct S { @Test func `_`() {} }\n",
        NULL },
    { "names and labels in backticks",
        "import Testing\n"
        "struct S { func f(class a: Int, `a b` b: Int = 1, in c: Int = 2) -> Bool { true }; func g(`self` x: Int) -> Bool { true }; var `a b`: Bool { true }; var `class`: Bool { true }; func `x y`(_ a: Int) -> Bool { true }; func `init`() -> Bool { true }; func `default`(`default` x: Int) -> Bool { true }; var `self`: Bool { true } }\n"
        "@Test func a() {\n"
        "  let s = S(), `my var` = 1, `for` = true\n"
        "  #expect(s.f(class: 1))\n"
        "  #expect(s.f(`class`: 1, `a b`: 2))\n"
        "  #expect(s.f(class: 1, `in`: 2))\n"
        "  #expect(s.g(self: 1))\n"
        "  #expect(s.g(`self`: 1))\n"
        "  #expect(s.`a b`)\n"
        "  #expect(!s.`a b`)\n"
        "  #expect(s.class)\n"
        "  #expect(s.`class`)\n"
        "  #expect(s.`x y`(1))\n"
        "  #expect(s.`init`())\n"
        "  #expect(s.default(default: 1))\n"
        "  #expect(s.`self`)\n"
        "  #expect(`my var` == 1)\n"
        "  #expect(`for`)\n"
        "}\n",
        NULL },
    { "commas in the arguments of types",
        "import Testing\n"
        "struct P<A, B> { init() {}; init(_ a: A.Type, _ b: B.Type) {}; var ok: Bool { true }; static func m(_ x: Int, _ y: Any = 1) -> Bool { true } }\n"
        "func two(_ a: Any, _ b: Any) -> Bool { true }\n"
        "@Test func a() throws {\n"
        "  #expect(P<Int, String>().ok)\n"
        "  #expect(P<Int, String>.m(1, P<Int, P<Int, Int>>()))\n"
        "  #expect(two(P<Int, String>(), [P<Int, Int>]()))\n"
        "  #expect(two(P<Int, String>.self, Dictionary<Int, [Int]>()), \"m\")\n"
        "  #expect(two(1 < 2, 3 > 2))\n"
        "  let a = 1, b = 2, c = 3\n"
        "  #expect(two((a < b), c > a))\n"
        "  #expect([Int: P<Int, Int>]().isEmpty, \"x\")\n"
        "  _ = try #require(Dictionary<Int, Int>()[1], \"m\")\n"
        "  #expect(two(1 as? P<Int, Int> as Any, 2,))\n"
        "}\n"
        "@Test(arguments: Dictionary<Int, String>(), Array<P<Int, Int>>()) func b(x: (Int, String), y: P<Int, Int>) {}\n"
        "@Test(\"x\", .enabled(if: P<Int, Int>().ok), arguments: [P<Int, Int>()]) func c(x: P<Int, Int>) {}\n",
        NULL },
    { "availability of a test with arguments",
        "import Testing\n"
        "struct S { @available(macOS 14, *) @Test(arguments: [1]) func h(x: Int) {}\n"
        "  @available(macOS 14, *) @available(iOS 17, *) @Test(\"n\", .serialized, arguments: [1], [2]) func i(x: Int, y: Int) async {}\n"
        "  // c\n"
        "  @available(macOS, introduced: 14, message: \"m\") @Test(arguments: zip([1], [2])) static func j(x: Int, y: Int) async {} }\n"
        "@available(macOS 14.2, *) @Test(arguments: [1]) func h(x: Int) {}\n"
        "@available(*, deprecated) @Test(arguments: [1]) func k(x: Int) {}\n",
        NULL },
    { "comments with form feeds",
        "import Testing\n"
        "@Test func a() {\n"
        "  /* a\f" "b */\n"
        "  #expect(1 == 1)\n"
        "  // a\f" "b\v" "c\n"
        "  #expect(1 == 2)\n"
        "  /* a\f" "\n"
        "   b\v" "\n"
        " */\n"
        "  #expect(1 == 3)\n"
        "  \f" "\n"
        "  // x\n"
        "  \f" " #expect(1 == 4)\n"
        "  /* a   b */\n"
        "  #expect(1 == 5)\n"
        "}\n",
        NULL },
    { "a check in a check",
        "import Testing\n"
        "@Test func a() throws {\n"
        "  let x: Int? = 1\n"
        "  #expect(try #require(x) == 1)\n"
        "  #expect(throws: Never.self) { _ = try #require(x) }\n"
        "  let y = try #require(try #require(x) as Int?)\n"
        "  _ = y\n"
        "}\n",
        NULL },
    { "refused: a test in an extension with availability",
        "import Testing\n"
        "struct S {}\n"
        "@available(macOS 14, *) extension S { @Test func z() {} }\n",
        "with '@available'" },
    { "refused: a test in a type with availability",
        "import Testing\n"
        "struct O { @available(macOS 15, *) struct T { @Test func a() {} } }\n",
        "with '@available'" },
    { "chains in the base",
        "import Testing\n"
        "struct A { var b: B? = B(); var c = B(); func f(_ x: Int = 0) -> B { B() }; func g() -> B? { nil }; subscript(i: Int) -> B { B() }; subscript(s: String) -> B? { nil } }\n"
        "struct B { var o: Int? = 1; var v = 1; var a = [1]; func h(_ x: Int = 0) -> Int? { 1 }; func k(_ x: inout Int) -> Int? { 1 }; func cl(_ f: () -> Int) -> Int? { 1 } }\n"
        "@Test func t() throws {\n"
        "  let p: A? = A(); var n = 1\n"
        "  _ = try #require(p?.c.o)\n"
        "  _ = try #require(p?.c.v)\n"
        "  _ = try #require(p?.c.h(1))\n"
        "  _ = try #require(p?.f().o)\n"
        "  _ = try #require(p?.f(1).h())\n"
        "  _ = try #require(p?.f().h().map { $0 })\n"
        "  _ = try #require(p?.g()?.o)\n"
        "  _ = try #require(p?[0].o)\n"
        "  _ = try #require(p?[0].h())\n"
        "  _ = try #require(p?[\"a\"]?.o)\n"
        "  _ = try #require(p?[\"a\"]!.o)\n"
        "  _ = try #require((p?.c)?.o)\n"
        "  _ = try #require((p!.c).o)\n"
        "  _ = try #require(p!.c.o)\n"
        "  _ = try #require(p!.b?.a.first)\n"
        "  _ = try #require(p?.b!.a.first)\n"
        "  _ = try #require(p?.b!.h())\n"
        "  _ = try #require(p?.b!.a[0])\n"
        "  _ = try #require(p?.c.a[0])\n"
        "  _ = try #require(p?.c.k(&n))\n"
        "  _ = try #require(p?.c.cl({ 1 }))\n"
        "  _ = try #require(p?.c.cl { 1 })\n"
        "  _ = try #require(p?.c.a.map { $0 }.first)\n"
        "  _ = try #require(p?.c.a.first.map { $0 })\n"
        "  _ = try #require([p?.c.v].first)\n"
        "  _ = try #require([p?.c.v].first ?? nil)\n"
        "  _ = try #require(p.map { $0.c }?.o)\n"
        "  _ = try #require((p ?? A()).c.o)\n"
        "  _ = try #require(p?.c.v.description.first)\n"
        "  _ = try #require(p?.c.self.o)\n"
        "  _ = try #require(p?.c\n"
        "    .a // x\n"
        "    .first)\n"
        "}\n",
        NULL },
    { "chains in arguments and closures of the base",
        "import Testing\n"
        "struct A { var c = [1]; func f(_ x: Any?) -> A? { self }; subscript(x: Any?) -> A? { self }; var n = 1; init?(_ x: Any?) {}; init() {} }\n"
        "@Test func t() throws {\n"
        "  let p: A? = A(), q = A(), y: Any = 1, b = true\n"
        "  _ = try #require(q.f(p?.n)?.c.first)\n"
        "  _ = try #require((y as? [Int] ?? []).first)\n"
        "  _ = try #require([1 as Int?].first)\n"
        "  _ = try #require((b ? [1] : [2]).first)\n"
        "  _ = try #require([\"a?\"].first)\n"
        "  _ = try #require([\\A?.?.n].first)\n"
        "  _ = try #require([{ (x: Int?) in 1 }].first)\n"
        "  _ = try #require(Optional([Int?]())?.first)\n"
        "  _ = try #require([p].map { $0?.n }.first ?? nil)\n"
        "  _ = try #require(Array<Int?>().first)\n"
        "  _ = try #require([(1 as Int?, 2)].first)\n"
        "}\n",
        NULL },
    { "checks in a do with a catch",
        "import Testing\n"
        "enum E: Error, Equatable { case a, b }\n"
        "func t() throws { throw E.a }\n"
        "@Test func a() async throws {\n"
        "  do { try t(); Issue.record(\"no throw\") } catch let e as E { #expect(e == .a) } catch { #expect(Bool(false), \"unexpected \\(error)\") }\n"
        "  do { try t() } catch { #expect(error as? E == .a); #expect((error as? E) == E.b); #expect(error is E) }\n"
        "  withKnownIssue { #expect(1 == 2) }\n"
        "  withKnownIssue(\"x\", isIntermittent: true) { try #require(1 == 2) }\n"
        "  await withKnownIssue { await Task.yield(); #expect(1 == 2) }\n"
        "  let e = try #require(throws: E.self) { try t() }\n"
        "  #expect(e == .a)\n"
        "  let f = try #require(#expect(throws: E.self) { try t() })\n"
        "  #expect(f == .a)\n"
        "}\n",
        NULL },
    { "macros as conditions",
        "import Testing\n"
        "enum E: Error { case a }\n"
        "func t() throws { throw E.a }\n"
        "@Test func a() async throws {\n"
        "  let o: Int? = 1, b: Bool? = true\n"
        "  let f = try #require(#expect(throws: E.self) { try t() })\n"
        "  let g = try await #require(#require(throws: E.self) { try t() } as E?, \"x\")\n"
        "  #expect(try #require(b))\n"
        "  try #expect(#require(b))\n"
        "  try #expect(!#require(b))\n"
        "  try #expect((#require(b)))\n"
        "  try #expect(#require(o) == 1)\n"
        "  #expect(#expect(throws: E.a) { try t() } == nil)\n"
        "  #expect(#_sourceLocation.line == 1)\n"
        "  #expect(#_sourceLocation == #_sourceLocation)\n"
        "  _ = (f, g)\n"
        "}\n"
        "extension E: Equatable {}\n",
        NULL },
    { "the main actor by its names",
        "import Testing\n"
        "struct U { @Test @Swift.MainActor func a() {}; @Test @_Concurrency.MainActor func b() {}; @Test @MainActor func c() {} }\n",
        NULL },
    { "marks of parameters that are functions",
        "import Testing\n"
        "@globalActor actor Other { static let shared = Other() }\n"
        "@Test(arguments: [{ }] as [@Sendable () -> Void]) func a(x: @Sendable () -> Void) {}\n"
        "@Test(arguments: [{ }] as [@Sendable () -> Void]) func b(x: @escaping @Sendable () -> Void) {}\n"
        "@Test(arguments: [{ }] as [@convention(c) () -> Void]) func d(x: @convention(c) () -> Void) {}\n"
        "@Test(arguments: [{ }] as [@isolated(any) @Sendable () -> Void]) func e(x: @isolated(any) @Sendable () -> Void) {}\n"
        "@Test(arguments: [{ }] as [@Other @Sendable () -> Void]) func f(x: @Other @Sendable () -> Void) {}\n"
        "@Test(arguments: [{ }] as [@Sendable () -> Void]) func g(x: borrowing @Sendable () -> Void) {}\n"
        "@Test(arguments: [{ }] as [@Sendable () async throws -> Void]) func h(x: @escaping @Sendable () async throws -> Void) async {}\n"
        "@Test(arguments: [{ }] as [@Sendable () -> Void]) func i(x: nonisolated(nonsending) @Sendable () async -> Void) {}\n"
        "@Test(arguments: [{ }] as [@Sendable () -> Void]) func j(x: @concurrent @Sendable () async -> Void) {}\n"
        "@Test(arguments: [1]) func l(x: consuming Int) {}\n",
        NULL },
    { "marks of parameters",
        "import Testing\n"
        "@Test(arguments: [1]) func a(x: borrowing Int) {}\n"
        "@Test(arguments: [1]) func b(x: consuming Int) async {}\n"
        "@Test(arguments: [1]) func c(x: __owned Int) {}\n"
        "@Test(arguments: [{ 1 }] as [@Sendable () -> Int]) func e(x: @Sendable () -> Int) {}\n"
        "@Test(arguments: [{ 1 }] as [@Sendable () -> Int]) func f(x: @escaping @Sendable () -> Int) {}\n"
        "@Test(arguments: [1]) func g(x: Int = 1) {}\n",
        NULL },
    { "parameters that are functions",
        "import Testing\n"
        "struct P<T: Sendable>: Sendable { var t: T }\n"
        "@Test(arguments: [{ (a: Int, b: String) in a }] as [@Sendable (Int, String) -> Int]) func a(x: @escaping @Sendable (Int, String) -> Int) {}\n"
        "@Test(arguments: [{ $0 }] as [@Sendable ((Int, Int)) -> (Int, Int)]) func b(x: @Sendable ((Int, Int)) -> (Int, Int)) {}\n"
        "@Test(arguments: [{ 1 }] as [@Sendable () async throws -> Int]) func c(x: @Sendable () async throws -> Int) async {}\n"
        "@Test(arguments: [P(t: 1)]) func e(x: borrowing P<Int>, ) {}\n"
        "@Test(arguments: [1], [\"a\"]) func f(_ x: consuming Int, y z: __owned String) {}\n"
        "@Test(arguments: [{ @MainActor in 1 }] as [@MainActor @Sendable () -> Int]) func g(x: @MainActor @Sendable () -> Int) {}\n",
        NULL },
    { "versions without the test",
        "import Testing\n"
        "struct S {\n"
        "@available(macOS, introduced: 13, obsoleted: 26) @Test func d() {}\n"
        "@available(macOS, introduced: 13, deprecated: 14, obsoleted: 27.1, message: \"m\") @Test func e() {}\n"
        "@available(macOS, obsoleted: 30) @Test(arguments: [1]) func i(x: Int) {}\n"
        "@available(macOS, obsoleted: 30) @Test func j() async {}\n"
        "@available(macOS, obsoleted: 30) @available(iOS, introduced: 15, obsoleted: 30) @Test func k() async {}\n"
        "@available(macOS, obsoleted: 30, introduced: 12) @Test func l() async {}\n"
        "}\n",
        NULL },
    { "tests that are unavailable",
        "import Testing\n"
        "struct S { @available(*, unavailable, message: \"no2\") @Test func c() {}\n"
        "@available(*, unavailable) @Test func d() async {}\n"
        "// x\n"
        "@available(*, unavailable, renamed: \"c\") @Test(\"a\", .serialized) static func e() async {}\n"
        "@available(*, unavailable) @Test(arguments: [1]) func f(x: Int) {}\n"
        "@available(*, unavailable) @available(macOS 14, *) @Test func g() {} }\n",
        NULL },
    { "several kinds of availability",
        "import Testing\n"
        "struct S {\n"
        "@available(iOS, introduced: 15, obsoleted: 30) @available(macOS 14, *) @available(tvOS, obsoleted: 40) @Test(arguments: [1]) func a(x: Int) {}\n"
        "@available(*, unavailable) @Test(arguments: [1]) static func b(x: Int) async {}\n"
        "@available(macOS, obsoleted: 30.1.2, message: \"m\") @available(macOS 14, *) @Test(\"n\") mutating func c() {}\n"
        "}\n"
        "class K { @available(*, unavailable) @Test func testA() {}; @available(macOS, obsoleted: 30) @Test func testB() {} }\n"
        "@available(*, unavailable) @Test func testTop() async throws {}\n",
        NULL },
    { "the order of availability",
        "import Testing\n"
        "struct S { @available(macOS 14, *) @available(*, unavailable) @available(iOS, obsoleted: 30) @available(iOS, introduced: 12) @Test(.disabled(), .tags()) func a() {} \n"
        "// note\n"
        "@available(*, unavailable, message: \"no\") @available(macOS, obsoleted: 30, message: \"x\\ny\") @available(macOS, deprecated: 12) @Test func b() {} }\n",
        NULL },
    { "refused: a property of super",
        "import Testing\n"
        "class B { var b = true }\n"
        "class D: B { func t() { #expect(super.b) } }\n",
        "a check of a member of 'super'" },
    { "refused: a method of super",
        "import Testing\n"
        "class B { func m(_ x: Int) -> Bool { true } }\n"
        "class D: B { func t() { #expect(!super.m(1)) } }\n",
        "a check of a member of 'super'" },
    { "refused: a check in a closure of its condition",
        "import Testing\n"
        "@Test func a() { #expect([1].allSatisfy { x in #expect(x > 0); return true }) }\n",
        "'#expect' in the condition or comment of another one" },
    { "refused: a check in the comment",
        "import Testing\n"
        "@Test func a() { #expect(1 == 1, \"\\([1].map { x in #expect(x == 1); return x })\") }\n",
        "'#expect' in the condition or comment of another one" },
    { "refused: a type of error in another",
        "import Testing\n"
        "@Test func a() { #expect(throws: Never.self) { #expect(throws: Never.self) { } } }\n",
        "'#expect(throws:)' with a type inside of another one" },
    { "refused: an assignment",
        "import Testing\n"
        "@Test func a() { var x = 1; #expect((x = 2) == ()) ; #expect(x = 2) }\n",
        "a check of an assignment" },
    { "refused: two tests",
        "import Testing\n"
        "@Test @Test func a() {}\n",
        "'@Test' more than once" },
    { "refused: two suites",
        "import Testing\n"
        "@Suite @Suite struct A {}\n",
        "'@Suite' more than once" },
    { "refused: three collections",
        "import Testing\n"
        "@Test(arguments: [1], [2], [3]) func g(a: Int, b: Int, c: Int) {}\n",
        "a test with more than two collections of arguments" },
    { "refused: an opaque parameter",
        "import Testing\n"
        "@Test(arguments: [[1]]) func g(a: [some Equatable]) {}\n",
        "'@Test' on a generic function" },
    { "refused: a tag outside",
        "import Testing\n"
        "struct A { @Tag static var x: Tag }\n",
        "'@Tag' outside of an extension of 'Tag', or on another type" },
    { "refused: a tag of another type",
        "import Testing\n"
        "extension Tag { @Tag static var x: Tag? }\n",
        "'@Tag' outside of an extension of 'Tag', or on another type" },
    { "refused: a tag that is Self in a type",
        "import Testing\n"
        "extension Tag { enum N { @Tag static var x: Self } }\n",
        "'@Tag' outside of an extension of 'Tag', or on another type" },
    { "macros with the name of their module",
        "import Testing\n"
        "struct E: Error {}\n"
        "struct S { @Testing::Test func a() {}; @Testing::Test(\"n\", arguments: [1]) func b(x: Int) {} }\n"
        "@Testing::Suite(\"s\") struct Q {}\n"
        "@Test func t() throws {\n"
        "  // note\n"
        "  #Testing::expect(true)\n"
        "  #Testing::expect(1 == 1, \"a\")\n"
        "  #Testing::expect([1].contains(1))\n"
        "  #Testing::expect(throws: E.self) { throw E() }\n"
        "  let n = try #Testing::require([1].first); #expect(n == 1)\n"
        "  let l = #Testing::_sourceLocation; #expect(l.line == 11)\n"
        "}\n",
        NULL },
    { "the main actor with the name of its module",
        "import Testing\n"
        "@Test @Swift::MainActor func a() {}\n"
        "@Test @_Concurrency::MainActor func b() {}\n"
        "@Test func c() {}\n",
        NULL },
    { "refused: a check with its module inside of another",
        "import Testing\n"
        "@Test func a() { #expect([1].allSatisfy { x in #Testing::expect(x > 0); return true }) }\n",
        "'#expect' in the condition or comment of another one" },
    { "operators of the file that bind loosely",
        "import Testing\n"
        "infix operator => : LogicalDisjunctionPrecedence\n"
        "func => (a: Bool, b: Bool) -> Bool { !a || b }\n"
        "@Test func c() { let x = 1, y = 2\n"
        "  #expect(true => (x < y))\n"
        "  #expect((x < y) => (x < y))\n"
        "  #expect(x < y => true)\n"
        "}\n",
        NULL },
    { "refused: an operator of the file on the right",
        "import Testing\n"
        "infix operator ^^ : MultiplicationPrecedence\n"
        "func ^^ (l: Int, r: Int) -> Int { l * r }\n"
        "@Test func c() { let x = 1; #expect(2 == x ^^ 2) }\n",
        "a condition that depends on the precedence of an operator of the file" },
    { "refused: an operator of the file behind others",
        "import Testing\n"
        "infix operator |> : Pipe\n"
        "precedencegroup Pipe {\n"
        "  associativity: left\n"
        "  lowerThan: ComparisonPrecedence\n"
        "  higherThan: AssignmentPrecedence\n"
        "}\n"
        "func |> <A, B>(l: A, r: (A) -> B) -> B { r(l) }\n"
        "@Test func c() { let x = 1, y = 2; #expect(x < y && y > x |> { $0 }) }\n",
        "a condition that depends on the precedence of an operator of the file" },
    { "refused: others behind an operator of the file",
        "import Testing\n"
        "infix operator => : LogicalDisjunctionPrecedence\n"
        "func => (a: Bool, b: Bool) -> Bool { !a || b }\n"
        "@Test func c() { let x = 1, y = 2; #expect(true => x < y) }\n",
        "a condition that depends on the precedence of an operator of the file" },
    { "refused: a generic suite", "import Testing\n@Suite struct G<T> {}\n", "generic type" },
    { "refused: a local suite", "import Testing\nfunc f() { @Suite struct L {} }\n", "cannot be named" },
    { "refused: a test in a generic type", "import Testing\nstruct G<T> { @Test func a() {} }\n", "local or generic" },
    { "refused: a local test", "import Testing\nfunc f() { struct L { @Test func a() {} } }\n", "local or generic" },
    { "refused: a generic test", "import Testing\n@Test(arguments: [1]) func a<T>(x: T) {}\n", "generic function" },
    { "refused: a test with parameters but no arguments", "import Testing\n@Test func a(x: Int) {}\n", "needs 'arguments'" },
    { "refused: unavailable", "import Testing\n@available(macOS, unavailable) @Test func a() {}\n", "kind of '@available'" },
    { "refused: a platform without the test", "import Testing\n@available(iOS, unavailable) @Test func a() {}\n", "kind of '@available'" },
    { "refused: a language version", "import Testing\n@available(swift 5.9) @Test func a() {}\n", "kind of '@available'" },
    { "refused: an exit test", "import Testing\nfunc f() async { await #expect(processExitsWith: .failure) { } }\n", "processExitsWith" },
    { "refused: an unknown argument", "import Testing\n@Test(.serialized, other: 1) func a() {}\n", "does not have the argument" },
    { "refused: the error of a check has a type that is not written", "import Testing\nenum E: Error { case a }\n"
        "@Test func f() throws { let e = try #require(throws: E.a) { throw E.a }; print(e) }\n", "whose type is not known" },
    { "refused: the error of a check that is the value of a closure", "import Testing\nenum E: Error { case a }\n"
        "let f = { try #require(throws: E.a) { throw E.a } }\n", "whose type is not known" },
    { "refused: a parameter with a mark", "import Testing\n@Test(arguments: [1]) func a(x: sending Int) {}\n", "more than a name and a type" },
    { "refused: a parameter with two marks", "import Testing\n@Test(arguments: [1]) func a(x: consuming sending Int) {}\n", "more than a name and a type" },
    { "refused: a parameter that takes several values", "import Testing\n@Test(arguments: [1]) func a(x: Int...) {}\n", "more than a name and a type" },
    { "refused: a tag without a type", "import Testing\nextension Tag { @Tag static var a = 1 }\n", "'@Tag' on something else" },
};

/* Written so that every kind of check fails at least once, and one of each passes. */
static const char k_program[] =
    "import Testing\n"
    "struct Point { var x = 1; var tag: String? = nil; var ok = false; func has(_ n: Int, at m: Int = 0) -> Bool { n == x }\n"
    "  func give() -> Int? { nil }; func slow() async throws -> Bool { false }; func set(_ n: inout Int) -> Bool { n += 1; return false } }\n"
    "enum Oops: Error, Equatable { case small, big(Int) }\n"
    "func fail(_ e: Oops) throws { throw e }\n"
    "extension Tag { @Tag static var slow: Tag }\n"
    "@Suite(\"All checks\", .serialized, .tags(.slow)) struct Checks {\n"
    "  let p = Point()\n"
    "  @Test func binary() { #expect(p.x == 2); #expect(p.x == 1); #expect(p.x > 3 || p.ok, \"why \\(p.x)\"); #expect(\"a\\\"b\" == \"c\") }\n"
    "  @Test func calls() { #expect(p.has(2, at: 3)); #expect(!p.has(1)); #expect(p.has(1)); var n = 1; #expect(p.set(&n)); #expect(n == 3) }\n"
    "  // about properties\n"
    "  @Test func properties() { #expect(p.ok); #expect(!(p.tag == nil))\n"
    "    // about values\n"
    "    #expect([1, 2].map { $0 * 2 } == [2]); let any: Any = \"s\"; #expect(any is Int) }\n"
    "  @Test(\"Unwraps\") func unwraps() throws { let v = try #require(p.give(), \"no value\"); #expect(v == 1) }\n"
    "  @Test func unwrapsChain() throws { _ = try #require(p.tag?.first) }\n"
    "  @Test func effects() async throws { #expect(try await p.slow()); try await #require(p.slow() == true) }\n"
    "  @Test func throwing() { #expect(throws: Oops.small) { try fail(.big(1)) }; #expect(throws: Oops.self) { }\n"
    "    #expect(throws: Oops.big(2)) { try fail(.big(2)) }; #expect(throws: Never.self) { try fail(.small) }\n"
    "    #expect { try fail(.small) } throws: { $0 as? Oops == .big(1) } }\n"
    "  @Test(arguments: [1, 2], [\"a\", \"b\"]) func pairs(_ n: Int, with s: String) { #expect(n == 1, \"\\(s)\") }\n"
    "  @Test(.disabled(\"later\")) func off() { #expect(Bool(false)) }\n"
    "  @MainActor @Test mutating func onMain() async { #expect(p.x == 5) }\n"
    "  @Test static func fixed() { #expect(1 + 1 == 3) }\n"
    "}\n"
    "@Test(arguments: zip([1, 2], [1, 3])) func zipped(a: Int, b: Int) throws { #expect(a == b) }\n"
    "final class Holder { @Test func inClass() { #expect(Bool(true)) }; deinit { } }\n"
    "actor Worker { var n = 1; @Test func inActor() { #expect(n == 2) } }\n"
    "extension Checks { @Test func fromExtension() { #expect(p.x != 1) } }\n"
    "@main struct Main { static func main() async { await Testing.__swiftPMEntryPoint() as Never } }\n";

/* Only for directories that this program made with mkdtemp. */
static void ds_remove_dir(const char *dir) {
    const char *argv[] = { "rm", "-rf", dir, NULL };
    ds_run_program(argv, "/dev/null", "/dev/null", 20);
}

/* ---- Places of the toolchain ---- */

static int g_mode; /* language mode of this process: 5 or 6 */
static char g_frameworks[1024], g_plugins[1024], g_libraries[1024];

static bool ask(const char *command, const char *suffix, char *out, size_t size) {
    FILE *f = popen(command, "r");
    if (!f) return false;
    char line[700] = "";
    const bool ok = fgets(line, sizeof(line), f) != NULL;
    pclose(f);
    line[strcspn(line, "\n")] = '\0';
    snprintf(out, size, "%s%s", line, suffix);
    return ok;
}

static bool find_toolchain(void) {
    return ask("xcrun --show-sdk-platform-path", "/Developer/Library/Frameworks", g_frameworks, sizeof(g_frameworks)) &&
           ask("xcrun --show-sdk-platform-path", "/Developer/usr/lib", g_libraries, sizeof(g_libraries)) &&
           ask("dirname \"$(dirname \"$(xcrun -f swiftc)\")\"", "/lib/swift/host/plugins/testing", g_plugins, sizeof(g_plugins));
}

/* ---- The pass ---- */

static bool expand(DsCtx *c, SourceFile *sf, const char *src) {
    MacroConfig cfg;
    MacroExpandResult r;
    macro_config_init_defaults(&cfg);
    cfg.module_name = "te";
    cfg.swift_major = g_mode;
    macro_expand_file(c->arena, sf, &cfg, &r);
    c->swift_major = g_mode;
    c->source = sv_from_cstr(src);
    return ds_test_macros(c, sf);
}

/* ---- What a tree has of the library: calls and declarations as text ---- */

typedef struct Found {
    DsCtx *c;
    DsVec texts;
    const char *why;
} Found;

/* The end of the string literal at `i`, which has `hashes` in front. One with a string in an interpolation ends early,
 * in both sets alike. */
static size_t string_end(const char *text, size_t i, size_t hashes) {
    const size_t quotes = strncmp(text + i, "\"\"\"", 3) == 0 ? 3 : 1;
    for (i += quotes; text[i]; i++) {
        const size_t extra = strspn(text + i + 1, "#");
        if (text[i] == '\\' && extra >= hashes && text[i + 1 + hashes]) i += hashes + 1;
        else if (strncmp(text + i, "\"\"\"", quotes) == 0 && strspn(text + i + quotes, "#") >= hashes) return i + quotes + hashes;
    }
    return i;
}

/* Names that are made up are numbered from 1 in each piece. Outside of strings white space goes, and so do parentheses
 * directly around others, which the printer puts around some types; the module of `Swift::Int` gets a dot. */
static char *plain(DsCtx *c, const char *text) {
    const size_t len = strlen(text);
    char *out = (char *)arena_alloc(c->arena, len * 2 + 16, 1);
    StrView seen[16];
    uint32_t count = 0;
    size_t n = 0, depth = 0, inner = 0, open[256];
    for (size_t i = 0; i < len; i++) {
        if (strchr(" \t\n", text[i])) continue;
        const bool after_close = n > 0 && out[n - 1] == ')';
        if (text[i] == '(' && depth < DS_COUNT(open)) open[depth++] = n;
        if (text[i] == ')' && depth > 0 && open[--depth] + 1 == inner && after_close) {
            memmove(out + inner - 1, out + inner, n - inner);
            n--;
            inner--;
            continue;
        }
        if (text[i] == ')') inner = open[depth];
        if (text[i] == ':' && text[i + 1] == ':') {
            out[n++] = '.';
            i++;
            continue;
        }
        if (text[i] == '"') {
            size_t hashes = 0;
            while (hashes < n && out[n - 1 - hashes] == '#') hashes++;
            const size_t end = string_end(text, i, hashes);
            memcpy(out + n, text + i, end - i);
            n += end - i;
            i = end - 1;
            continue;
        }
        if (strncmp(text + i, "dlr_", 4) != 0) {
            out[n++] = text[i];
            continue;
        }
        size_t end = i;
        while (text[end] == '_' || (text[end] >= '0' && text[end] <= '9') || ((text[end] | 0x20) >= 'a' && (text[end] | 0x20) <= 'z')) end++;
        const StrView name = sv_make(text + i, end - i);
        uint32_t k = 0;
        while (k < count && !sv_eq(seen[k], name)) k++;
        if (k == count && count < 16) seen[count++] = name;
        n += (size_t)snprintf(out + n, 12, "<%u>", k + 1);
        i = end - 1;
    }
    out[n] = '\0';
    return out;
}

/* `$` in front of a letter, in names that source may not declare, is spelled `dlr_`. */
static char *without_dollars(Arena *a, const char *text, size_t len) {
    char *out = (char *)arena_alloc(a, len * 4 + 1, 1);
    size_t n = 0;
    for (size_t i = 0; i < len; i++) {
        const char next = i + 1 < len ? text[i + 1] : ' ';
        if (text[i] == '$' && (next == '_' || (next | 0x20) == 's')) {
            memcpy(out + n, "dlr_", 4);
            n += 4;
        } else {
            out[n++] = text[i];
        }
    }
    out[n] = '\0';
    return out;
}

/* A check that is a part of another one is shown there as a name: the reference compiler expands the outer one first. */
static void find_call(void *ctx, AstExpr **slot, const DsScope *scope) {
    static AstExpr k_part = { .kind = EXPR_IDENT, .as.ident.name = { "part", 4 } };
    (void)scope;
    Found *f = (Found *)ctx;
    const AstExpr *e = *slot;
    if (e->kind == EXPR_POUND_EXPR) {
        const StrView name = e->as.pound.name;
        if (memmem(name.ptr, name.len, "expect", 6) || memmem(name.ptr, name.len, "require", 7)) *slot = &k_part;
    }
    /* ` as X`, which stands for the declared result of `#require(throws:)`; the dump does not have it. */
    if (e->kind == EXPR_CAST && e->as.cast.expr == &k_part && e->as.cast.type->loc.offset == e->loc.offset) *slot = &k_part;
    if (e->kind != EXPR_CALL || e->as.call.callee->kind != EXPR_MEMBER) return;
    const StrView name = e->as.call.callee->as.member.member.name;
    if (!sv_eq_cstr(name, "__expected") && !sv_eq_cstr(name, "__required") && !sv_eq_cstr(name, "__fromStaticMember")) return;
    const DsPrintOptions o = { .keep_dollar = true };
    const char *text = ds_print_expr(f->c->arena, e, &o, &f->why);
    if (text) ds_push(f->c, &f->texts, plain(f->c, without_dollars(f->c->arena, text, strlen(text))));
    *slot = &k_part;
}

static bool is_made_up(StrView name) { return sv_starts_with_cstr(name, "$__test") || sv_starts_with_cstr(name, "dlr_"); }

static DsWalk find_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)scope;
    Found *f = (Found *)ctx;
    const AstDecl *d = *slot;
    StrView name = sv_empty();
    if (d->kind == DECL_FUNC) name = d->as.func_decl.name.name;
    if ((d->kind == DECL_LET || d->kind == DECL_VAR) && d->as.var_decl.bindings[0].pattern->kind == PAT_IDENT) {
        name = d->as.var_decl.bindings[0].pattern->as.ident.name;
    }
    if (!is_made_up(name)) return DS_GO;
    const DsPrintOptions o = { .keep_dollar = true };
    const char *text = ds_print_decl(f->c->arena, d, &o, &f->why);
    if (text) ds_push(f->c, &f->texts, plain(f->c, without_dollars(f->c->arena, text, strlen(text))));
    return DS_SKIP;
}

static int by_text(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void collect(Found *f, SourceFile *sf) {
    ds_walk_file(&(DsVisitor){ .ctx = f, .decl = find_decl, .leave_expr = find_call }, sf);
}

/* A string is only replaced as a whole. */
static char *replace_all(Arena *a, const char *text, const char *from, const char *to) {
    const size_t len = strlen(text), cut = strlen(from), put = strlen(to);
    char *out = (char *)arena_alloc(a, len * (put > cut ? put : cut) / cut + put + 1, 1);
    size_t n = 0;
    for (const char *p = text; *p;) {
        if (strncmp(p, from, cut) == 0) {
            memcpy(out + n, to, put);
            n += put;
            p += cut;
            continue;
        }
        const size_t hashes = strspn(p, "#");
        const size_t skip = p[hashes] == '"' ? string_end(p, hashes, hashes) : 1;
        memcpy(out + n, p, skip);
        n += skip;
        p += skip;
    }
    out[n] = '\0';
    return out;
}

/* The expansions in a dump: `@__swiftmacro_...`, a line, the text, a line. */
static bool read_dump(Found *f, const char *dump) {
    static const char k_line[] = "------------------------------\n";
    Arena *a = f->c->arena;
    for (const char *p = dump; (p = strstr(p, "@__swiftmacro_")) != NULL;) {
        const char *text = strstr(p, k_line);
        const char *end = text ? strstr(text + sizeof(k_line) - 1, k_line) : NULL;
        if (!end) return true;
        text += sizeof(k_line) - 1;
        p = end;
        const char *piece = without_dollars(a, text, (size_t)(end - text));
        const bool is_check = strncmp(piece, "Testing.__check", 15) == 0;
        const bool is_tag = strstr(piece, "__fromStaticMember") != NULL;
        const bool is_decl = strstr(piece, "__TestContentRecord") != NULL;
        if (!is_check && !is_tag && !is_decl) continue;
        piece = replace_all(a, replace_all(a, piece, "\"te/te.swift\"", "#fileID"), "\"te.swift\"", "#filePath");
        piece = replace_all(a, piece, "#_sourceLocation", "Testing.SourceLocation.__here()"); /* what that expands to */
        const size_t size = strlen(piece) + 80;
        char *src = (char *)arena_alloc(a, size, 1);
        snprintf(src, size, is_check ? "let x = %s\n" : is_tag ? "struct M { static var x: Tag %s }\n" : "struct M {\n%s\n}\n", piece);
        SourceFile *sf = ds_parse_or_report(a, src, "an expansion of the reference compiler");
        if (!sf) return ds_fail("it is", piece, 12);
        collect(f, sf);
    }
    return true;
}

static char *dump_of(Arena *a, const char *src) {
    char dir[] = "/tmp/ds_testing.XXXXXX", file[80], out[80], err[80], cwd[1024];
    if (!mkdtemp(dir) || !getcwd(cwd, sizeof(cwd))) return NULL;
    snprintf(file, sizeof(file), "%s/te.swift", dir);
    snprintf(out, sizeof(out), "%s/out", dir);
    snprintf(err, sizeof(err), "%s/err", dir);
    ds_write_all(file, src, strlen(src));
    const char *argv[] = { "swiftc", "-swift-version", g_mode == 5 ? "5" : "6", "-parse-as-library", "-suppress-warnings", "-typecheck", "te.swift", "-F",
                           g_frameworks, "-plugin-path", g_plugins, "-Xfrontend", "-dump-macro-expansions", NULL };
    if (chdir(dir) != 0) return NULL;
    const int status = ds_run_program(argv, out, err, 90);
    if (chdir(cwd) != 0) return NULL;
    DsText o = ds_read_all(out), e = ds_read_all(err);
    char *all = (char *)arena_alloc(a, o.len + e.len + 1, 1);
    memcpy(all, o.ptr, o.len);
    memcpy(all + o.len, e.ptr, e.len + 1);
    free(o.ptr);
    free(e.ptr);
    ds_remove_dir(dir);
    if (status == 0) return all;
    const char *error = strstr(all, "error:");
    while (error && error > all && error[-1] != '\n') error--;
    ds_fail("the reference compiler reports an error:", error ? error : all, 6);
    return NULL;
}

static bool compare(Found *ours, Found *theirs) {
    static const char *const k_sides[] = { "ours", "the reference compiler's" };
    uint32_t i = 0, j = 0, shown = 0, wrong = 0;
    if (ours->texts.count) qsort(ours->texts.items, ours->texts.count, sizeof(void *), by_text);
    if (theirs->texts.count) qsort(theirs->texts.items, theirs->texts.count, sizeof(void *), by_text);
    while (i < ours->texts.count || j < theirs->texts.count) {
        const char *a = i < ours->texts.count ? (const char *)ours->texts.items[i] : NULL;
        const char *b = j < theirs->texts.count ? (const char *)theirs->texts.items[j] : NULL;
        const int order = !a ? 1 : !b ? -1 : strcmp(a, b);
        if (order != 0) {
            wrong++;
            if (shown++ < 8) printf("  only in %s: %.700s\n", k_sides[order > 0], order < 0 ? a : b);
        }
        i += order <= 0;
        j += order >= 0;
    }
    return wrong == 0;
}

static bool run_case(const Case *t) {
    Arena arena;
    arena_init(&arena, 1 << 20);
    SourceFile *sf = ds_parse_or_report(&arena, t->src, "the program");
    bool ok = sf != NULL;
    if (ok) {
        DsCtx c;
        ds_init(&c, &arena, ds_facts_from_files(&arena, &sf, 1));
        const bool done = expand(&c, sf, t->src);
        if (t->refuse) {
            ok = false;
            for (uint32_t i = 0; i < c.refusal_count; i++) ok |= strstr(c.refusals[i].why, t->refuse) != NULL;
            for (uint32_t i = 0; !ok && i < c.refusal_count; i++) printf("  refused for another reason: %s\n", c.refusals[i].why);
            if (c.refusal_count == 0) printf("  nothing was refused\n");
        } else {
            for (uint32_t i = 0; i < c.refusal_count; i++) printf("  refused in line %u: %s\n", c.refusals[i].loc.line, c.refusals[i].why);
            Found ours = { .c = &c }, theirs = { .c = &c };
            collect(&ours, sf);
            const char *dump = dump_of(&arena, t->src);
            ok = dump && read_dump(&theirs, dump) && compare(&ours, &theirs) && done;
            if (ours.why) ok = ds_fail("cannot be printed:", ours.why, 2);
            if (theirs.texts.count == 0) ok = ds_fail("the reference compiler expanded nothing", "", 0);
            printf("%s %s (mode %d): %u expansions\n", ok ? "ok  " : "FAIL", t->name, g_mode, theirs.texts.count);
        }
    }
    if (t->refuse || !sf) printf("%s %s\n", ok ? "ok  " : "FAIL", t->name);
    arena_free(&arena);
    return ok;
}

/* ---- The same reports ---- */

static int by_line(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* Tests run at the same time and take their time: the lines are sorted, without positions and durations. */
static char *report_of(Arena *a, const char *src, const char *dir, const char *name) {
    char file[200], exe[200], out[200], err[200];
    snprintf(file, sizeof(file), "%s/%s.swift", dir, name);
    snprintf(exe, sizeof(exe), "%s/%s", dir, name);
    snprintf(out, sizeof(out), "%s/%s.out", dir, name);
    snprintf(err, sizeof(err), "%s/%s.err", dir, name);
    ds_write_all(file, src, strlen(src));
    const char *argv[] = { "swiftc", "-swift-version", g_mode == 5 ? "5" : "6", "-parse-as-library", "-suppress-warnings", "-module-name", "te", file, "-F",
                           g_frameworks, "-plugin-path", g_plugins, "-Xlinker", "-rpath", "-Xlinker", g_frameworks, "-Xlinker",
                           "-rpath", "-Xlinker", g_libraries, "-o", exe, NULL };
    if (ds_run_program(argv, out, err, 90) != 0) {
        ds_fail("the program does not compile:", ds_read_all(err).ptr, 30);
        return NULL;
    }
    const char *run[] = { exe, NULL };
    const int status = ds_run_program(run, out, err, 20);
    DsText o = ds_read_all(out), e = ds_read_all(err);
    const size_t room = o.len + e.len + 64;
    char *all = (char *)arena_alloc(a, room, 1);
    snprintf(all, room, "%s%s\nstatus %d\n", o.ptr, e.ptr, status);
    free(o.ptr);
    free(e.ptr);
    char *lines[2000];
    size_t n = 0;
    for (char *p = strtok(all, "\n"); p && n < 2000; p = strtok(NULL, "\n")) lines[n++] = p;
    qsort(lines, n, sizeof(char *), by_line);
    size_t size = 1;
    for (size_t i = 0; i < n; i++) size += strlen(lines[i]) + 1;
    char *text = (char *)arena_alloc(a, size, 1);
    size_t at = 0;
    for (size_t i = 0; i < n; i++) {
        for (const char *p = lines[i]; *p;) {
            const bool cut = strncmp(p, ".swift:", 7) == 0 || strncmp(p, " after ", 7) == 0;
            text[at++] = *p++;
            if (!cut) continue;
            for (int k = 0; k < 6; k++) text[at++] = *p++;
            while (*p && strchr("0123456789.:", *p) && !(p[0] == ':' && p[1] == ' ')) p++;
        }
        text[at++] = '\n';
    }
    text[at] = '\0';
    return text;
}

static bool check_reports(void) {
    char dir[] = "/tmp/ds_reports.XXXXXX";
    if (!mkdtemp(dir)) return false;
    Arena arena;
    arena_init(&arena, 1 << 20);
    SourceFile *sf = ds_parse_or_report(&arena, k_program, "the program");
    DsCtx c;
    ds_init(&c, &arena, ds_facts_from_files(&arena, &sf, 1));
    const char *why = NULL;
    bool ok = sf && expand(&c, sf, k_program);
    for (uint32_t i = 0; i < c.refusal_count; i++) printf("  refused: %s\n", c.refusals[i].why);
    const char *text = ok ? ds_print_file(&arena, sf, NULL, &why) : NULL;
    if (ok && !text) ok = ds_fail("cannot be printed:", why, 2);
    if (ok) {
        char *name = replace_all(&arena, text, "#fileID", "\"te/before.swift\"");
        const char *before = report_of(&arena, k_program, dir, "before");
        const char *after = report_of(&arena, name, dir, "after");
        ok = before && after;
        if (ok) after = replace_all(&arena, after, "after.swift", "before.swift");
        if (ok) {
            Found b = { .c = &c }, a = { .c = &c };
            for (char *p = strtok(replace_all(&arena, before, "\r", ""), "\n"); p; p = strtok(NULL, "\n")) ds_push(&c, &b.texts, p);
            for (char *p = strtok(replace_all(&arena, after, "\r", ""), "\n"); p; p = strtok(NULL, "\n")) ds_push(&c, &a.texts, p);
            ok = compare(&a, &b);
        }
        uint32_t issues = 0;
        for (const char *p = before; p && (p = strstr(p, "recorded an issue")) != NULL; p++) issues++;
        printf("%s reports of a program with failing tests are equal (mode %d): %u issues\n", ok ? "ok  " : "FAIL", g_mode, issues);
        ok &= issues > 20;
    }
    ds_remove_dir(dir);
    arena_free(&arena);
    return ok;
}

/* Every case runs in its own process, a few at a time, and prints its report at once at the end. */
int main(int argc, char **argv) {
    if (!find_toolchain()) return ds_fail("the toolchain was not found", "", 0), 1;
    const uint32_t count = DS_COUNT(k_cases);
    uint32_t failed = 0, cases = 0, running = 0;
    const uint32_t all = 2 * (count + 1); /* every case and the reports, in both modes */
    for (uint32_t i = 0; i < all || running > 0;) {
        const bool more = i < all && running < DS_PARALLEL;
        if (more) {
            const uint32_t k = i / 2;
            g_mode = i++ % 2 ? 5 : 6;
            const char *name = k < count ? k_cases[k].name : "reports";
            if (argc > 1 && !strstr(name, argv[1])) continue;
            fflush(NULL);
            const pid_t pid = fork();
            if (pid == 0) {
                static char buffer[1 << 20];
                setvbuf(stdout, buffer, _IOFBF, sizeof(buffer));
                const bool ok = k < count ? run_case(&k_cases[k]) : check_reports();
                fflush(NULL);
                _exit(ok ? 0 : 1);
            }
            if (pid < 0) return 1;
            cases++;
            running++;
            continue;
        }
        int status = 0;
        if (wait(&status) < 0) break;
        running--;
        if (WIFSIGNALED(status)) printf("FAIL a case was killed by signal %d\n", WTERMSIG(status));
        failed += status != 0;
    }
    printf("SUMMARY testing: %u runs, %u passed, %u failed\n", cases, cases - failed, failed);
    return failed > 0;
}
