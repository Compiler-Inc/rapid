import Synchronization

final class Once: Sendable {
    private let isFirst = Mutex(true)

    func take() -> Bool {
        isFirst.withLock { isFirst in
            let first = isFirst
            isFirst = false
            return first
        }
    }
}

final class Completion: @unchecked Sendable {
    private let handler: () -> Void
    private let called = Mutex(false)

    init(_ handler: @escaping () -> Void) {
        self.handler = handler
    }

    func call() {
        let first = called.withLock { called in
            if called {
                return false
            }
            called = true
            return true
        }
        if first {
            handler()
        }
    }
}

final class Maker: Sendable {
    final class Tool: Sendable {
        let number: Int
        init(_ number: Int) { self.number = number }
        deinit { print("tool gone", number) }
    }

    private let tool = Mutex<Tool?>(nil)

    var made: Tool {
        tool.withLock { existing in
            if let existing {
                return existing
            }
            let created = Tool(7)
            existing = created
            return created
        }
    }

    func drop() -> Tool? {
        tool.withLock { running in
            let stopped = running
            running = nil
            return stopped
        }
    }
}
