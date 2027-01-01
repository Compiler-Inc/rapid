actor Tally { var n = 0; func add() { n += 1 } }
struct Stop: Error {}
func run(_ rounds: Int) async -> String {
    var bad = 0
    for _ in 0..<rounds {
        let t = Tally()
        await withDiscardingTaskGroup { g in for i in 0..<100 { g.addTask { _ = Probe(i); await t.add() } } }
        if await t.n != 100 { bad += 1 }
        do {
            try await withThrowingDiscardingTaskGroup { g in
                for i in 0..<20 { g.addTask {
                    if i == 5 { throw Stop() }
                    while !Task.isCancelled { await Task.yield() }
                } }
            }
            bad += 1
        } catch { if !(error is Stop) { bad += 1 } }
    }
    return "bad \(bad)"
}
