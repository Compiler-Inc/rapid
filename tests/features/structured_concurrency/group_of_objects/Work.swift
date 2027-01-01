func run(_ rounds: Int) async -> String {
    var bad = 0
    for r in 0..<rounds {
        let probes = await withTaskGroup(of: Probe.self, returning: [Probe].self) { g in
            for i in 0..<64 { g.addTask { if i % 3 == 0 { await Task.yield() }; return Probe(i) } }
            var all: [Probe] = []
            while let p = await g.next() { all.append(p) }
            return all.sorted { $0.id < $1.id }
        }
        if probes.map(\.id) != Array(0..<64) { bad += 1 }
        let empty = await withTaskGroup(of: Int.self) { g in g.isEmpty ? await g.next() ?? r : 0 }
        if empty != r { bad += 1 }
        await withTaskGroup(of: Probe.self) { g in for i in 0..<10 { g.addTask { Probe(i) } } }
    }
    return "bad \(bad)"
}
