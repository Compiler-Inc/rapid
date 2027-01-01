// Isolation in odd places.
@MainActor func ui() -> Int { 1 }
@MainActor func uiFails() throws -> Int { 1 }
@concurrent nonisolated func work() async -> Int { 1 }
@concurrent nonisolated func forever() async -> Never { while true {} }
@MainActor func stops() -> Never { while true {} }
nonisolated func add(_ a: Int, _ b: Int) -> Int { a }
actor Counter {
    var n = 1
    init() {}
    func get() -> Int { 1 }
    func take(_ x: Int, _ y: Int) -> Int { x }
    func here() -> (any Actor)? { #isolation }
    func hereLater() async -> (any Actor)? { _ = await work(); return #isolation }
    @concurrent nonisolated func free() async -> (any Actor)? { #isolation }
    nonisolated func freeSync() -> (any Actor)? { #isolation }
    func other(_ c: Counter) async -> Int { await c.get() }
}
@globalActor struct Shelf { static var shared: Counter { Counter() } }
@Shelf func shelf() -> Int { 1 }
@Shelf func onShelf() async -> Int { _ = shelf(); return await ui() }
@Shelf func shelfHere() -> (any Actor)? { #isolation }
@MainActor func toShelf() async -> Int { await shelf() }
actor Keeper<T: Sendable> {
    func get(_ x: T) -> T { x }
    func own(_ x: T) async -> T { _ = await work(); return get(x) }
    func here() -> (any Actor)? { #isolation }
}
@concurrent nonisolated func keep<T: Sendable>(_ k: Keeper<T>, _ x: T) async -> T { await k.get(x) }
func generic<A: Actor>(_ a: isolated A) async -> Int { _ = await work(); _ = #isolation; return 1 }
func anyone(_ a: isolated any Actor) async -> Int { _ = await work(); _ = #isolation; return 1 }
func someone(_ x: Int, _ a: isolated (any Actor)?, _ y: Int) async -> Int { _ = await ui(); _ = #isolation; return 1 }
@concurrent nonisolated func order(_ c: Counter) async -> Int { await c.take(ui(), work()) }
@concurrent nonisolated func orderFails(_ c: Counter) async throws -> Int { await c.take(try uiFails(), work()) }
@concurrent nonisolated func never() async { await forever() }
@MainActor func neverMain() async { await forever() }
@concurrent nonisolated func neverThere(_ x: Bool) async -> Int { if x { await stops() }; return 1 }
@concurrent nonisolated func caught() async -> Int { do { return try await uiFails() } catch { return await ui() } }
@concurrent nonisolated func maybe() async -> Int? { try? await uiFails() }
@concurrent nonisolated func short(_ x: Bool) async -> Int { x ? await ui() : await work() }
@MainActor final class Screen {
    var title = 1
    var twice: Int { 2 }
    nonisolated init() {}
    func show() async -> Int { _ = await work(); return title }
    static func all() -> Int { 1 }
    @concurrent nonisolated func free() async -> Int { await show() }
}
@concurrent nonisolated func screen(_ s: Screen) async -> Int { _ = await s.title; _ = await s.twice; _ = await Screen.all(); return await s.show() }
@concurrent nonisolated func erasedFails(_ f: @isolated(any) () throws -> Int) async throws -> Int { try await f() }
@concurrent nonisolated func erasedAsync(_ f: @isolated(any) () async -> Int) async -> Int { await f() }
@concurrent nonisolated func value(_ f: @MainActor @Sendable () -> Int) async -> Int { await f() }
@MainActor func valueHere(_ f: @MainActor @Sendable () -> Int, _ g: () async -> Int) async -> Int { _ = f(); return await g() }
@concurrent nonisolated func nothing() async {}
