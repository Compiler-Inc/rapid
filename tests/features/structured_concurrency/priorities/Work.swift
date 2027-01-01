func now() -> TaskPriority { Task.currentPriority }
func run(_ rounds: Int) async -> String {
    var bad = 0
    for _ in 0..<rounds {
        if await Task.detached(priority: .background, operation: { Task.basePriority == .background }).value != true { bad += 1 }
        let high = await Task.detached(priority: .high) { await withTaskGroup(of: Bool.self) { g -> Bool in
            for _ in 0..<5 { g.addTask { now() >= .high } }
            var ok = true
            while let r = await g.next() { ok = ok && r }
            return ok
        } }.value
        let low = Task.detached(priority: .low) { () -> TaskPriority in for _ in 0..<30 { await Task.yield() }; return now() }
        let seen = await Task.detached(priority: .high) { await low.value }.value
        let unstructured = await Task.detached(priority: .utility) { await Task { Task.basePriority == .utility }.value }.value
        if !high || seen < .low || !unstructured { bad += 1 }
    }
    return "bad \(bad)"
}
