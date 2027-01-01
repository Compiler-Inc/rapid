// Code that belongs to an actor: inits, closures, checks of the executor, the isolation as a value.
@concurrent nonisolated func other() async -> Int { 2 }
nonisolated(nonsending) func stays() async -> Int { 3 }
actor Store {
    var n: Int
    var name: String
    init(_ x: Int) { n = x; name = "" }
    init(later x: Int) async { n = x; let y = await other(); name = "\(y)" ; n = y }
    init(first x: Int) async throws { n = x; name = "a"; _ = await other(); n = 1 }
    func start(_ use: (() -> Int) -> Int) -> Int { use { self.n } }
    func here() -> (any Actor)? { #isolation }
    func task() { Task { self.n += 1 } }
    deinit { }
}
@MainActor final class Model {
    var n = 0
    init() async { n = await other() }
    func run() -> Task<Void, Never> { Task { self.n += 1 } }
    func handler() -> @MainActor () -> Void { { self.n += 1 } }
    func asyncHandler() -> () async -> Void { { self.n += await other() } }
    func noHop() async { await helper() }
    func helper() async { }
    isolated deinit { n = 0 }
}
@MainActor func isolationOnMain() -> (any Actor)? { #isolation }
@concurrent nonisolated func isolationOfNone() async -> (any Actor)? { #isolation }
nonisolated(nonsending) func isolationOfCaller() async -> (any Actor)? { #isolation }
func isolationOfParam(_ s: isolated Store) -> (any Actor)? { #isolation }
nonisolated func isolationOfSync() -> (any Actor)? { #isolation }
func passOn(_ s: isolated (any Actor)?) async -> Int { await stays() }
nonisolated func makes() -> @concurrent () async -> Int { { await other() } }
nonisolated func makesNonsending() -> nonisolated(nonsending) () async -> Int { { await stays() } }
@MainActor func erase() -> @isolated(any) () -> Int { { 1 } }
@main struct Program { static func main() async throws { _ = await other() } }
