actor Counter {
    private var n = 0
    private var seen: [Probe] = []
    func add(_ k: Int) { n += k; seen.append(Probe(k)); if seen.count > 8 { seen.removeAll() } }
    func total() -> Int { n }
}
func run(_ rounds: Int) async -> String {
    var bad = 0
    for _ in 0..<rounds {
        let c = Counter()
        await withTaskGroup(of: Void.self) { g in
            for i in 0..<50 { g.addTask { await c.add(i) } }
        }
        if await c.total() != 1225 { bad += 1 }
    }
    return "bad \(bad)"
}
