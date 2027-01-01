// The functions of caller.tt: code that runs on the actor of its caller, and what each isolation hands to it.
@MainActor func ui() -> Int { 1 }
@concurrent nonisolated func leaves() async -> Int { 1 }
nonisolated(nonsending) func stays() async -> Int { 1 }
nonisolated(nonsending) func staysFails() async throws -> Int { 1 }
actor Counter {
    func get() -> Int { 1 }
    func own() async -> Int { await stays() }
}
nonisolated(nonsending) func fromCaller(_ c: Counter) async throws -> Int {
    _ = await ui()
    _ = await leaves()
    _ = await c.get()
    _ = await stays()
    return try await staysFails()
}
@concurrent nonisolated func fromNone() async throws -> Int {
    _ = await stays()
    return try await staysFails()
}
@MainActor func fromMain() async -> Int { await stays() }
func fromParam(_ c: isolated Counter) async -> Int { await stays() }
func fromOptional(_ a: isolated (any Actor)?) async -> Int { await stays() }
nonisolated(nonsending) func callerHere() async -> (any Actor)? { #isolation }
