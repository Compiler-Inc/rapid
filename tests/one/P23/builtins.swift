// flags: -parse-stdlib
// The functions of builtins.tt: what library code says with Builtin, an actor whose init waits, and deinits that run on an actor.
import Swift
import _Concurrency
@concurrent nonisolated func other() async -> Int { 1 }
func isolationOf(_ f: @escaping @isolated(any) () -> Int) -> (any Actor)? { return Builtin.extractFunctionIsolation(f) }
@concurrent nonisolated func waits(_ body: (Builtin.RawUnsafeContinuation) -> ()) async -> Int {
    return await Builtin.withUnsafeContinuation(body)
}
@MainActor func waitsFails(_ body: (Builtin.RawUnsafeContinuation) -> ()) async throws -> Int {
    return try await Builtin.withUnsafeThrowingContinuation(body)
}
actor Store {
    var n: Int
    init(_ x: Int) async {
        n = x
        _ = await other()
    }
}
actor Tank {
    isolated deinit {}
}
@MainActor class Screen {
    isolated deinit {}
}
