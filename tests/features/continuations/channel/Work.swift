actor Channel<T: Sendable> {
    private var items: [T] = []
    private var takers: [CheckedContinuation<T, Never>] = []
    func send(_ t: T) { if takers.isEmpty { items.append(t) } else { takers.removeFirst().resume(returning: t) } }
    func take() async -> T {
        if !items.isEmpty { return items.removeFirst() }
        return await withCheckedContinuation { takers.append($0) }
    }
}
func run(_ rounds: Int) async -> String {
    var bad = 0
    for _ in 0..<rounds {
        let ch = Channel<Probe>()
        let sum = await withTaskGroup(of: Int.self) { g in
            for i in 0..<60 { g.addTask { await ch.send(Probe(i)); return 0 }; g.addTask { await ch.take().id } }
            var s = 0
            for await v in g { s += v }
            return s
        }
        if sum != 1770 { bad += 1 }
    }
    return "bad \(bad)"
}
