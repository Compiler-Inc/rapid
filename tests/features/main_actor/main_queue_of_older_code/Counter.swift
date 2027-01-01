import Foundation

func say(_ what: String) { print(what, Thread.isMainThread) }

/// Knows nothing about actors, as code from before them does.
final class Counter: @unchecked Sendable {
    var count = 0
    let done = DispatchSemaphore(value: 0)

    func later() {
        DispatchQueue.main.async { [weak self] in
            self?.count += 1
            say("weak \(self?.count ?? -1)")
        }
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.02) { self.finish("after") }
    }

    func finish(_ how: String) {
        count += 10
        say("\(how) \(count)")
    }

    /// There and back, as with work that ends on the main queue.
    func work(_ completion: @escaping @Sendable (Int) -> Void) {
        DispatchQueue.global().async {
            let sum = (1...10).reduce(0, +)
            DispatchQueue.main.async {
                [1, 2].forEach { self.count += $0 * sum }
                completion(self.count)
            }
        }
    }

    func value() -> Int { DispatchQueue.main.sync { count } }

    /// A task that is made there stays on the main actor.
    func task() {
        DispatchQueue.main.async {
            onMain("called")
            DispatchQueue.main.async { onMain("inside") }
            Task { say("task") }
        }
    }

    /// Another name for the queue says nothing about the actor.
    func byAnotherName() {
        Queue.main.async {
            Task {
                say("free task")
                self.done.signal()
            }
        }
    }
}

typealias Queue = DispatchQueue

@MainActor func onMain(_ what: String) { say("on main, \(what)") }

/// The closure is @Sendable by itself or for the code around it, or not at all.
@MainActor final class Screen {
    var lines = [String]()
    func add(_ line: String) {
        DispatchQueue.main.async { self.lines.append(line) }
        DispatchQueue.main.async { @MainActor in self.lines.append(line + "!") }
        DispatchQueue.main.async(execute: { @Sendable in self.lines.append(line + "?") })
    }
    nonisolated func addFromAnywhere(_ line: String) {
        DispatchQueue.main.async(group: nil, qos: .userInitiated) { self.lines.append(line) }
    }
}
