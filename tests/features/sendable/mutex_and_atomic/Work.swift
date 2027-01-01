import Synchronization
final class Shared: Sendable {
    let list = Mutex<[Int]>([])
    let n = Atomic<Int>(0)
    let p = Probe(0)
}
func run(_ rounds: Int) async -> String {
    var bad = 0
    for _ in 0..<rounds {
        let s = Shared()
        await withTaskGroup(of: Void.self) { g in
            for i in 0..<50 { g.addTask { s.list.withLock { $0.append(i) }; s.n.wrappingAdd(i, ordering: .relaxed) } }
        }
        if s.list.withLock({ $0.reduce(0, +) }) != 1225 || s.n.load(ordering: .relaxed) != 1225 { bad += 1 }
    }
    return "bad \(bad)"
}
