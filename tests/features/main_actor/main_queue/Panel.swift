import Foundation

@MainActor final class Panel {
    var shown = 0
    let name: String
    init(name: String) { self.name = name }

    func show(_ n: Int) {
        shown += n
        print(name, shown, Thread.isMainThread)
    }

    /// The closure belongs to the main actor because of how the queue is written.
    nonisolated func later(_ n: Int) {
        DispatchQueue.main.async { self.show(n) }
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.02) { [weak self] in self?.show(n * 10) }
    }
}

enum OnMain {
    static func run(_ body: @escaping @Sendable @MainActor () -> Void) {
        if Thread.isMainThread {
            MainActor.assumeIsolated { body() }
        } else {
            DispatchQueue.main.async { MainActor.assumeIsolated { body() } }
        }
    }
}
