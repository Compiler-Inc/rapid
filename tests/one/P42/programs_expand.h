/* Programs that must print the same after the expansion of their declarations, with the capabilities to be noted. The
 * first file has the top-level code. */
{.name = "wrappers of the module", .caps = "wrappers", .files = {
"struct S {\n"
"  @Doubled var a = 3\n"
"  @Doubled var b: Int\n"
"  @Names.Upper var c = \"x\"\n"
"}\n"
"var s = S(b: 5)\n"
"print(s.a, s.b, s.c)\n"
"s.a = 10; s.c = \"why\"\n"
"print(s.a, s.b, s.c)\n",
"@propertyWrapper struct Doubled {\n"
"  private var v: Int\n"
"  init(wrappedValue: Int) { v = wrappedValue * 2 }\n"
"  var wrappedValue: Int { get { v } set { v = newValue * 2 } }\n"
"}\n"
"enum Names {\n"
"  @propertyWrapper struct Upper {\n"
"    var wrappedValue: String { didSet { print(\"was\", oldValue) } }\n"
"  }\n"
"}\n"}},
{.name = "wrappers of a library", .caps = "wrappers", .library = true, .files = {
"import Lib\n"
"struct S {\n"
"  @Clamped var a = 30\n"
"  @Clamped(top: 20) var b = 30\n"
"  @Shared var c: String = \"x\"\n"
"  @Space.Fixed var d\n"
"  @Kept var e: Int?\n"
"}\n"
"var s = S()\n"
"let t = s\n"
"print(s.a, s.b, s.c, s.d, s.$a, s.$b, s.e as Any)\n"
"s.a = 4; s.b = 19; s.c = \"y\"\n"
"print(s.a, s.b, s.c, s.d, s.$a, s.$b, t.a, t.c, t.$c.wrappedValue)\n"}},
{.name = "derived members", .caps = "derived codable", .files = {
"import Foundation\n"
"let p = Point(x: 1, y: 2)\n"
"print(p == Point(x: 1, y: 2), p == Point(x: 1, y: 3), Set([p, p]).count)\n"
"print(Kind.allCases, Kind.a == Kind.b, Kind.a < Kind.b)\n"
"let data = try JSONEncoder().encode([Shape.circle(r: 2), .none])\n"
"print(String(decoding: data, as: UTF8.self))\n"
"print(try JSONDecoder().decode([Shape].self, from: data))\n"
"let q = try JSONDecoder().decode(Point.self, from: Data(\"{\\\"x\\\":4,\\\"y\\\":5}\".utf8))\n"
"print(q)\n",
"struct Point: Hashable { var x: Int; var y: Int }\n"
"extension Point: Codable {}\n"
"enum Kind: CaseIterable, Comparable { case a, b }\n",
"enum Shape: Codable, Equatable { case circle(r: Double), none }\n"}},
{.name = "derived members and observers", .caps = "derived", .files = {
"struct P: Equatable {\n"
"  var x = 1 { didSet { print(\"x\", oldValue, x) } }\n"
"  var y = 2\n"
"}\n"
"var a = P(); let b = P()\n"
"a.x = 5\n"
"print(a == b)\n"
"a.x = 1\n"
"print(a == b)\n"}},
{.name = "wrapped and derived", .caps = "wrappers derived", .files = {
"@propertyWrapper struct W: Equatable { var wrappedValue: Int }\n"
"struct S: Equatable { @W var a = 1; var b = 2 }\n"
"var s = S()\n"
"print(s == S())\n"
"s.a = 9\n"
"print(s == S(), s.a)\n"}},
{.name = "lazy", .caps = "accessors", .files = {
"final class C {\n"
"  lazy var x: Int = { print(\"made\"); return n + 1 }()\n"
"  var n = 1\n"
"}\n"
"let c = C()\n"
"c.n = 4\n"
"print(c.x, c.x)\n"
"c.x = 9\n"
"print(c.x)\n"}},
{.name = "lazy and observed properties", .caps = "accessors derived", .files = {
"final class C {\n"
"  lazy var x: Int = 1 { didSet { print(\"x\", oldValue) } }\n"
"  var y = 2 { willSet { print(\"y\", newValue) } didSet { print(y, oldValue) } }\n"
"}\n"
"struct P: Equatable { var a = 1 { didSet { print(\"a\") } } }\n"
"let c = C(); var p = P()\n"
"c.x = 5; c.y = 6; p.a = 3\n"
"print(c.x, c.y, p == P())\n"}},
{.name = "conformances of a library that nobody writes", .caps = "derived", .library = true, .files = {
"import Lib\n"
"struct Member: Hashable { var plan: Plan; var grade: Grade? }\n"
"enum Offer: Equatable { case none, some(Plan, [Grade]) }\n"
"let a = Member(plan: .free, grade: .high), b = Member(plan: .free, grade: .low)\n"
"print(a == b, a == a, a.hashValue == a.hashValue, Set([a, b, a]).count)\n"
"print(Offer.some(.paid, [.low]) == .some(.paid, [.low]), Offer.some(.paid, []) == .none)\n"}},
{.name = "coding keys and a class with a protocol of a library", .caps = "derived codable", .library = true, .files = {
"import Foundation\n"
"import Lib\n"
"struct T { var a: Int; var b: String? }\n"
"extension T: Encodable {}\n"
"final class K: Named, Decodable { var name = \"n\"; let v: Int }\n"
"enum E: Named, Hashable { case one(Int); var name: String { \"e\" } }\n"
"print(String(decoding: try JSONEncoder().encode(T(a: 1, b: nil)), as: UTF8.self))\n"
"let k = try JSONDecoder().decode(K.self, from: Data(\"{\\\"name\\\":\\\"x\\\",\\\"v\\\":3}\".utf8))\n"
"print(k.name, k.v, E.one(1) == E.one(1), E.one(1) == E.one(2))\n"}},
{.name = "short forms", .caps = "", .files = {
"final class C {\n"
"  var o: Int? = 3\n"
"  func f() -> () -> Int {\n"
"    return { [weak self] in\n"
"      guard let self else { return -1 }\n"
"      if let o = self.o { return o }\n"
"      return 0\n"
"    }\n"
"  }\n"
"}\n"
"func g(_ x: Int?, _ y: Int?) -> Int {\n"
"  guard let x, var y else { return -1 }\n"
"  y += 1\n"
"  var n = 0\n"
"  let h = { [n] in n }\n"
"  n = 5\n"
"  while let x = Optional(x), n < 7 { n += x }\n"
"  return x + y + n + h()\n"
"}\n"
"var c: C? = C()\n"
"let f = c!.f()\n"
"print(f(), g(1, 2), g(nil, 1))\n"
"c = nil\n"
"print(f())\n"}},
{.name = "generic wrapper", .caps = "wrappers", .files = {
"struct Outer { @Box var v: [Int] = [1]; @Box var w: Int? }\n"
"var o = Outer(w: 4)\n"
"o.v.append(2); o.w = nil\n"
"print(o.v, o.w as Any)\n",
"@propertyWrapper struct Box<T> { var wrappedValue: T }\n"}},
{.name = "derived in a generic type", .caps = "derived", .files = {
"struct Pair<A: Equatable, B: Equatable>: Equatable { var a: A; var b: B? }\n"
"print(Pair(a: 1, b: \"x\") == Pair(a: 1, b: \"x\"), Pair(a: 1, b: \"x\") == Pair(a: 1, b: nil))\n"}},
{.name = "derived in a nested type with an enum of another file", .caps = "derived", .files = {
"struct Outer { struct In: Hashable { var n = 1; var m: Mode = .on } }\n"
"print(Outer.In() == Outer.In(n: 2), Outer.In() == Outer.In())\n",
"enum Mode { case on, off }\n"}},
/* The types are written, since our tree leaves out those of observed properties and then is no source any more. */
{.name = "observable class in the second file, derived in the first", .caps = "derived observation", .files = {
"struct K: Hashable { var a = 1 }\n"
"print(K() == K(a: 1), use())\n",
"import Observation\n"
"enum Space { @Observable final class M { var n: Int = 1; @ObservationIgnored var k = 2 } }\n"
"func use() -> Int { let m = Space.M(); m.n += 5; m.k += 1; return m.n * m.k }\n"}},
{.name = "observable class", .caps = "observation", .files = {
"import Observation\n"
"@Observable final class Model {\n"
"  var name: String = \"a\"\n"
"  var count: Int = 1\n"
"  init() {}\n"
"}\n"
"let m = Model()\n"
"withObservationTracking { print(m.name) } onChange: { print(\"changes\") }\n"
"m.count = 2\n"
"m.name = \"b\"\n"
"print(m.name, m.count)\n"}, .may_refuse = "what an attribute refers to"},
