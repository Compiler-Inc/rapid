enum Trouble: Error { case at(Int) }
@available(macOS 15, iOS 18, *)
struct Checked: AsyncSequence {
    typealias Element = Int
    typealias Failure = Trouble
    let limit: Int
    struct AsyncIterator: AsyncIteratorProtocol {
        typealias Failure = Trouble
        let limit: Int
        var n = 0
        mutating func next() async throws(Trouble) -> Int? {
            try await next(isolation: nil)
        }
        mutating func next(isolation actor: isolated (any Actor)?) async throws(Trouble) -> Int? {
            n += 1
            if n > limit { throw .at(n) }
            return n
        }
    }
    func makeAsyncIterator() -> AsyncIterator { AsyncIterator(limit: limit) }
}
