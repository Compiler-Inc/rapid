import Dispatch
actor OnQueue {
    private let queue = DispatchSerialQueue(label: "own")
    nonisolated var unownedExecutor: UnownedSerialExecutor { queue.asUnownedSerialExecutor() }
    private var n = 0
    let p = Probe(0)
    func add() async { dispatchPrecondition(condition: .onQueue(queue)); let k = n; n = k + 1; await Task.yield(); dispatchPrecondition(condition: .onQueue(queue)) }
    func value() -> Int { n }
}
actor Usual { func call(_ q: OnQueue) async -> Int { await q.add(); preconditionIsolated(); return await q.value() } }
func run(_ rounds: Int) async -> String {
    var bad = 0
    for _ in 0..<rounds {
        let q = OnQueue(), u = Usual()
        await withTaskGroup(of: Void.self) { g in for _ in 0..<30 { g.addTask { await q.add() } } }
        if await u.call(q) != 31 { bad += 1 }
    }
    return "bad \(bad)"
}
