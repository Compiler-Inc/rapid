import Foundation
final class Semaphore: @unchecked Sendable {
    private let lock = NSLock()
    private var free: Int
    private var next = 0
    private var waiting: [(id: Int, c: CheckedContinuation<Bool, Never>)] = []
    private var gone: Set<Int> = []
    init(_ n: Int) { free = n }
    func wait() async -> Bool {
        let id = lock.withLock { next += 1; return next }
        return await withTaskCancellationHandler {
            await withCheckedContinuation { c in
                lock.lock()
                if gone.remove(id) != nil { lock.unlock(); c.resume(returning: false); return }
                if free > 0 { free -= 1; lock.unlock(); c.resume(returning: true); return }
                waiting.append((id, c)); lock.unlock()
            }
        } onCancel: {
            lock.lock()
            if let k = waiting.firstIndex(where: { $0.id == id }) { let c = waiting.remove(at: k).c; lock.unlock(); c.resume(returning: false) }
            else { gone.insert(id); lock.unlock() }
        }
    }
    func signal() {
        lock.lock()
        if waiting.isEmpty { free += 1; lock.unlock() } else { let c = waiting.removeFirst().c; lock.unlock(); c.resume(returning: true) }
    }
}
func run(_ rounds: Int) async -> String {
    var bad = 0
    for _ in 0..<rounds {
        let s = Semaphore(3)
        let ts = (0..<40).map { i in Task { () -> Int in
            guard await s.wait() else { return 0 }
            let p = Probe(i); await Task.yield(); s.signal(); return p.id >= 0 ? 1 : 2
        } }
        for (i, t) in ts.enumerated() where i % 5 == 0 { t.cancel() }
        var got = 0
        for t in ts { got += await t.value }
        if got < 32 || got > 40 { bad += 1 }
    }
    return "bad \(bad)"
}
