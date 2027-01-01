func run(_ rounds: Int) async -> String {
    var bad = 0
    if #available(macOS 26.0, iOS 26.0, *) {
        for r in 0..<rounds {
            let t = Task.immediate { () -> Int in await Task.yield(); return r }
            if await t.value != r { bad += 1 }
            let n = Task(name: "job \(r)") { Task.name ?? "none" }
            if await n.value != "job \(r)" { bad += 1 }
            let e = Task(priority: .low) {
                await withTaskPriorityEscalationHandler { for _ in 0..<20 { await Task.yield() }; return 1 } onPriorityEscalated: { _, _ in }
            }
            e.escalatePriority(to: .high)
            if await e.value != 1 { bad += 1 }
        }
    }
    return "bad \(bad)"
}
