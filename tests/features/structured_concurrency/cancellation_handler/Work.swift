import Foundation
final class Flag: @unchecked Sendable {
    private let lock = NSLock()
    private var set = 0
    let p = Probe(0)
    func raise() { lock.lock(); set += 1; lock.unlock() }
    var n: Int { lock.lock(); defer { lock.unlock() }; return set }
}
func guarded(_ f: Flag) async -> Int {
    await withTaskCancellationHandler {
        var spins = 0
        while !Task.isCancelled || f.n == 0 { spins += 1; await Task.yield() }
        return min(spins, 0)
    } onCancel: { f.raise() }
}
func run(_ rounds: Int) async -> String {
    var bad = 0
    for r in 0..<rounds {
        let f = Flag(), late = Flag()
        let t = Task { await guarded(f) }
        for _ in 0..<(r % 5) { await Task.yield() }
        t.cancel(); t.cancel()
        if await t.value != 0 || f.n != 1 { bad += 1 }
        let u = Task { await withTaskCancellationHandler { 5 } onCancel: { late.raise() } }
        let v = await u.value
        u.cancel()
        if v != 5 || late.n != 0 { bad += 1 }
        let w = Task { () -> Int in
            while !Task.isCancelled { await Task.yield() }
            return await guarded(late)
        }
        w.cancel()
        if await w.value != 0 || late.n != 1 { bad += 1 }
    }
    return "bad \(bad)"
}
