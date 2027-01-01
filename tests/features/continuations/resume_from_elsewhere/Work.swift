import Dispatch
func later(_ i: Int) async -> Probe {
    await withCheckedContinuation { c in DispatchQueue.global().async { c.resume(returning: Probe(i)) } }
}
func now(_ i: Int) async -> Int { await withUnsafeContinuation { $0.resume(returning: i) } }
func none() async { await withCheckedContinuation { c in Task { c.resume() } } }
func run(_ rounds: Int) async -> String {
    var bad = 0
    for r in 0..<rounds {
        let s = await withTaskGroup(of: Int.self) { g in
            for i in 0..<50 { g.addTask { let a = await later(i).id; let b = await now(i); await none(); return a + b } }
            var s = 0
            for await v in g { s += v }
            return s
        }
        if s != 2450 { bad += 1 }
        _ = r
    }
    return "bad \(bad)"
}
