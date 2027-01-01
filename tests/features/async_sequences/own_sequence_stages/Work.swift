struct Ticks: AsyncSequence {
    typealias Element = Probe
    let count: Int
    struct Iterator: AsyncIteratorProtocol {
        var left: Int
        mutating func next() async -> Probe? { if left == 0 { return nil }; left -= 1; await Task.yield(); return Probe(left) }
    }
    func makeAsyncIterator() -> Iterator { Iterator(left: count) }
}
func run(_ rounds: Int) async -> String {
    var bad = 0
    for _ in 0..<rounds {
        var s = 0
        for await p in Ticks(count: 20) { if p.id == 15 { continue }; if p.id == 3 { break }; s += p.id }
        if s != 169 { bad += 1 }
        var m = 0
        for await x in Ticks(count: 10).filter({ $0.id % 2 == 0 }).map({ $0.id * 3 }).prefix(3) { m += x }
        if m != 54 { bad += 1 }
        if await Ticks(count: 5).reduce(0, { $0 + $1.id }) != 10 { bad += 1 }
    }
    return "bad \(bad)"
}
