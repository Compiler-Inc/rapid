// ---- eqInt
func eqInt(_ a: Int = 3, _ b: Int? = 3) -> String { text(a == 3, b == 3, b != a, a == b, b == nil, nil != b) }
// ---- eqString
func eqString(_ s: String = "x", _ t: String? = nil) -> String { text(s == "x", t == "x", s == t, t != s, t == nil) }
// ---- eqEnumOwn
func eqEnumOwn(_ p: Phase = .idle) -> String { text(p == .idle, p != .running(12)) }
// ---- eqEnumOwnMaybe
func eqEnumOwnMaybe(_ q: Phase? = .running(3)) -> String { text(q == .done, q != .running(5), q == .running(4)) }
// ---- eqEnumOwnMixed
func eqEnumOwnMixed(_ p: Phase = .idle, _ q: Phase? = .idle) -> String { text(q == p, p == q, q != p) }
// ---- eqRaw
func eqRaw(_ t: Tab = .chat) -> String { text(t == .chat, t != .home) }
// ---- eqRawMaybe
func eqRawMaybe(_ u: Tab? = .chat, _ t: Tab = .home) -> String { text(u == .chat, u != .trips, u == t, t == u, u == nil) }
// ---- eqDerived
func eqDerived() -> String { text(one == two, maybeTag == one, two == maybeTag, noTag != one) }
// ---- eqArray
func eqArray(_ list: [Tag] = [one], _ ids: [String]? = ["x"]) -> String { text(list == [one], ids == ["x"], list != [], ids == nil) }
// ---- eqFirst
func eqFirst(_ list: [Tag] = [one], _ ids: [String]? = ["x"]) -> String { text(list.first == one, ids?.first == one.id, one.id == ids?.last) }
// ---- eqChain
func eqChain() -> String { text(call?.phase == .idle, call?.phase != .done, call?.tab == .chat, call?.tab != .home) }
// ---- eqChainDeep
func eqChainDeep() -> String { text(call?.tag?.id == "a", call?.tag?.rank == 1, noCall?.tag?.id == nil) }
// ---- eqTernary
func eqTernary(_ shown: Tab? = .home) -> String { let far = call?.phase == .done ? 1 : 2; return text(far, shown != .chat && call != nil && call?.tab != .trips) }
// ---- eqSwitchWhere
func eqSwitchWhere() -> Int { switch call?.phase { case .running(let n) where call?.tab == .home: return n; case let p? where p != .idle: return -1; default: return -2 } }
// ---- eqForWhere
func eqForWhere(_ id: String? = "b") -> Int { var n = 0; for t in [one, two] where t.id == id { n += t.rank }; return n }
// ---- eqFilter
func eqFilter(_ rank: Int? = 2) -> String { text([one, two].filter { $0.rank == rank }.map(\.id), [one, two].first(where: { $0.id == "b" })?.rank ?? 0) }
// ---- eqGuard
func eqGuard(_ id: String? = "b") -> String { guard let id, id == [one, two].last?.id else { return "no" }; return id }
// ---- eqClass
func eqClass(_ a: Card = Card(1), _ b: Card? = Card(1)) -> String { text(a == b, b == a, a != b!, b == nil, a === b) }
// ---- eqGlobal
func eqGlobal(_ m: Money = Money(cents: 300), _ n: Money = Money(cents: 5)) -> String { text(m == 3, m < n, n < m, m.cents < 2, n.cents < 9) }
// ---- eqFloat
func eqFloat(_ a: Double = 1, _ b: CGFloat? = 2, _ c: Float = 3) -> String { text(a == 1, b == 2, c != 0, a == .zero, b == .zero) }
// ---- eqGeneric
func eqGenericT<T: Equatable>(_ a: T, _ b: T?) -> String { text(a == b, b == a, a != b, b == nil) }
func eqGeneric() -> String { eqGenericT(one, two) + eqGenericT(1, 1) }
// ---- eqPair
func eqPair(_ a: Pair<Int, String> = Pair(a: 1, b: "b"), _ b: Pair<Int, String>? = nil) -> String { text(a == a, a == b, b == nil) }
// ---- eqTuple
func eqTuple(_ a: (Int, String) = (1, "a")) -> String { text(a == (1, "a"), a != (2, "a")) }
// ---- eqSpot
func eqSpot(_ a: Spot = Spot(x: 1), _ r: Row = Row()) -> String { text(a == .origin, r.spot == .origin, r.spot == a, r.tint == .main, r.style == [.bold], r.style != .all) }
// ---- eqIdentity
func eqIdentity(_ t: Any.Type = Int.self) -> String { text(t == Int.self, t != String.self, ObjectIdentifier(t) == ObjectIdentifier(Int.self)) }
// ---- eqDate
func eqDate(_ d: Date = Date(timeIntervalSince1970: 1), _ e: Date? = nil) -> String { text(d == e, e != d, d > .distantPast, d == .distantFuture) }
// ---- eqDictionary
func eqDictionary(_ d: [String: Int] = ["a": 1]) -> String { text(d["a"] == 1, d["b"] == nil, d == ["a": 1], d["a"] != d["b"]) }
// ---- opValue
func opValue() -> String { text([1, 2, 3].reduce(0, +), [3, 1, 2].sorted(by: >), [one, two].map(\.rank).reduce(1, *), ["a", "b"].elementsEqual(["a", "b"], by: ==)) }
// ---- opOwnValue
func opOwnValue() -> String { text([Money(cents: 2), Money(cents: 1)].sorted(by: <).map(\.cents)) }
// ---- piChain
func piChain(_ lat: Double = 90, _ part: CGFloat = 2) -> String { text((lat * .pi / 180 * 1000).rounded(), (-.pi + lat).rounded(), (part * .pi).rounded(), (.pi / 2 * part).rounded()) }
// ---- implicitArg
func implicitArg(_ t: Tint? = nil) -> String { text(Row(style: .bold).style.rawValue, Row(style: [.bold, .thin], tint: .mixed(2)).tint, (t ?? .main) == .green, t ?? .blue) }
// ---- implicitGeneric
func implicitGeneric() -> String { called(.small) + called(Dog.standard) }
// ---- implicitTernary
func implicitTernary(_ c: Bool = true) -> String { let t: Tint = c ? .main : .red; let u: Tint? = c ? .blue : nil; return text(t, u as Any, c ? Tint.red : .green) }
// ---- implicitReturn
func implicitTint(_ n: Int) -> Tint { switch n { case 0: .main; case 1: .mixed(5); default: .red } }
func implicitReturn() -> String { text(implicitTint(0), implicitTint(1), implicitTint(2)) }
// ---- implicitInit
func implicitSpot(_ s: Spot) -> Double { s.x }
func implicitInit() -> String { let b: Box<Int> = .init(value: 1); let c: Box<String> = .make("c"); return text(implicitSpot(.init(x: 4)), b.value, c.value) }
// ---- implicitChain
func implicitChain() -> String { let d: Dog = .standard; let s: Spot = .init(x: 2); let c: Tint = .allCases.first ?? .red; return text(d.name, s.x, c) }
// ---- classMembers
func classMembers(_ t: Tip = Tip(), _ m: Tip? = nil) -> String { t.name = "n"; t.size += 1; return text(t.name, t.size, t.grow(by: 2), t.extra == 3, t.tag?.id == "a", m?.name == "n", m?.extra ?? 7, Tip.kind, type(of: t).kind) }
// ---- slices
func slices(_ s: String = "hello", _ a: [Int] = [1, 2, 3, 4]) -> String { var rest = s[...]; rest = rest.dropFirst(); return text(rest, a[1...], a[..<2], a[1..<3], a[...], s[s.startIndex], s.prefix(2) == "he") }
// ---- assignChain
func assignChain() -> String { var c = call; c?.tab = .trips; c?.tag?.rank += 4; c?.phase = .done; return text(c?.tab == .trips, c?.tag?.rank ?? 0, c?.phase == .done) }
// ---- assignParts
func assignParts() -> String { var r = Row(); r.spot = Spot(); r.spot?.x = 5; r.spot!.y -= 1; var t = (1, "a"); t.0 = 4; (t.0, t.1) = (t.0 + 1, "b"); var a = [one]; a[0].rank = 9; a[0].id.append("!"); return text(r.spot!.x, r.spot!.y, t.0, t.1, a[0].rank, a[0].id) }
// ---- assignSwap
func assignSwap() -> String { var a = 1, b = 2; swap(&a, &b); (a, b) = (b + 10, a); var d = ["k": [1]]; d["k"]?.append(2); d["z", default: []].append(3); _ = d.removeValue(forKey: "q"); return text(a, b, d["k"]!, d["z"]!) }
// ---- metaArg
func made<T: Base>(_ t: T.Type) -> String { t.kind }
func metaArg(_ t: Base.Type = Leaf.self) -> String { let all: [Base.Type] = [Base.self, Leaf.self, Tip.self]; let any: Any.Type = Leaf.self; return text(made(Tip.self), t.kind, all.map { $0.kind }, any, all.contains { $0 == Leaf.self }) }
// ---- metaAny
func metaObject(_ c: AnyClass) -> String { "\(c)" }
func metaAny(_ t: Base = Leaf()) -> String { text(metaObject(Tip.self), metaObject(type(of: t)), type(of: t) == Leaf.self, (Leaf.self as Any.Type) is Base.Type) }
// ---- closureWhere
func closureWhere(_ m: Tint? = .green) -> String { text(Tint.allCases.filter { $0 != m }, Tint.allCases.contains(.main), Tint.allCases.firstIndex(of: .blue) == 2, Tint.allCases.allSatisfy { m == nil || $0 != .red }) }
// ---- notEqualChain
func notEqualChain(_ a: Tint = .red, _ s: String? = "") -> String { a != .red || s?.isEmpty != true ? "yes" : s?.count == 0 ? "empty" : "no" }
// ---- rangePattern
func rangePattern(_ n: Int = 5, _ o: Int? = 7) -> String { var out = ""; switch n { case ..<3: out = "low"; case 3...6: out = "mid"; default: out = "high" }; if case .some(5...9) = o { out += "!" }; if case .some(7) = o { out += "7" }; return text(out, (1...9) ~= n, 1..<3 == 1..<3) }
// ---- bitwise
func bitwise(_ a: UInt8 = 0b1010, _ b: Int = 3) -> String { text(a & 0xF0, a | 1, ~a, a << 2, b & 1 == 0, b % 2 == 1, -b == -3, !(b > 2), a ^ .max) }
// ---- appendParts
func appendParts() -> String { var s = "a"; s += "b"; s.append(contentsOf: "cd"); var a = [1]; a += [2, 3]; a.insert(0, at: 0); var o: [Int]? = a; o? += [9]; return text(s + "e", a + [4], o ?? [], [1] + a.dropFirst() + [2]) }
// ---- errorMatch
enum Problem: Error { case gone, code(Int) }
func errorMatch() -> String { let e: any Error = Problem.gone; let f: (any Error)? = e; return text((e as? Problem) == .gone, f as? Problem == .gone, e is Problem) }
extension Problem: Equatable {}
// ---- slicesString
func slicesString(_ s: String = "key=value") -> String { let i = s.firstIndex(of: "=")!; let j = s.index(after: i); let t = s[j...]; return text(s[..<i], s[...i], t, t[...], t[t.startIndex...], s[i..<s.endIndex], s[i...j], String(s[..<i]).count) }
// ---- slicesPut
func slicesPut() -> String { var a = [5, 4, 3, 2, 1]; a[3...] = [7, 7]; a[..<2].reverse(); a[...].sort(); var b = a[1...]; b[...2] = [0, 0]; return text(a, b, a[...2].count) }
// ---- slicesGeneric
func behind<C: Collection>(_ c: C) -> C.SubSequence { c[c.index(after: c.startIndex)...] }
func whole<C: MutableCollection>(_ c: inout C) -> Int where C.SubSequence: MutableCollection, C.Element == Int { c[...][c.startIndex] = 8; return c[...].count }
func slicesGeneric() -> String { var a = [1, 2, 3]; return text(behind(a), behind("abc"), whole(&a), a) }
// ---- slicesOwn
struct Shelf { var items = [1, 2, 3]; subscript(_ r: Range<Int>) -> [Int] { Array(items[r]) }; subscript<R: RangeExpression>(from r: R) -> [Int] where R.Bound == Int { Array(items[r]) } }
func slicesOwn(_ s: Shelf = Shelf()) -> String { text(s[0..<2], s[from: 1...], s[from: ..<1], Data([1, 2, 3])[1...].count, ContiguousArray([1, 2])[1...].first ?? 0) }
// ---- opParens
func opParens() -> String { let f: (Int, Int) -> Int = (*); let g: (Int) -> Int = (-); let h: (Bool) -> Bool = (!); return text(f(2, 3), g(4), h(true)) }
// ---- opValueOwn
struct Sum: Equatable { var n = 0; static func + (a: Sum, b: Sum) -> Sum { Sum(n: a.n + b.n) } }
func opValueOwn() -> String { text([1, 2].reduce(0, +), [Sum(n: 1), Sum(n: 2)].reduce(Sum(), +).n, ["a", "b"].reduce("", +), [Sum()].elementsEqual([Sum()], by: ==), [1].elementsEqual([2], by: !=)) }
