import Foundation

/// The fault: between the look at `open` and the entry in `waiting` the gate may open, and nobody wakes the one who waits.
final class Gate: @unchecked Sendable {
    private let lock = NSLock()
    private var open = false
    private var waiting: [CheckedContinuation<Void, Never>] = []

    private func isOpen() -> Bool {
        lock.lock()
        defer { lock.unlock() }
        return open
    }

    func pass(late: Bool) async {
        if isOpen() { return }
        if late { await Task.yield() }
        await withCheckedContinuation { (c: CheckedContinuation<Void, Never>) in
            lock.lock()
            waiting.append(c)
            lock.unlock()
        }
    }

    func opened() {
        lock.lock()
        open = true
        let all = waiting
        waiting = []
        lock.unlock()
        for c in all { c.resume() }
    }

    func count() -> Int {
        lock.lock()
        defer { lock.unlock() }
        return waiting.count
    }
}

func work(disturbed: Bool) async -> String {
    if !disturbed {
        let gate = Gate()
        gate.opened()
        await gate.pass(late: false)
        return "passed"
    }
    for _ in 0..<200 {
        let gate = Gate()
        let one = Task { await gate.pass(late: true) }
        for _ in 0..<3 { await Task.yield() }
        gate.opened()
        await one.value
    }
    return "passed"
}
