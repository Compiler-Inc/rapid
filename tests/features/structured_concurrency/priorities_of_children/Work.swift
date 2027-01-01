func here() -> TaskPriority { Task.currentPriority }
func run(_ rounds: Int) async -> String {
    var bad = 0
    for _ in 0..<rounds {
        let a = await Task.detached(priority: .background) { Task.basePriority == .background }.value
        let b = await Task.detached(priority: .high) { await withTaskGroup(of: Bool.self) { g in
            for _ in 0..<5 { g.addTask { Task.currentPriority >= .high } }
            var ok = true
            for await r in g { ok = ok && r }
            return ok
        } }.value
        let low = Task.detached(priority: .low) { () -> TaskPriority in
            for _ in 0..<50 { await Task.yield() }
            return here()
        }
        let c = await Task.detached(priority: .high) { await low.value }.value
        if !a || !b || c < .low { bad += 1 }
    }
    return "bad \(bad)"
}
