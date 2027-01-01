// Actors: inits that wait, executors, deinits.
@MainActor func ui() -> Int { 1 }
@concurrent nonisolated func work() async -> Int { 1 }
@concurrent nonisolated func risky() async throws -> Int { 1 }
actor Early {
    var n: Int
    init() async { _ = await work(); n = await ui() }
}
actor Late {
    var n: Int
    var m = 2
    init(_ x: Int) async throws {
        n = x
        m = try await risky()
        _ = here()
    }
    func here() -> Int { 1 }
}
actor Child {
    var n: Int
    init() async {
        async let a = work()
        n = 1
        n = await a
    }
}
actor Lazy<T: Sendable> {
    var n: T
    init(_ x: T) async { n = x; _ = await work() }
    func get() -> T { n }
}
@MainActor final class Screen {
    var n: Int
    init() async { n = await work() }
}
@MainActor struct Line {
    var n: Int
    init() async { n = 1; _ = await work() }
}
nonisolated struct Free {
    var n: Int
    init() async { n = await ui() }
}
@globalActor actor Disk { static var shared: Disk { Disk() } }
@Disk final class Sector { isolated deinit {} }
