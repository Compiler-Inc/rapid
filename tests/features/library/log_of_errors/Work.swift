import Foundation
import OSLog

struct Broken: Error { let code: Int }

@MainActor final class Worker {
    let id: Int
    private let log = Logger(subsystem: "tests.log-of-errors", category: "worker")
    init(id: Int) { self.id = id }

    func fail(_ error: any Error, _ name: String?, _ on: Bool) {
        log.error("worker \(self.id) failed with \(error, privacy: .public)")
        log.error("code \((error as? Broken)?.code ?? -1) for \(name ?? "nobody", privacy: .public)")
        log.notice("it is \(on ? "on" : "off", privacy: .public), \(String(describing: name), privacy: .public)")
        defer { log.notice("the end of \(self.id)") }
        if on { log.warning("""
            two lines, 50%
            and \(name?.count ?? 0) letters
            """) }
    }
}

@MainActor func work() async {
    let some: Worker? = Worker(id: 3), none: Worker? = nil
    some?.fail(Broken(code: 5), "abc", true)
    none?.fail(Broken(code: 6), "abc", true)
    await Task { [weak some] in some?.fail(Broken(code: 7), nil, false) }.value
}

func read() throws {
    let store = try OSLogStore(scope: .currentProcessIdentifier)
    let mine = NSPredicate(format: "subsystem == %@", "tests.log-of-errors")
    for case let entry as OSLogEntryLog in try store.getEntries(matching: mine) {
        print(entry.level.rawValue, entry.composedMessage, "|", entry.formatString)
    }
}
