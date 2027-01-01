import Dispatch

/// A closure marked @concurrent runs on no actor, whatever the code around it runs on.
func place() -> String { String(cString: __dispatch_queue_get_label(nil)) == "com.apple.main-thread" ? "main" : "away" }

func added(_ x: Int) async -> Int { await Task { @concurrent in x + 1 }.value }

@MainActor final class Screen {
    var count = 2
    func captured(_ x: Int) async -> String {
        let task = Task(priority: .utility) { @concurrent [x] in "\(x * 2) " + place() }
        return await task.value + " " + place()
    }
    func plain() async -> String { await Task { "\(count) " + place() }.value }
    func sends(_ work: @Sendable () async -> String) async -> String { await work() }
    func onMain(_ work: @MainActor () async -> String) async -> String { await work() }
    func sent() async -> String { await sends { @concurrent in place() } + " " + place() }
    func converted() async -> String { await onMain { @concurrent in place() } + " " + place() }
    func kept() async -> String { await onMain { place() } + " " + place() }
}
