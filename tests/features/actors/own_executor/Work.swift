import Dispatch
final class QueueExecutor: SerialExecutor {
    let queue = DispatchQueue(label: "q")
    func enqueue(_ job: consuming ExecutorJob) {
        let j = UnownedJob(job)
        queue.async { j.runSynchronously(on: self.asUnownedSerialExecutor()) }
    }
    func checkIsolated() { dispatchPrecondition(condition: .onQueue(queue)) }
}
actor OnQueue {
    private let executor = QueueExecutor()
    let p = Probe(0)
    nonisolated var unownedExecutor: UnownedSerialExecutor { executor.asUnownedSerialExecutor() }
    var n = 0
    func add() { dispatchPrecondition(condition: .onQueue(executor.queue)); n += 1 }
    func value() -> Int { preconditionIsolated(); return n }
    nonisolated func fromQueue(_ done: @escaping @Sendable (Int) -> Void) {
        executor.queue.async { done(self.assumeIsolated { $0.n += 1; return $0.n }) }
    }
}
func run(_ rounds: Int) async -> String {
    var bad = 0
    for _ in 0..<rounds {
        let a = OnQueue()
        await withTaskGroup(of: Void.self) { g in for _ in 0..<50 { g.addTask { await a.add() } } }
        let v = await withCheckedContinuation { c in a.fromQueue { c.resume(returning: $0) } }
        let w = await a.value()
        if v != 51 || w != 51 { bad += 1 }
    }
    return "bad \(bad)"
}
