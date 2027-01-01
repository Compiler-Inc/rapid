struct Future<T> {
    func map<U>(_ f: (T) -> U) -> Future<U> { fatalError() }
    func get() async throws -> T { fatalError() }
}
struct Stream: AsyncSequence {
    typealias Element = Int
    struct AsyncIterator: AsyncIteratorProtocol {
        mutating func next() async -> Int? { nil }
    }
    func makeAsyncIterator() -> AsyncIterator { AsyncIterator() }
}
struct Client {
    func fetch() async throws -> Stream { Stream() }
    func fetch() -> Future<Stream> { Future() }
    func ping() async throws {
        try await self.fetch().map { _ in }.get()
    }
}
print("ok")
