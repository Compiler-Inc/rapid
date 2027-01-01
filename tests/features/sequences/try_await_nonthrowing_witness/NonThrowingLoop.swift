struct SingleStream<Element: Sendable>: AsyncSequence, Sendable {
    let value: Element

    struct AsyncIterator: AsyncIteratorProtocol {
        var remaining: Element?

        mutating func next() async -> Element? {
            let nextValue = remaining
            remaining = nil
            return nextValue
        }
    }

    func makeAsyncIterator() -> AsyncIterator {
        AsyncIterator(remaining: value)
    }
}

func consumeWithTry<T: Sendable>(_ value: T) async throws -> Int {
    let stream = SingleStream(value: value)
    var count = 0
    for try await _ in stream {
        count += 1
    }
    return count
}
