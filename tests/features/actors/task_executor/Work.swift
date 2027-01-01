import Dispatch
final class Pool: TaskExecutor, @unchecked Sendable {
    let queue = DispatchQueue(label: "pool", attributes: .concurrent)
    let key = DispatchSpecificKey<Int>()
    init() { queue.setSpecific(key: key, value: 7) }
    func enqueue(_ job: consuming ExecutorJob) {
        let j = UnownedJob(job)
        queue.async { j.runSynchronously(on: self.asUnownedTaskExecutor()) }
    }
    var here: Bool { DispatchQueue.getSpecific(key: key) == 7 }
}
func work(_ p: Pool) async -> Bool { let a = p.here; await Task.yield(); return a && p.here }
func run(_ rounds: Int) async -> String {
    var bad = 0
    let pool = Pool()
    for _ in 0..<rounds {
        let ok = await withTaskExecutorPreference(pool) { await work(pool) }
        async let child = withTaskExecutorPreference(pool) { await withTaskGroup(of: Bool.self) { g in
            for _ in 0..<10 { g.addTask { await work(pool) } }
            var all = true
            for await r in g { all = all && r }
            return all
        } }
        let t = Task(executorPreference: pool) { await work(pool) }
        let c = await child, v = await t.value
        if !ok || !c || !v { bad += 1 }
    }
    return "bad \(bad)"
}
