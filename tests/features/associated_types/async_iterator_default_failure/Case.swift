struct NonThrowingStream: AsyncSequence {
    typealias Element = Int

    struct Iterator: AsyncIteratorProtocol {
        var remaining: Int

        mutating func next() async -> Int? {
            if remaining <= 0 { return nil }
            remaining -= 1
            return remaining
        }
    }

    let count: Int

    func makeAsyncIterator() -> Iterator {
        Iterator(remaining: count)
    }
}

func failureTypeName<S: AsyncSequence>(_ stream: S) -> String {
    String(describing: S.Failure.self)
}

func checkStreamFailure() -> String {
    let name = failureTypeName(NonThrowingStream(count: 1))
    let iterName = String(describing: NonThrowingStream.Iterator.Failure.self)
    return "\(name) \(iterName)"
}
