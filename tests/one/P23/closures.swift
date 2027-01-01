// Closures that wait, and their isolation.
@MainActor func ui() -> Int { 1 }
@concurrent nonisolated func work() async -> Int { 1 }
@concurrent nonisolated func run(_ f: () async -> Int) async -> Int { await f() }
nonisolated func keep(_ f: @escaping @Sendable () async -> Int) {}
nonisolated func holds(_ f: @escaping @MainActor @Sendable () async -> Int) {}
nonisolated func here(_ f: () -> (any Actor)?) {}
actor Counter {
    var n = 1
    func get() -> Int { 1 }
    func a() async -> Int { await run { _ = await work(); return self.get() } }
    func b() { keep { await self.get() } }
    func c() { here { #isolation } }
    func d() { here { _ = self.n; return #isolation } }
}
@MainActor func m1() { keep { await ui() } }
@MainActor func m2() { holds { _ = await work(); return ui() } }
@MainActor func m3() { here { #isolation } }
@MainActor func m5() async -> Int { await run { _ = await work(); return ui() } }
nonisolated func p3(_ c: Counter) { keep { await c.get() } }
nonisolated func n1() { here { #isolation } }
@concurrent nonisolated func local() async -> Int {
    @MainActor func inner() async -> Int { _ = await work(); return ui() }
    return await inner()
}
