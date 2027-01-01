struct Multiples: AsyncSequence {
    typealias Element = Int
    let base: Int

    struct AsyncIterator: AsyncIteratorProtocol {
        let base: Int
        var count = 0

        mutating func next() async -> Int? {
            count += 1
            await Task.yield()
            return base * count
        }
    }

    func makeAsyncIterator() -> AsyncIterator {
        return AsyncIterator(base: base)
    }
}
