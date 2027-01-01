// `S.Type` takes no memory where the code says so, and a word where a generic declaration holds it.
struct P { var n = 5 }
enum Few { case one, two }
protocol Named { init(); static var name: String { get } }
extension P: Named { static var name: String { "P" } }

struct Box<T> { var x: T; var b: Bool }
enum Choice<T> { case a(T), b(T), c }
struct Mixed<T> { var own: P.Type?; var pair: (P.Type, UInt8); var held: T?; var kind: T.Type; var last: UInt8 }
struct Plain { var maybe: P.Type?; var sure: P.Type; var pair: (P.Type?, UInt8); var last: Bool }
final class Holder<T> { var x: T; var after: Int; init(_ x: T, _ n: Int) { self.x = x; after = n } }

func sizes() -> [Int] {
    [MemoryLayout<Box<P.Type>>.size, MemoryLayout<Box<P.Type?>>.size, MemoryLayout<Choice<P.Type>>.size,
     MemoryLayout<Mixed<P.Type>>.size, MemoryLayout<Mixed<Few>>.size, MemoryLayout<Mixed<AnyObject>>.size, MemoryLayout<Plain>.size,
     MemoryLayout<P.Type>.size, MemoryLayout<P.Type?>.size, MemoryLayout<P.Type??>.size,
     MemoryLayout<(P.Type, Bool)>.size, MemoryLayout<Box<(P.Type, Bool)>>.size, MemoryLayout<Box<P.Type.Type>>.size]
}

@inline(never) func same<T>(_ x: T) -> T { x }
@inline(never) func isNil<T>(_ x: T?) -> Bool { x == nil }
@inline(never) func isNoType<T>(_ x: T.Type?) -> Bool { x == nil }

func makeBox() -> Box<P.Type> { Box(x: P.self, b: true) }
func makePair() -> Box<(P.Type, Bool)> { Box(x: (P.self, true), b: false) }
func makeMixed() -> Mixed<P.Type> { Mixed(own: nil, pair: (P.self, 7), held: P.self, kind: P.Type.self, last: 9) }
func makePlain(_ has: Bool) -> Plain { Plain(maybe: has ? P.self : nil, sure: P.self, pair: (has ? nil : P.self, 3), last: has) }
func choices() -> [Choice<P.Type>] { [.a(P.self), .b(P.self), .c] }

func read(_ c: Choice<P.Type>) -> String {
    switch c {
    case .a(let t): return "a \(t) \(t.init().n)"
    case .b(let t): return "b \(t)"
    case .c: return "c"
    }
}

func read(_ m: Mixed<P.Type>) -> String {
    "\(m.own == nil) \(m.pair.0) \(m.pair.1) \(m.held.map { "\($0)" } ?? "none") \(m.kind) \(m.last)"
}

func read(_ p: Plain) -> String { "\(p.maybe == nil) \(p.sure) \(p.pair.0 == nil) \(p.pair.1) \(p.last)" }

func lists() -> String {
    var all = [P.self, P.self]
    all.append(P.self)
    let maybe: [Few.Type?] = [nil]
    let pairs = [(P.self, 1), (P.self, 2)]
    let byName = ["p": P.self]
    return "\(all.count) \(all.map { $0.init().n }) \(maybe.map { $0 == nil }) \(pairs.map(\.1)) \(byName["p"].map { $0.name } ?? "none") \(byName["q"] == nil)"
}

func passes() -> String {
    let nothing: P.Type? = nil
    let one: P.Type? = P.self
    return "\(same(P.self)) \(isNil(nothing)) \(isNil(one)) \(isNil(same(one))) \(isNoType(nothing)) \(isNoType(P.self)) \(isNoType(nil as Never.Type?))"
        + " \(one.map { $0.init().n } ?? 0) \(nothing.map { $0.init().n } ?? 0) \(same((P.self, 4)).1)"
}

func holds() -> String {
    let h = Holder(P.self, 11)
    h.after += 1
    h.x = P.self
    let q = Holder(nil as P.Type?, 21)
    let before = q.x == nil
    q.x = P.self
    return "\(h.x) \(h.after) \(before) \(q.x == nil) \(q.after)"
}

func named<T: Named>(_ t: T.Type?) -> String { t.map { $0.name } ?? "none" }
func names() -> String { named(P.self) + " " + named(nil as P.Type?) }
func captured() -> () -> P.Type? { var t: P.Type? = nil; let set = { t = P.self }; set(); return { t } }
