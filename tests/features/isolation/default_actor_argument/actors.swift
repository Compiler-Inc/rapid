// The default of an isolated parameter gives an actor. An async callee goes there itself; the code around comes back.
actor Counter {
    static let shared = Counter()
    var n = 0
    func add() -> Int { n += 1; return n }
}
func anActor() -> (any Actor)? { Counter.shared }

func work(_ note: String, on actor: isolated Counter = .shared) async -> String {
    actor.assertIsolated()
    actor.n += 10
    return "\(note) \(actor.n)"
}
func any(_ actor: isolated (any Actor)? = anActor()) async throws -> Bool {
    actor?.assertIsolated()
    if actor == nil { throw CancellationError() }
    return actor === Counter.shared
}

func fromNowhere() async throws { print(await work("none"), try await any()) }
@MainActor func fromMain() async throws {
    MainActor.assertIsolated()
    print(await work("main"), try await any())
    MainActor.assertIsolated()
}
actor Other {
    var seen = 1
    func from() async throws {
        print(await work("other"), try await any(), try await any(Counter()))
        assertIsolated()
        seen += 1
        print(seen, await work("last", on: Counter.shared))
    }
}
func all() async throws {
    try await fromNowhere()
    try await fromMain()
    try await Other().from()
    print(await Counter.shared.add())
}
