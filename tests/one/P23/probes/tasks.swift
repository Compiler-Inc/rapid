// Child tasks, asynchronous sequences and closures with an isolation.
@concurrent nonisolated func work(_ n: Int) async -> Int { n }
@concurrent nonisolated func risky(_ n: Int) async throws -> String { "\(n)" }

@concurrent nonisolated func childValue() async -> Int {
    async let a = work(1)
    return await a + a
}
@concurrent nonisolated func childThrows(_ stop: Bool) async throws -> String {
    async let a = risky(1)
    if stop { return "" }
    return try await a
}
@concurrent nonisolated func childUnused() async { async let _ = work(1) }
@concurrent nonisolated func childTuple() async -> Int {
    async let (a, b) = (work(1), work(2))
    return await a + b
}
@MainActor func childOnMain() async -> Int {
    async let a = work(1)
    async let b = work(2)
    return await a + b
}
@concurrent nonisolated func childGeneric<T: Sendable>(_ f: @Sendable () async -> T) async -> T {
    async let a = f()
    return await a
}
nonisolated struct Steps: AsyncSequence, AsyncIteratorProtocol {
    typealias Element = Int
    var i = 0
    nonisolated mutating func next() async -> Int? { i += 1; return i < 4 ? i : nil }
    nonisolated func makeAsyncIterator() -> Steps { self }
}
@concurrent nonisolated func loop() async -> Int {
    var sum = 0
    for await x in Steps() { if x == 2 { continue }; sum += x }
    return sum
}
@MainActor func loopOnMain(_ s: AsyncStream<Int>) async -> Int {
    var sum = 0
    for await x in s { sum += x }
    return sum
}
@concurrent nonisolated func loopThrows<S: AsyncSequence>(_ s: S) async throws -> Int where S.Element == Int {
    var sum = 0
    for try await x in s { sum += x }
    return sum
}
