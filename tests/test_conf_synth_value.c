/* Derived members of Equatable, Hashable, Comparable, CaseIterable, RawRepresentable and CodingKey: they must do what
 * those of the reference compiler do. See conf_synth_harness.h for how this runs. */

#define CONF_STUB_CODABLE
#include "conf_synth_harness.h"
#include <time.h>

/* `Loud` prints whenever it is compared or hashed, which shows the order and what is skipped. */
#define HELPERS \
    "func hashes<T: Hashable>(_ x: T) -> String {\n" \
    "    var h = Hasher(); x.hash(into: &h); return \"\\(x.hashValue) \\(h.finalize())\"\n" \
    "}\n" \
    "func pairs<T: Equatable>(_ all: [T]) { for x in all { print(all.map { x == $0 ? 1 : 0 }) } }\n" \
    "func order<T: Comparable>(_ all: [T]) {\n" \
    "    for x in all { print(all.map { (x < $0 ? 1 : 0) + (x <= $0 ? 2 : 0) + (x > $0 ? 4 : 0) + (x >= $0 ? 8 : 0) }) }\n" \
    "}\n" \
    "struct Loud: Hashable, Comparable {\n" \
    "    var n: Int\n" \
    "    init(_ n: Int) { self.n = n }\n" \
    "    static func == (a: Loud, b: Loud) -> Bool { print(\"eq\", a.n, b.n); return a.n == b.n }\n" \
    "    static func < (a: Loud, b: Loud) -> Bool { print(\"lt\", a.n, b.n); return a.n < b.n }\n" \
    "    func hash(into h: inout Hasher) { print(\"hash\", n); h.combine(n) }\n" \
    "}\n"

static const ConfCase k_cases[] = {
    { .name = "helpers", .decls = HELPERS, .body = "print(Loud(1) == Loud(2))" },

    /* ---- Structs ---- */
    { .name = "empty_struct", .decls = "struct A0: Hashable {}", .body = "print(A0() == A0(), hashes(A0()))" },
    { .name = "fields",
      .decls = "struct A1: Hashable {\n"
               "    var x: Int; let y = \"why\"; var z: [Double]?\n"
               "    static let s = 1\n"
               "    var c: Int { x * 2 }\n"
               "    var w: Set<String> = [], d: [String: Int] = [:]\n"
               "    var o = 3 { didSet { print(\"set\", o) } }\n"
               "    var (p, q) = (1, \"q\")\n"
               "    let i, j: UInt8\n"
               "}",
      .body = "let a = A1(x: 1, z: [1, 2.5], w: [\"a\"], d: [\"k\": 1], p: 1, q: \"q\", i: 1, j: 2)\n"
              "var all = [a, a, a, a, a, a, a]\n"
              "all[1].x = 2; all[2].z = nil; all[3].w = []; all[4].o = 9; all[5].q = \"r\"; all[6].d = [\"k\": 2]\n"
              "pairs(all)\nfor x in all { print(hashes(x)) }",
      .has = { "guard a.x == b.x else", "a.q == b.q", "hasher.combine(self.y)" }, .hasnt = { "a.c", "a.s " } },
    { .name = "field_order",
      .decls = "struct A2: Hashable { var a: Loud; var b: Loud; var hasher: Loud }",
      .body = "let x = A2(a: Loud(1), b: Loud(2), hasher: Loud(3))\n"
              "print(x == x)\nvar y = x; y.b = Loud(5); print(x == y)\ny = x; y.a = Loud(7); print(y == x)\nprint(hashes(x))" },
    { .name = "references",
      .decls = "final class C3: Hashable {\n"
               "    let id: Int; init(_ id: Int) { self.id = id }\n"
               "    static func == (a: C3, b: C3) -> Bool { a.id == b.id }\n"
               "    func hash(into h: inout Hasher) { h.combine(id) }\n"
               "}\n"
               "struct A3: Hashable { weak var w: C3?; unowned var u: C3; var s: C3 }",
      .body = "let a = C3(1), b = C3(2), c = C3(1)\n"
              "pairs([A3(w: a, u: a, s: a), A3(w: b, u: a, s: a), A3(w: nil, u: a, s: a), A3(w: c, u: c, s: c)])\n"
              "print(hashes(A3(w: a, u: b, s: c)), hashes(A3(w: nil, u: b, s: c)))\nwithExtendedLifetime((a, b, c)) {}" },
    { .name = "keyword_names",
      .decls = "struct A4: Hashable { var `default`: Int; var `self`: Int; var `in`: Int; var `func`: Int }\n"
               "enum A5: String, CaseIterable { case `default`, `self`, `init`, `in`, a }\n"
               "enum A6: Hashable, CaseIterable { case `default`, `self`, `init`, none, some }\n"
               "enum A7: Hashable { case `default`(Int), `self`(Int), none }",
      .body = "print(A4(default: 1, self: 2, in: 3, func: 4) == A4(default: 1, self: 2, in: 3, func: 5))\n"
              "print(hashes(A4(default: 1, self: 2, in: 3, func: 4)))\n"
              "print(A5.allCases.map(\\.rawValue), A5(rawValue: \"init\") as Any, A5(rawValue: \"zz\") as Any)\n"
              "pairs(A6.allCases); print(A6.allCases.map { hashes($0) })\n"
              "pairs([A7.default(1), .self(1), .none, .default(2)]); print(hashes(A7.`self`(4)))" },
    { .name = "generic_struct",
      .decls = "struct G1<T> { var t: T; var u: [T]; var v: T? }\n"
               "extension G1: Equatable where T: Equatable {}\n"
               "extension G1: Hashable where T: Hashable {}\n"
               "struct G2<K: Hashable, V: Hashable>: Hashable { var d: [K: V]; var e: Result<K, G2E>; struct In: Hashable { var k: K } }\n"
               "enum G2E: Error, Hashable { case bad(Int) }\n"
               "struct G3<C: Collection>: Equatable where C: Equatable, C.Element: Hashable { var c: C; var e: Set<C.Element> }",
      .body = "pairs([G1(t: 1, u: [2], v: nil), G1(t: 1, u: [2], v: 3), G1(t: 2, u: [2], v: nil)])\n"
              "print(hashes(G1(t: \"a\", u: [\"b\"], v: \"c\")), G1(t: 1.5, u: [], v: nil) == G1(t: 1.5, u: [], v: 2))\n"
              "print(hashes(G2(d: [1: \"x\"], e: .success(1))), hashes(G2<Int, Int>(d: [:], e: .failure(.bad(2)))))\n"
              "print(hashes(G2<Int, Int>.In(k: 4)), G2<Int, Int>.In(k: 4) == G2<Int, Int>.In(k: 5))\n"
              "print(G3(c: [1, 2], e: [1]) == G3(c: [1, 2], e: [1]), G3(c: [1, 2], e: [1]) == G3(c: [1, 2], e: [2]))" },
    { .name = "nested",
      .decls = "public struct N1 {\n"
               "    private struct In: Hashable { var a = 1 }\n"
               "    fileprivate enum Kind: Hashable { case a, b(Int) }\n"
               "    struct Deep { enum K: String { case x, y } }\n"
               "    static func run() {\n"
               "        print(In() == In(a: 2), hashes(In()))\n"
               "        pairs([Kind.a, .b(1), .b(2)]); print(hashes(Kind.b(1)))\n"
               "    }\n"
               "}\n"
               "extension N1 { struct Later: Hashable { var k: Kind2; enum Kind2: Hashable { case p(Int), q } } }\n"
               "extension N1.Deep.K: CaseIterable {}\n"
               "extension N1.Later.Kind2: Comparable {}\n"
               "public extension N1 { struct Open: Hashable { var x: Int }; enum OpenKind: Int { case one = 1 } }\n"
               "private extension N1 { struct Shut: Hashable { var x: Int } }",
      .body = "N1.run()\nprint(N1.Later(k: .q) == N1.Later(k: .p(1)), hashes(N1.Later(k: .q)))\n"
              "print(N1.Deep.K.allCases, N1.Deep.K(rawValue: \"y\") as Any)\norder([N1.Later.Kind2.p(1), .q, .p(0)])\n"
              "print(hashes(N1.Open(x: 1)), N1.OpenKind.one.rawValue, hashes(N1.Shut(x: 2)))",
      .has = { "fileprivate func hash(into", "public func hash(into", "public init?(rawValue" } },
    { .name = "through_protocols",
      .decls = "struct T1: T1P { var x: Int }\nenum T2: T2P { case a, b }\nstruct T3: T1P & Sendable { var y: String }\n"
               "typealias T4A = T1P & Comparable\nenum T4: T4A { case a(Int), b }",
      .other = "protocol T0P: Hashable {}\nprotocol T1P: T0P {}\nprotocol T2P: CaseIterable, Equatable {}",
      .body = "print(T1(x: 1) == T1(x: 2), hashes(T1(x: 1)), T2.allCases, hashes(T3(y: \"s\")))\norder([T4.a(1), .b, .a(2)])" },
    { .name = "inheritance_scope",
      .decls = "class OtherScope<T> { typealias SharedMark = T }\n"
               "struct Marked: SharedMark { let value: Int }\n"
               "struct TaggedScope { typealias LocalMark = SharedMark\n"
               "    struct Nested: LocalMark { typealias LocalMark = Int; let value: LocalMark } }",
      .other = "protocol SharedMark: Equatable {}",
      .body = "print(Marked(value: 1) == Marked(value: 2))\n"
              "print(TaggedScope.Nested(value: 3) == TaggedScope.Nested(value: 3))",
      .has = { "// Marked: Equatable (implied)", "// Nested: Equatable (implied)" } },
    { .name = "same_names",
      .decls = "private struct Dup: Hashable { var x: Int }\n"
               "struct U2 { enum Kind: Hashable { case a(Int) }; struct Box: Hashable { var k: Kind } }\n"
               "struct U3 { struct Kind {}; enum Box { case p, q }; struct Other: Hashable { var b: Box; var d: U2.Box } }\n"
               "typealias U4 = U2\nstruct U5: Hashable { var k: U4.Kind; var l: [U4.Kind?] }",
      .other = "private enum Dup: Comparable { case a(Int), b }\nfunc otherDup() { order([Dup.a(1), .b]) }",
      .body = "print(Dup(x: 1) == Dup(x: 2), hashes(Dup(x: 1))); otherDup()\n"
              "let k = U2.Kind.a(1); print(hashes(U3.Other(b: .q, d: .init(k: k))), hashes(U5(k: k, l: [k, nil])))" },
    { .name = "local_types",
      .decls = "func local1(_ t: Int) {\n"
               "    struct L: Hashable { var t: Int; var k: K }\n"
               "    enum K: Hashable, CaseIterable, Comparable { case a, b }\n"
               "    enum R: Int { case z = 4, y }\n"
               "    print(L(t: t, k: .a) == L(t: t, k: .b), hashes(L(t: t, k: .a)), K.allCases.count, K.a < K.b)\n"
               "    print(R(rawValue: 5)!.rawValue, R(rawValue: 6) == nil, R.z.rawValue)\n"
               "    let f = { struct M: Equatable { var x = 1 }; print(M() == M(x: 2)) }; f()\n"
               "}",
      .body = "local1(1)" },

    /* ---- Enums ---- */
    { .name = "plain_enums",
      .decls = "enum E1 { case only }\nenum E2 { case a, b, c; case d }\nenum E3 {}\nextension E3: Hashable {}\n"
               "enum E4: Hashable { case x, y }\nenum E5 { case p, q }\nextension E5: Hashable {}\nenum E6: Error { case f, g }",
      .body = "print(E1.only == .only, hashes(E1.only))\nlet all: [E2] = [.a, .b, .c, .d]; pairs(all); print(all.map { hashes($0) })\n"
              "pairs([E4.x, .y]); print(hashes(E4.y)); pairs([E5.p, .q]); print(hashes(E5.q), hashes(E6.g))\n"
              "print(([] as [E3]) == [])",
      .has = { "// E2: Equatable (implied) in the type", "__derived_enum_equals", "index_a == index_b" } },
    { .name = "payload_enums",
      .decls = "public enum F1: Hashable { case a; case b(Int); case c(x: Int, y: String); case d(_ k: Int, Bool); case e }\n"
               "enum F2: Hashable { case one(Loud, Loud) }\n"
               "enum F3: Hashable { case a(Loud, Loud), b(Loud), c }\n"
               "enum F4: Hashable { case o(Int?), t([Int: String]), n(Never) }\n"
               "indirect enum F5<A> { case leaf(A), node(F5, F5), none }\n"
               "extension F5: Equatable where A: Equatable {}\nextension F5: Hashable where A: Hashable {}\n"
               "enum F6 { case x(Int); indirect case y(F6, F6) }\nextension F6: Hashable {}",
      .body = "let f: [F1] = [.a, .b(1), .b(2), .c(x: 1, y: \"a\"), .c(x: 1, y: \"b\"), .c(x: 2, y: \"a\"), .d(1, true), .d(1, false), .e]\n"
              "pairs(f); print(f.map { hashes($0) })\n"
              "print(F2.one(Loud(1), Loud(2)) == .one(Loud(1), Loud(3)), F2.one(Loud(1), Loud(2)) == .one(Loud(4), Loud(2)))\n"
              "print(hashes(F2.one(Loud(1), Loud(2))))\n"
              "print(F3.a(Loud(1), Loud(2)) == .a(Loud(1), Loud(2)), F3.a(Loud(1), Loud(2)) == .b(Loud(1)), F3.b(Loud(8)) == .c)\n"
              "print(hashes(F3.a(Loud(1), Loud(2))), hashes(F3.c))\n"
              "pairs([F4.o(nil), .o(1), .t([1: \"a\"]), .t([:])]); print(hashes(F4.o(nil)), hashes(F4.t([1: \"a\"])))\n"
              "let t: [F5<Int>] = [.leaf(1), .node(.leaf(1), .none), .none, .node(.leaf(1), .leaf(2))]\n"
              "pairs(t); print(t.map { hashes($0) })\nprint(F5.leaf(1.5) == .leaf(1.5))\n"
              "pairs([F6.x(1), .y(.x(1), .x(2)), .y(.x(1), .x(3))]); print(hashes(F6.y(.x(1), .x(2))))" },
    { .name = "comparable",
      .decls = "enum H1: Comparable { case a, b, c }\nenum H2: Comparable { case a(Loud, Loud), b, c(Loud), d }\n"
               "enum H3: Comparable { case only(Int, String) }\nenum H4: Comparable { case one }\n"
               "enum H5: Comparable, CaseIterable { case z, y, x }\nenum H6: Hashable { case a(Int), b }\nextension H6: Comparable {}",
      .body = "order([H1.a, .b, .c])\norder([H2.a(Loud(1), Loud(2)), .a(Loud(1), Loud(3)), .a(Loud(0), Loud(9)), .b, .c(Loud(1)), .d])\n"
              "order([H3.only(1, \"a\"), .only(1, \"b\"), .only(0, \"c\")]); order([H4.one]); order(H5.allCases)\n"
              "print(H5.allCases.sorted()); order([H6.b, .a(1), .a(2)])",
      .has = { "__derived_enum_less_than", "guard l0 == r0 else" } },
    { .name = "case_iterable",
      .decls = "public enum I1: CaseIterable { case a, b }\nenum I2: Int, CaseIterable { case x = 3, y }\nenum I3 { case p }\n"
               "extension I3: CaseIterable {}\nenum I4: CaseIterable {}",
      .body = "print(I1.allCases, I2.allCases.map(\\.rawValue), I3.allCases, I4.allCases.count, I1.AllCases.self, I1.allCases.last!)" },

    /* ---- Raw values ---- */
    { .name = "raw_strings",
      .decls = "enum S1: String, CaseIterable { case a, b = \"bee\", c = \"q\\\"\\\\\\n\\u{e9}\", d = #\"r\\n\"#, e = \"\"\n case straße }\n"
               "typealias S2T = String\nenum S2: S2T { case a, b }\nenum S3: Swift.String { case only }",
      .body = "for x in S1.allCases { print(x.rawValue, S1(rawValue: x.rawValue)! == x, hashes(x)) }\n"
              "print(S1(rawValue: \"a \") as Any, S1(rawValue: \"q\\\"\\\\\\ne\\u{301}\") as Any)\n"
              "print(S2(rawValue: \"b\") as Any, S3(rawValue: \"only\") as Any, S3(rawValue: \"\") as Any, S2.RawValue.self)",
      .hasnt = { "__derived", "hash(into" } },
    { .name = "raw_numbers",
      .decls = "enum J1: Int, CaseIterable { case a, b, c = -5, d, e, f, g = 0x1F, h, i = 1_000, j }\n"
               "enum J2: UInt8 { case lo = 254, hi }\nenum J3: Int64 { case min = -9_223_372_036_854_775_808, next, max = 0x7FFF_FFFF_FFFF_FFFF }\n"
               "enum J4: UInt64 { case big = 18_446_744_073_709_551_614, top }\nenum J5: Double, CaseIterable { case a = 1.5, b = 2, c, d = -1, e, f = 1e3 }\n"
               "enum J6: Float { case z, o }\nenum J7: Int { case only = 0b11, next, oct = 0o17, more }",
      .body = "print(J1.allCases.map(\\.rawValue), (-6...2).map { J1(rawValue: $0) as Any })\n"
              "print(J2.hi.rawValue, J2(rawValue: 254) as Any, J3.min.rawValue, J3.next.rawValue, J3.max.rawValue, J4.top.rawValue)\n"
              "print(J5.allCases.map(\\.rawValue), J5(rawValue: 3) as Any, J5(rawValue: 0) as Any, J5(rawValue: .nan) as Any)\n"
              "print(J6.o.rawValue, J6(rawValue: -0.0) as Any, J7.more.rawValue, J7.next.rawValue, hashes(J7.oct))" },
    { .name = "raw_others",
      .decls = "enum K1: Character { case a = \"a\", e = \"\\u{e9}\" }\nenum K2: Unicode.Scalar { case x = \"x\" }\n"
               "struct K3R: ExpressibleByStringLiteral, Equatable {\n"
               "    var s: String; init(stringLiteral v: String) { print(\"literal\", v); s = v }\n"
               "    static func == (a: K3R, b: K3R) -> Bool { print(\"raw eq\", a.s, b.s); return a.s == b.s }\n"
               "}\nenum K3: K3R { case p = \"p\", q = \"q\" }",
      .body = "print(K1(rawValue: \"e\\u{301}\") as Any, K1.a.rawValue, K1(rawValue: \"b\") as Any, K2(rawValue: \"x\") as Any)\n"
              "print(K3(rawValue: \"q\") as Any, K3.p.rawValue.s, K3.p == K3.q)\nprint(K3(rawValue: \"zz\") as Any)" },
    { .name = "coding_keys",
      .decls = "enum L1: CodingKey { case a, `default`, longName }\nenum L2: String, CodingKey { case a, b = \"bb\" }\n"
               "enum L3: Int, CodingKey { case a, b = 7 }\nenum L4: CodingKey {}\nprivate enum L5: String, CodingKey, CaseIterable { case one }\n"
               "extension L6: CodingKey {}\nenum L6 { case z }\n"
               "func keys<K: CodingKey>(_ t: K.Type, _ names: [String]) {\n"
               "    for n in names { let k = K(stringValue: n); print(n, k?.stringValue as Any, k?.intValue as Any) }\n"
               "    for i in [0, 1, 7] { let k = K(intValue: i); print(i, k?.stringValue as Any, k?.intValue as Any) }\n"
               "}",
      .body = "keys(L1.self, [\"a\", \"default\", \"longName\", \"x\"]); keys(L2.self, [\"a\", \"b\", \"bb\"]); keys(L3.self, [\"a\", \"b\", \"7\"])\n"
              "keys(L4.self, [\"a\"]); keys(L5.self, [\"one\"]); keys(L6.self, [\"z\"])\nprint(hashes(L1.a), L1.a, L3.b)" },

    /* ---- Members that are written by hand ---- */
    { .name = "written",
      .decls = "struct W1: Hashable { var x: Int; static func == (a: W1, b: W1) -> Bool { true } }\n"
               "struct W2: Hashable { var x: Int; func hash(into h: inout Hasher) { h.combine(99) } }\n"
               "struct W3: Hashable { var x: Int }\nextension W3 { static func == (a: Self, b: Self) -> Bool { a.x % 2 == b.x % 2 } }\n"
               "struct W4: Hashable { var x: Int }\nfunc == (a: W4, b: W4) -> Bool { print(\"global\"); return true }\n"
               "struct W5: Hashable { var x: Int; static func == (a: W5, b: Int) -> Bool { false } }\n"
               "enum W6: Hashable { case a(Int), b; static func == (a: W6, b: W6) -> Bool { true } }\n"
               "enum W7: CaseIterable { case a, b; static var allCases: [W7] { [.b] } }\n"
               "enum W8: String { case a, b; init?(rawValue: String) { self = .b } }\n"
               "enum W9: String { case a, b; var rawValue: String { \"same\" } }\n"
               "enum WA: Comparable { case a, b; static func < (l: WA, r: WA) -> Bool { false } }\n"
               "enum WB: CodingKey { case a, b; var stringValue: String { \"mine\" } }\n"
               "enum WC: Equatable { case a, b; static func == (a: WC, b: WC) -> Bool { true } }",
      .body = "print(W1(x: 1) == W1(x: 2), hashes(W1(x: 1)), hashes(W2(x: 1)), W2(x: 1) == W2(x: 2), W3(x: 1) == W3(x: 3))\n"
              "func same<T: Equatable>(_ a: T, _ b: T) -> Bool { a == b }\n"
              "print(same(W4(x: 1), W4(x: 2)), same(W5(x: 1), W5(x: 2)), same(W6.a(1), .b), hashes(W6.a(1)), W7.allCases)\n"
              "print(W8(rawValue: \"a\") as Any, W8.a.rawValue, W9.a.rawValue, W9(rawValue: \"b\") as Any, same(W9.a, .b), WA.a < WA.b)\n"
              "print(WB.a.stringValue, WB(stringValue: \"b\") as Any, WB(stringValue: \"mine\") as Any, same(WC.a, .b), hashes(WC.b))" },
    { .name = "old_hash_value",
      .decls = "struct V1: Hashable { var x: Int; var hashValue: Int { print(\"value\"); return x + 1 } }",
      .body = "print(hashes(V1(x: 1)), V1(x: 1) == V1(x: 1))", .has = { "hasher.combine(self.hashValue)" } },
    { .name = "protocol_defaults",
      .decls = "protocol X1P: Hashable { var key: Int { get } }\n"
               "extension X1P { static func == (a: Self, b: Self) -> Bool { a.key == b.key }\n func hash(into h: inout Hasher) { h.combine(key) } }\n"
               "struct X1: X1P { var key: Int; var other: Int }",
      .body = "print(X1(key: 1, other: 2) == X1(key: 1, other: 3), hashes(X1(key: 1, other: 2)))", .hasnt = { "__derived", "hash(into" } },
    { .name = "raw_structs",
      .decls = "struct Y1: RawRepresentable, Hashable { var rawValue: Int; var extra = 0; init(rawValue: Int) { self.rawValue = rawValue } }\n"
               "struct Y2: OptionSet { let rawValue: Int; static let a = Y2(rawValue: 1) }",
      .body = "var y = Y1(rawValue: 1); y.extra = 5\nprint(y == Y1(rawValue: 1), hashes(y) == hashes(Y1(rawValue: 1)), hashes(y), Y2.a == [])",
      .hasnt = { "__derived", "hash(into" } },
    { .name = "isolation",
      .decls = "@MainActor struct Z1: Hashable { let x: Int }\n@MainActor enum Z2: String, CaseIterable { case a, b }\n"
               "nonisolated struct Z3: Hashable { var x: Int }\n@available(macOS 14, *) public struct Z4: Hashable { public var x: Int }\n@MainActor struct Z5: @MainActor Hashable { var x: Int }\n"
               "func anywhere<T: Hashable & Sendable>(_ t: T) -> String { hashes(t) }\nnonisolated func every() -> [Z2] { Z2.allCases }",
      .body = "print(anywhere(Z1(x: 1)), every(), anywhere(Z2.b), anywhere(Z3(x: 2)), hashes(Z4(x: 3)))\nMainActor.assumeIsolated { print(hashes(Z5(x: 1)), Z5(x: 1) == Z5(x: 2)) }",
      .has = { "nonisolated func hash(into", "@MainActor func hash(into" } },
    { .name = "limited_cases",
      .decls = "enum O1: String { case a\n@available(macOS 99, *) case b\ncase c }\n"
               "enum O2: Int { case a\n@available(macOS 99, *) case b\ncase c }\n"
               "enum O3: Hashable { case a\n@available(macOS 99, *) case b\ncase c }",
      .body = "for s in [\"a\", \"b\", \"c\"] { print(O1(rawValue: s) as Any) }\nfor i in 0...3 { print(O2(rawValue: i) as Any) }\n"
              "print(O1.c.rawValue, O2.c.rawValue, hashes(O3.c), O3.a == .c)",
      .has = { "guard #available(macOS 99.0.0, *) else" } },
    { .name = "exported",
      .decls = "public enum Q1: String { case a, b }\n@usableFromInline enum Q2: Int { case a }\nenum Q3 { public enum Q4: Int { case z } }\n"
               "@available(macOS 14, *) public enum Q5: Int, CaseIterable, CodingKey { case a = 4 }",
      .body = "print(Q1(rawValue: \"b\") as Any, Q2.a.rawValue, Q3.Q4(rawValue: 0) as Any, Q5.allCases, Q5.a.stringValue, Q5.a.intValue as Any)",
      .has = { "@inlinable public init?(rawValue", "@inlinable get", "@available(macOS 14, *)\npublic typealias AllCases" } },
    { .name = "lazy_storage",
      .decls = "struct U1: Hashable { var x: Int; lazy var l = 3; init(x: Int) { self.x = x } }",
      .body = "var a = U1(x: 1); let b = a; a.l = 9; print(a == b, hashes(a) == hashes(b), hashes(b))", .hasnt = { ".l " } },
    { .name = "generic_member_eq",
      .decls = "struct GM1<T> { var x: T }\n"
               "extension GM1: Equatable where T: Equatable {\n"
               "    static func == <U>(lhs: GM1<U>, rhs: GM1<U>) -> Bool { true }\n"
               "}\n"
               "struct GM2<T: Equatable> { var x: T }\n"
               "extension GM2: Equatable {\n"
               "    static func == <U: Equatable>(lhs: GM2<U>, rhs: GM2<U>) -> Bool { lhs.x == rhs.x }\n"
               "}",
      .body = "func eq<X: Equatable>(_ a: X, _ b: X) -> Bool { a == b }\n"
              "print(eq(GM1(x: 1), GM1(x: 2)), eq(GM2(x: 1), GM2(x: 1)), eq(GM2(x: 1), GM2(x: 2)))" },
    { .name = "cond_ext_unrelated_proto",
      .decls = "protocol UnrelMap: Collection { associatedtype Value }\n"
               "struct CondBox<C: Collection> { var head: C.Element; var tail: C }\n"
               "extension CondBox: Equatable where C: Equatable, C.Element: Equatable {}\n"
               "extension CondBox where C: UnrelMap, C.Value: Equatable {\n"
               "    static func == (lhs: CondBox, rhs: CondBox) -> Bool { false }\n"
               "}",
      .body = "func eq<X: Equatable>(_ a: X, _ b: X) -> Bool { a == b }\n"
              "print(eq(CondBox(head: 1, tail: [2]), CondBox(head: 1, tail: [2])),\n"
              "      eq(CondBox(head: 1, tail: [2]), CondBox(head: 1, tail: [3])))" },
};

static const ConfRefusal k_refusals[] = {
    { .name = "foreign field", .decls = "struct R1: Equatable { var u: Stamp }", .why = "is not known" },
    { .name = "foreign payload", .decls = "enum R2: Hashable { case a(Stamp) }", .why = "is not known" },
    { .name = "closure field", .decls = "struct R3: Equatable { var f: () -> Void }", .why = "is not Equatable" },
    { .name = "tuple field", .decls = "struct R4: Equatable { var t: (Int, Int) }", .why = "is not Equatable" },
    { .name = "existential", .decls = "protocol P5 {}\nstruct R5: Equatable { var t: any P5 }", .why = "is not Equatable" },
    { .name = "other type", .decls = "struct N6 {}\nstruct R6: Equatable { var t: [N6] }", .why = "is not Equatable" },
    { .name = "open parameter", .decls = "struct R7<T>: Equatable { var t: T }", .why = "is not Equatable" },
    { .name = "member of a parameter", .decls = "struct R8<T: Sequence>: Equatable { var t: T.Element }", .why = "is not known" },
    { .name = "foreign protocol", .decls = "struct R9: Shape { var x: Int }", .why = "inherits from is not known" },
    { .name = "alias inside the body", .decls = "struct Missing: Mark { typealias Mark = Equatable; let n: Int }",
      .why = "inherits from is not known" },
    { .name = "foreign protocol of a protocol", .decls = "protocol PA: Shape {}\nstruct RA: PA { var x: Int }",
      .why = "inherits from is not known" },
    { .name = "field in if", .decls = "struct RB: Equatable {\n#if DEBUG\nvar x: Int\n#endif\n}", .why = "what the type contains" },
    { .name = "type in if", .decls = "#if DEBUG\nstruct RC: Equatable { var x: Int }\n#endif", .why = "whether the type exists" },
    { .name = "extension in if", .decls = "struct RD: Equatable { var x: Int }\n#if DEBUG\nextension RD: Hashable {}\n#endif",
      .why = "may state more" },
    { .name = "operator in if", .decls = "struct RE: Equatable {\nvar x: Int\n#if DEBUG\nstatic func == (a: RE, b: RE) -> Bool { true }\n#endif\n}",
      .why = "not certain" },
    { .name = "member macro", .decls = "struct RF: Equatable { #make }", .why = "macro among the members" },
    { .name = "type macro", .decls = "@Mould struct RG: Equatable { var x: Int }", .why = "may add members" },
    { .name = "wrapper", .decls = "@propertyWrapper struct Box: Equatable { var wrappedValue: Int }\nstruct RH: Equatable { @Box var x: Int }",
      .why = "not expanded" },
    { .name = "constrained operator", .decls = "struct RI<T>: Equatable { var x: Int }\nextension RI where T == Int { static func == (a: RI, b: RI) -> Bool { true } }",
      .why = "not certain" },
    { .name = "constrained default", .decls = "protocol PJ {}\nextension PJ where Self: Sendable { static func == (a: Self, b: Self) -> Bool { true } }\n"
      "struct RJ: PJ, Equatable { var x: Int }", .why = "not certain" },
    { .name = "generic operator", .decls = "func == <T>(a: T, b: T) -> Bool { true }\nstruct RK: Equatable { var x: Int }", .why = "generic operator" },
    { .name = "unavailable case", .decls = "enum RL: Comparable { case a(Int)\n@available(*, unavailable) case b(Int) }", .why = "unavailable" },
    { .name = "unavailable payload", .decls = "enum RL2: Hashable { case a(Int)\n@available(*, unavailable) case b(Int) }", .why = "unavailable" },
    { .name = "unavailable raw case", .decls = "enum RL3: String { case a\n@available(*, unavailable) case b }", .why = "unavailable" },
    { .name = "limited comparable", .decls = "enum RL4: Comparable { case a\n@available(macOS 99, *) case b }", .why = "not always available" },
    { .name = "limited case", .decls = "enum RM: CaseIterable { case a\n@available(macOS 99, *) case b }", .why = "not always available" },
    { .name = "raw overflow", .decls = "enum RO: UInt64 { case a = 18446744073709551615, b }", .why = "raw value of a case is not known" },
    { .name = "missing raw value", .decls = "enum RP: Character { case a }", .why = "raw value of a case is not known" },
    { .name = "listed payload", .decls = "enum RQ: CaseIterable { case a(Int) }", .why = "cannot be listed" },
    { .name = "hidden type", .decls = "struct Hasher {}\nstruct RR: Hashable { var x: Int }", .why = "hides" },
    { .name = "two extensions", .decls = "struct RS { struct In {} }\nstruct RS2 { struct In {} }\nstruct RT<T> { var t: T }\nextension RT: Hashable where T: Hashable {}",
      .why = "does not imply" },
    { .name = "opaque initial value", .decls = "struct RU: Equatable { var x = make() }", .why = "without annotation" },
    { .name = "numeric type", .decls = "struct RV: Strideable { var x: Int; func distance(to o: RV) -> Int { 0 }; func advanced(by n: Int) -> RV { self } }",
      .why = "may compare its values" },
    { .name = "raw comparable", .decls = "enum RX: Int, Comparable { case a, b }", .why = "no derived order" },
    { .name = "isolated extension by a small letter",
      .decls = "@globalActor actor photoActor { static let shared = photoActor() }\nstruct RY2 { var x: Int }\n@photoActor extension RY2: Hashable {}",
      .why = "global actor" },
    { .name = "isolated extension", .decls = "struct RY { var x: Int }\n@MainActor extension RY: Hashable {}", .why = "global actor" },
    { .name = "noncopyable", .decls = "enum RW: ~Copyable, Equatable { case a, b }", .why = "cannot be copied" },
    { .name = "constrained generic member operator",
      .decls = "struct RZ1<T> { var x: T }\nextension RZ1 { static func == <U: Comparable>(lhs: RZ1<U>, rhs: RZ1<U>) -> Bool { false } }\n"
               "extension RZ1: Equatable where T: Comparable {}", .why = "not certain" },
    { .name = "diagonal generic member operator",
      .decls = "struct RZ2<T: Equatable, U: Equatable>: Equatable { var a: T; var b: U\n"
               "    static func == <A>(lhs: RZ2<A, A>, rhs: RZ2<A, A>) -> Bool { false } }", .why = "not certain" },
};

/* Types and protocols that the files do not declare are asked of the caller. */
static ConfAnswer outer_conforms(void *ctx, const ConfPlace *at, const AstType *type, const char *proto) {
    (void)ctx;
    (void)at;
    if (type->kind != TYPE_NAMED) return CONF_UNKNOWN;
    if (sv_eq_cstr(type->as.named.name.name, "Stamp")) return strcmp(proto, "Comparable") ? CONF_YES : CONF_NO;
    if (sv_eq_cstr(type->as.named.name.name, "Shape")) return strcmp(proto, "Equatable") ? CONF_NO : CONF_YES;
    return CONF_UNKNOWN;
}

static bool outer_name(void *ctx, const ConfPlace *at, const AstType *type, ConfName *out) {
    (void)ctx;
    (void)at;
    if (type->kind != TYPE_NAMED) return false;
    *out = (ConfName){ .is_protocol = CONF_YES };
    if (sv_eq_cstr(type->as.named.name.name, "Shape")) out->implies = 1u << 0;
    for (uint32_t i = 0; i < 3; i++) {
        if (sv_eq_cstr(type->as.named.name.name, conf_protocol_names[i])) out->says = 1u << i, out->implies = i == 0 ? 1u : 1u << i | 1u;
    }
    return !sv_eq_cstr(type->as.named.name.name, "Odd");
}

static bool test_outer_facts(void) {
    static const char k_text[] = "struct A: Shape { var s: [Stamp]; var t: Stamp? }\nenum B: Hashable { case a(Stamp) }\n"
                                 "struct C: Equatable { var o: Odd }\nenum D: Comparable { case a(Stamp) }\nstruct E: Shape, Odd {}\n"
                                 "protocol LegacyClass: class {}\nclass LegacySub: LegacyClass {}\n"
                                 "protocol LegacyClassEq: class, Equatable {}\n"
                                 "class LegacySubEq: LegacyClassEq { static func == (a: LegacySubEq, b: LegacySubEq) -> Bool { true } }\n"
                                 "struct ShadowGen<T: Equatable> { var x: T }\n"
                                 "extension ShadowGen: Equatable { static func == <T>(lhs: ShadowGen<T>, rhs: ShadowGen<T>) -> Bool { true } }";
    const ConfOutside outer = { .conforms = outer_conforms, .name = outer_name };
    Arena arena;
    arena_init(&arena, 1u << 16);
    ParseResult r;
    SourceFile *file = parse_source_file(&arena, k_text, (uint32_t)strlen(k_text), &r);
    bool ok = file && r.ok;
    if (ok) {
        DsCtx c;
        ConfDerivedList list = {0};
        ds_init(&c, &arena, ds_facts_from_files(&arena, &file, 1));
        ok = !conf_synthesize(&c, conf_facts_from_files(&arena, &file, 1, &outer), &file, 1, &list);
        /* A is Equatable through Shape; B is Hashable; C and E are not known; the payload of D is not Comparable. */
        ok = ok && c.refusal_count == 3 && list.count == 3 && list.refused_count == 3;
        ok = ok && strcmp(list.items[0].proto, "Equatable") == 0 && sv_eq_cstr(list.refused[0].type->as.type_decl.name.name, "C");
        if (!ok) printf("FAIL outer facts: %u refusals, %u derived\n", c.refusal_count, list.count);
    }
    if (ok) {   /* without any facts: refusals, no crash */
        DsCtx c;
        ConfDerivedList list = {0};
        ds_init(&c, &arena, NULL);
        ok = !conf_synthesize(&c, NULL, &file, 1, &list) && list.count == 0;
        if (!ok) printf("FAIL no facts\n");
    }
    arena_free(&arena);
    return ok;
}

/* `t scale`: the time for files that are each eight times as long as the one before; with one name for all nested types, or many. */
static void show_scale(bool one_name) {
    double first = 0, first_own = 0;
    setvbuf(stdout, NULL, _IOLBF, 0);
    for (uint32_t n = 500; n <= (one_name ? 4000u : 32000u); n *= 8) {
        ConfText t = {0};
        for (uint32_t i = 0; i < n; i++) {
            uint32_t k = one_name ? 0 : i;
            conf_printf(&t, "struct S%u: Hashable { var a: Int; var b: [String]; var k: Kind%u; enum Kind%u: String { case a, b } }\n"
                            "extension S%u.Kind%u: CaseIterable {}\nprivate enum Row%u { case x(S%u), y }\nextension S%u: P%u {}\nprotocol P%u {}\n",
                        i, k, k, i, k, i, i, i, i, i);
        }
        ConfModule m;
        Arena arena;
        arena_init(&arena, 1u << 20);
        ParseResult r;
        memset(&m, 0, sizeof(m));
        SourceFile *file = parse_source_file(&arena, t.ptr, (uint32_t)t.len, &r);
        ds_init(&m.ctx, &arena, ds_facts_from_files(&arena, &file, 1));
        m.ctx.target = (AvailTarget){.platform = 1, .min_os = 14u << 16, .language_mode = 6};
        clock_t before = clock();
        ds_facts_from_files(&arena, &file, 1);
        clock_t start = clock();
        const ConfFacts *facts = conf_std_facts(&arena, &file, 1);
        clock_t mid = clock();
        conf_synthesize(&m.ctx, facts, &file, 1, &m.list);
        double ms = (double)(clock() - start) * 1000 / CLOCKS_PER_SEC, index = (double)(mid - start) * 1000 / CLOCKS_PER_SEC;
        double shared = (double)(start - before) * 1000 / CLOCKS_PER_SEC, own = ms - shared;
        printf("scale, %s: %u groups, %zu bytes, %u derived, %u refused, %.1f ms (index %.1f ms, "
               "of which %.1f ms in the shared facts)", one_name ? "one name" : "many names", n, t.len, m.list.count,
               m.ctx.refusal_count, ms, index, shared);
        if (first > 0) printf(", %.1f times the one before, %.1f without the shared facts", ms / first, own / first_own);
        printf("\n");
        first = ms;
        first_own = own;
        arena_free(&arena);
        free(t.ptr);
    }
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "scale") == 0) {
        show_scale(true);
        show_scale(false);
        return 0;
    }
    if (!test_outer_facts()) return 1;
    return conf_harness_main(argc, argv, k_cases, CONF_COUNT(k_cases), k_refusals, CONF_COUNT(k_refusals));
}
