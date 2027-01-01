// Where code runs: every way into an isolation and back. Raw SIL of this file, with both defaults of the module, is what
// the lowering of hops is compared with.
public actor Counter {
    var n = 0
    let id: Int
    init(id: Int) { self.id = id }
    func get() -> Int { n }
    func add(_ x: Int) throws -> Int { n += x; return n }
    func twice() async -> Int { let a = get(); let b = await leaves(); return a + b }
    var view: Int { n + 1 }
    nonisolated func outside() async -> Int { await get() }
}
@MainActor var title = 1
@MainActor func ui() -> Int { 1 }
@MainActor func uiAsync() async -> Int { ui() }
@concurrent nonisolated func leaves() async -> Int { 2 }
nonisolated(nonsending) func stays() async -> Int { 3 }
nonisolated func plain() -> Int { 4 }

// the same calls from code of each isolation
@concurrent nonisolated func fromNone(_ c: Counter) async throws -> Int {
    let a = await c.get()
    let b = try await c.add(a)
    let d = await ui()
    let e = await uiAsync()
    let g = await leaves()
    let h = await stays()
    return b + d + e + g + h + plain()
}
nonisolated(nonsending) func fromCaller(_ c: Counter) async -> Int {
    let a = await c.get()
    let b = await ui()
    let d = await stays()
    let e = await leaves()
    return a + b + d + e
}
@MainActor func fromMain(_ c: Counter) async -> Int {
    let a = await c.get()
    let b = ui()
    let d = await uiAsync()
    let e = await stays()
    let g = await leaves()
    return a + b + d + e + g
}
func fromParam(_ c: isolated Counter) async -> Int {
    let a = c.get()
    let b = await ui()
    let d = await stays()
    return a + b + d
}
func fromOptional(_ i: isolated (any Actor)? = #isolation) async -> Int {
    let a = await ui()
    let b = await stays()
    return a + b
}
@concurrent nonisolated func reads(_ c: Counter) async -> Int {
    let a = await c.n
    let b = await c.view
    let d = await title
    return a + b + d + c.id
}
@concurrent nonisolated func argument(_ c: Counter) async -> Int { await fromParam(c) }
@concurrent nonisolated func optionalArgument(_ c: Counter) async -> Int {
    let a = await fromOptional()
    let b = await fromOptional(c)
    return a + b
}
@MainActor func optionalFromMain() async -> Int { await fromOptional() }
@concurrent nonisolated func erased(_ f: @isolated(any) () -> Int) async -> Int { await f() }
@concurrent nonisolated func erasedAsync(_ f: @isolated(any) () async throws -> Int) async throws -> Int { try await f() }
@concurrent nonisolated func values(_ f: @MainActor () -> Int, _ g: () async -> Int,
                                    _ h: nonisolated(nonsending) () async -> Int) async -> Int {
    let a = await f()
    let b = await g()
    let d = await h()
    return a + b + d
}
func unmarkedAsync() async -> Int { await ui() }
func unmarkedSync() -> Int { 5 }
