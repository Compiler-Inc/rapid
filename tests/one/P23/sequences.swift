// Asynchronous sequences that throw, with every way out of the loop.
@MainActor func ui() -> Int { 1 }
@concurrent nonisolated func work() async -> Int { 1 }
nonisolated struct Steps: AsyncSequence, AsyncIteratorProtocol, Sendable {
    typealias Element = Int
    mutating func next(isolation actor: isolated (any Actor)?) async throws -> Int? { nil }
    func makeAsyncIterator() -> Steps { self }
}
@concurrent nonisolated func ways(_ s: Steps, _ a: Bool, _ b: Bool) async throws -> Int {
    for try await x in s {
        if a { continue }
        if b { break }
        async let c = work()
        if a { return await c }
        _ = await ui()
    }
    return 2
}
@MainActor func onMain(_ s: Steps) async -> Int {
    do { for try await x in s { _ = await work(); return x } } catch { return ui() }
    return 1
}
@concurrent nonisolated func nested(_ s: Steps) async throws {
    outer: for try await _ in s { for try await _ in s { _ = await ui(); continue outer } }
}
@MainActor func filtered(_ s: Steps) async throws { for try await x in s { _ = await work() } }
actor Reader { var n = 0; func read(_ s: Steps) async throws { for try await x in s { n = x } } }
