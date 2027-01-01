actor Cache {
    private var ready: [Int: Probe] = [:]
    private var pending: [Int: Task<Probe, Never>] = [:]
    private(set) var made = 0
    func value(_ key: Int) async -> Probe {
        if let v = ready[key] { return v }
        if let t = pending[key] { return await t.value }
        let t = Task { () -> Probe in
            await Task.yield()
            return Probe(key)
        }
        pending[key] = t
        made += 1
        let v = await t.value
        ready[key] = v
        pending[key] = nil
        return v
    }
}
func run(_ rounds: Int) async -> String {
    var bad = 0
    for _ in 0..<rounds {
        let c = Cache()
        let sum = await withTaskGroup(of: Int.self) { g in
            for i in 0..<60 { g.addTask { await c.value(i % 5).id } }
            var s = 0
            for await v in g { s += v }
            return s
        }
        let made = await c.made
        if sum != 120 || made != 5 { bad += 1 }
    }
    return "bad \(bad)"
}
