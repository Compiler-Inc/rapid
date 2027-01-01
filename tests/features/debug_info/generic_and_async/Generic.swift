// The type of a generic value is found through the metadata of its parameter, wherever that lies; the variables of an
// async function are described again in each piece.
protocol Store { associatedtype Item; var items: [Item] { get set } }
extension Store {
    mutating func add(_ item: Item) -> Int { let before = items.count; items.append(item); return before }
}
struct Names: Store { var items: [String] = [] }

func fill<S: Store>(_ s: inout S, _ item: S.Item) -> Int { let at = s.add(item); return at }

class Box<Value> {
    var value: Value
    init(_ v: Value) { let first = v; value = first }
    func map<Other>(_ f: (Value) -> Other) -> Box<Other> { let r = f(value); return Box<Other>(r) }
}
final class Pair<A, B>: Box<A> {
    let second: B
    init(_ a: A, _ b: B) { second = b; super.init(a) }
    var both: (A, B) { let a = value, b = second; return (a, b) }
}

func sizes<each T>(_ v: repeat each T) -> Int {
    var n = 0
    repeat (n += MemoryLayout.size(ofValue: each v))
    return n
}

func pick(_ more: Bool) -> some Collection<Int> { let r = more ? 0..<3 : 0..<1; return r }
func picked() -> Int { let all = pick(true); return all.count }

func later<T: Sendable>(_ t: T, _ n: Int) async -> [T] {
    var out = [t]
    for i in 0..<n { let one = t; await Task.yield(); out.append(one); if i == 1 { let last = out; return last } }
    let same = await again(out)
    return same
}
func again<T: Sendable>(_ list: [T]) async -> [T] { let kept = list; await Task.yield(); return kept }

actor Counter {
    var n = 0
    func add(_ by: Int) async -> Int { let old = n; n = old + by; await Task.yield(); let now = n; return now + old }
}
