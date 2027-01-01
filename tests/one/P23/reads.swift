// Reads and calls whose actor, value or error is found on the way.
nonisolated enum Bad: Error { case one }
nonisolated struct Point: Sendable { var x: Int; var y: Int }
nonisolated final class Box: Sendable { init() {} }
@MainActor func ui() -> Int { 1 }
@concurrent nonisolated func work() async -> Int { 1 }
actor Counter {
    var n = 1
    let fixed = 2
    var point = Point(x: 1, y: 2)
    var box: Box? = nil
    var later: Int { get async { await work() } }
    var fails: Int { get throws { 1 } }
    var both: Int { get async throws { await work() } }
    init() {}
    subscript(_ i: Int) -> Int { i }
    func get() -> Int { 1 }
    func next() -> Counter { self }
    func change(_ f: (inout Int) -> Void) { f(&n) }
}
@concurrent nonisolated func make() async -> Counter { Counter() }
nonisolated func add(_ a: Int, _ b: Int) -> Int { a }
nonisolated func use(_ a: Box?) {}
@concurrent nonisolated func getters(_ c: Counter) async throws -> Int {
    _ = await c.later
    _ = try await c.fails
    _ = try await c.both
    return await c[3]
}
    _ = await c.point.x
    use(await c.box)
    return c.fixed
}
@concurrent nonisolated func made() async -> Int { await make().get() }
@concurrent nonisolated func chained(_ c: Counter) async -> Int { await c.next().next().get() }
@concurrent nonisolated func sums(_ c: Counter) async -> Int { add(await c.n, add(await ui(), await work())) }
@concurrent nonisolated func optional(_ c: Counter?) async -> Int? { await c?.get() }
@MainActor func forced(_ c: Counter?) async -> Int { await c!.get() }
@concurrent nonisolated func condition(_ c: Counter, _ b: Bool) async -> Int { if b, let x = await c.box { use(x); return await ui() }; return 2 }
@concurrent nonisolated func rethrower(_ f: () async throws -> Int) async rethrows -> Int { try await f() }
