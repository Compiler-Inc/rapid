// Code on the actor of its caller, in odd places.
@MainActor func ui() -> Int { 1 }
@concurrent nonisolated func work() async -> Int { 1 }
@concurrent nonisolated func risky() async throws -> Int { 1 }
nonisolated(nonsending) func stays(_ x: Int) async -> Int { x }
nonisolated(nonsending) func staysFails() async throws -> Int { 1 }
nonisolated(nonsending) func generic<T: Sendable>(_ x: T) async -> T { x }
actor Counter {
    var n = 1
    init() {}
    func get() -> Int { 1 }
    nonisolated(nonsending) func near() async -> Int { await get() }
    func own() async -> Int { _ = await near(); return await stays(n) }
}
nonisolated(nonsending) func children(_ c: Counter) async throws -> Int {
    async let a = work()
    async let b = risky()
    _ = await a
    _ = try await b
    return await c.near()
}
nonisolated(nonsending) func loops(_ n: Bool) async -> Int {
    while n { _ = await stays(ui()) }
    return await generic(1)
}
nonisolated(nonsending) func handles() async -> Int {
    do { return try await staysFails() } catch { return await stays(2) }
}
nonisolated(nonsending) func hereTwice() async -> (any Actor)? { _ = await ui(); return #isolation }
nonisolated struct Point {
    var x = 1
    nonisolated(nonsending) mutating func move() async { x = await stays(x) }
    nonisolated(nonsending) static func make() async -> Point { Point() }
}
@MainActor func points() async -> Point { var p = await Point.make(); await p.move(); return p }
@MainActor func calls(_ f: nonisolated(nonsending) (Int) async -> Int) async -> Int { await f(1) }
@concurrent nonisolated func callsNone(_ f: nonisolated(nonsending) (Int) async -> Int) async -> Int { await f(1) }
func param(_ a: isolated Counter) async -> Int { await a.near() }
func existential(_ a: isolated any Actor) async -> Int { await stays(1) }
func archetype<A: Actor>(_ a: isolated A) async -> Int { await stays(1) }
