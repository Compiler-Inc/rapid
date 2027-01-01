actor Box<T: Sendable> {
    private var items: [T] = []
    private let limit: Int
    init(limit: Int) { self.limit = limit }
    func push(_ t: T) -> Bool { if items.count == limit { return false }; items.append(t); return true }
    func pop() -> T? { items.isEmpty ? nil : items.removeFirst() }
    func map<U: Sendable>(_ f: @Sendable (T) async -> U) async -> [U] {
        var out: [U] = []
        for i in items { out.append(await f(i)) }
        return out
    }
}
func fill<T: Sendable>(_ b: Box<T>, _ make: @escaping @Sendable (Int) -> T) async -> Int {
    await withTaskGroup(of: Bool.self) { g in
        for i in 0..<20 { g.addTask { await b.push(make(i)) } }
        var n = 0
        for await ok in g { if ok { n += 1 } }
        return n
    }
}
func run(_ rounds: Int) async -> String {
    var bad = 0
    for _ in 0..<rounds {
        let a = Box<Probe>(limit: 12), b = Box<(String, Int)>(limit: 30)
        if await fill(a, { Probe($0) }) != 12 { bad += 1 }
        if await fill(b, { ("s\($0)", $0) }) != 20 { bad += 1 }
        if await b.map({ $0.1 }).reduce(0, +) != 190 { bad += 1 }
        var n = 0
        while await a.pop() != nil { n += 1 }
        if n != 12 { bad += 1 }
    }
    return "bad \(bad)"
}
