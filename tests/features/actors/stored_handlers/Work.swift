actor Bus {
    typealias Handler = @Sendable (Int) async throws -> Int
    private var handlers: [String: Handler] = [:]
    func on(_ name: String, _ h: @escaping Handler) { handlers[name] = h }
    func fire(_ name: String, _ v: Int) async throws -> Int { guard let h = handlers[name] else { return -1 }; return try await h(v) }
}
struct Odd: Error {}
func launch(_ f: sending @escaping @isolated(any) () async -> Int) -> Task<Int, Never> { Task { await f() } }
@MainActor func main5() -> Int { MainActor.preconditionIsolated(); return 5 }
func run(_ rounds: Int) async -> String {
    var bad = 0
    for r in 0..<rounds {
        let b = Bus(), p = Probe(r)
        await b.on("a") { v in await Task.yield(); return v + p.id }
        await b.on("b") { v in if v % 2 == 1 { throw Odd() }; return v }
        let x = try? await b.fire("a", 1), y = try? await b.fire("b", 3), z = try? await b.fire("c", 0)
        if x != r + 1 || y != nil || z != -1 { bad += 1 }
        if await launch({ @MainActor in main5() }).value != 5 { bad += 1 }
        let f: @MainActor () -> Int = main5
        if await f() != 5 { bad += 1 }
    }
    return "bad \(bad)"
}
