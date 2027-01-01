actor Gauge {
    var now = 0, most = 0
    func enter() { now += 1; most = max(most, now) }
    func leave() { now -= 1 }
}
func mapWindow<T: Sendable, U: Sendable>(_ items: [T], _ width: Int, _ f: @escaping @Sendable (T) async throws -> U) async rethrows -> [U] {
    try await withThrowingTaskGroup(of: (Int, U).self) { g in
        var next = 0
        var out = [U?](repeating: nil, count: items.count)
        while next < min(width, items.count) { let i = next; g.addTask { (i, try await f(items[i])) }; next += 1 }
        while let (i, u) = try await g.next() {
            out[i] = u
            if next < items.count { let k = next; g.addTask { (k, try await f(items[k])) }; next += 1 }
        }
        return out.compactMap { $0 }
    }
}
func run(_ rounds: Int) async -> String {
    var bad = 0
    for _ in 0..<rounds {
        let g = Gauge()
        let r = await mapWindow(Array(0..<40), 4) { i -> Probe in
            await g.enter(); await Task.yield(); await g.leave()
            return Probe(i * i)
        }
        let most = await g.most
        if r.map(\.id) != (0..<40).map({ $0 * $0 }) || most > 4 { bad += 1 }
    }
    return "bad \(bad)"
}
