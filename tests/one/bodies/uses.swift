// Library functions that every file carries a copy of, and what their bodies need. One item after each line with a name.
// ---- bytes
func bytes() -> [String] {
    var d = Data([1, 2] as [UInt8])
    d.append(3)
    d.append(contentsOf: [4, 5])
    d.append(contentsOf: stride(from: UInt8(6), to: 9, by: 1))
    d.append(Data("ab".utf8))
    return ["\(d.count)", "\(Array(d))", "\(Data(repeating: 7, count: 2) == Data([7, 7] as [UInt8]))"]
}
// ---- bytesOfSequence
func bytesOfSequence() -> [String] {
    ["\(Array(Data(stride(from: UInt8(1), to: 4, by: 1))))", "\(Data("xyz".utf8).count)", "\(Data(Set<UInt8>([9])).first!)"]
}
// ---- grouping
func grouping() -> [String] {
    let g = Dictionary(grouping: ["a", "bb", "cc", "ddd"], by: { $0.count })
    return [g[1]!.description, g[2]!.description, "\(g.count)", "\(g[9] == nil)"]
}
// ---- merging
func merging() -> [String] {
    var m = ["a": 1]
    m.merge(["a": 2, "b": 3]) { $0 + $1 }
    m.merge([("z", 1), ("z", 5)]) { max($0, $1) }
    let n = m.merging(["b": 1, "c": 9]) { old, _ in old }
    return [m, n].map { $0.sorted { $0.key < $1.key }.map { k, v in "\(k)\(v)" }.joined() }
}
// ---- mergingThrows
struct Clash: Error { }
func mergingThrows() -> String {
    var m = ["a": 1]
    do { try m.merge(["b": 1, "a": 2]) { _, _ in throw Clash() } } catch { return "clash \(m["a"]!)" }
    return "no clash"
}
// ---- temporary
func temporary() -> Int {
    withUnsafeTemporaryAllocation(of: Int.self, capacity: 4) { b in b.initialize(repeating: 3); return b.reduce(0, +) }
}
// ---- tasks
func tasks() async -> [String] {
    let quiet = Task { 3 }
    let loud = Task { () async throws -> String in throw Late() }
    let away = Task.detached(priority: .high) { [1, 2] }
    let nothing = Task { }
    await nothing.value
    var failed = "none"
    do { failed = try await loud.value } catch { failed = "\(error)" }
    return ["\(await quiet.value)", failed, "\(await away.value)"]
}
struct Late: Error { }
// ---- tasksOfActor
@MainActor final class Counter {
    var n = 0
    func go() async -> Int { let t = Task { n += 5; return n }; let r = await t.value; return r + n }
}
@MainActor func tasksOfActor() async -> Int { await Counter().go() }
// ---- pairs
func pairs(_ d: [String: Int]) -> [String] {
    let all = d.sorted { $0.key < $1.key }
    let text = all.map { k, v in "\(k)=\(v)" }, same = all.map { ($0, $1 + 1) }
    let lazily = all.lazy.map { name, n in (n, name) }.filter { n, _ in n > 1 }
    return text + same.map { "\($0.0)\($0.1)" } + lazily.map { "\($0)\($1)" }
}
// ---- pairsOfGeneric
func pairsOfGeneric() -> [String] {
    [each(1, "x") { n, s in "\(n)\(s)" }, each("y", [2]) { "\($0)\($1)" }, three { a, b, c in "\(a)\(b)\(c)" }, three { "\($0)" },
     (try? three { _, b, _ in if b == "two" { throw Odd() }; return b }) ?? "threw"]
}
struct Odd: Error { }
// ---- selfInClosures
struct Bag {
    var t = Tally()
    init(_ xs: [Int]) { xs.forEach { t.add($0) } }
    mutating func put(_ x: Int) { [x, x].forEach { t.add($0) } }
    mutating func bytes(_ x: Int) { withUnsafeBytes(of: x) { b in self.t.add(b.count) } }
    mutating func inner() { func one() { t.add(100) }; one(); one() }
    mutating func whole() { [1].forEach { self = Bag([$0]); t.n += 1 } }
    var half: Int { get { t.n / 2 } set { [newValue].forEach { t.n = $0 * 2 } } }
}
func selfInClosures() -> [Int] {
    var b = Bag([1, 2]); var all = [b.t.n]
    b.put(4); all.append(b.t.n); b.bytes(1); all.append(b.t.n); b.inner(); all.append(b.t.n)
    b.half = 30; all += [b.t.n, b.half]; b.whole(); all.append(b.t.n)
    return all
}
// ---- selfInClosuresOfObject
final class Holder { var t = Tally(); init(_ xs: [Int]) { xs.forEach { t.add($0) } }; func more() { [3].forEach { t.add($0) } } }
func selfInClosuresOfObject() -> Int { let h = Holder([1, 2]); h.more(); return h.t.n }
// ---- memberWhere
extension Pair {
    init(number n: Int) where A == Int, B == String { self.init(n, "n\(n)") }
    init<S: Sequence>(all: S, _ b: B) where A == [S.Element] { self.init(Array(all), b) }
    mutating func up(_ n: Int) where A == Int { a += n; self = Pair(a, b) }
    func both() -> String where A == B, A == String { a + b }
    static func zero() -> Self where A == Int, B == Int { Self(0, 0) }
}
func memberWhere() -> [String] {
    var p = Pair(number: 4); p.up(3)
    return ["\(p)", "\(Pair(all: "ab", 1).a.count)", Pair("x", "y").both(), "\(Pair<Int, Int>.zero())"]
}
// ---- loose
func isInt(_ t: any (~Copyable).Type) -> Bool { t == Int.self }
func isText(_ t: any (~Copyable & ~Escapable).Type) -> Bool { t == String.self }
typealias Loose = ~Copyable
func same(_ t: any Loose.Type, _ u: any Any.Type) -> Bool { t == u }
func loose() -> [Bool] {
    let all: any (~Copyable & ~Escapable).Type = String.self
    return [isInt(Bool.self), isInt(Int.self), isText([Int].self), isText(all), all == String.self, all != Int.self,
            same(Int.self, Int.self), same(Int.self, String.self)]
}
// ---- looseOptional
func isNone(_ t: (any (~Copyable & ~Escapable).Type)?) -> Bool { t == nil }
func looseOptional() -> [Bool] { [isNone(nil), isNone(Int.self)] }
// ---- specialized
func specialized<T>(_ x: T) -> String { _specialize(x, for: Int.self).map { "int \($0 + 1)" } ?? "other" }
// ---- metatypes
func metatypes(_ x: Any) -> [Bool] { [type(of: x) == Int.self, type(of: x) != String.self, Int.self == Int.self as Any.Type] }
