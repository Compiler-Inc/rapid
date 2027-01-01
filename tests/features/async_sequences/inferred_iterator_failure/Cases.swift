struct Counter: AsyncSequence {
    typealias Element = Int
    struct Iterator: AsyncIteratorProtocol {
        var nextValue: Int
        mutating func next() async -> Int? {
            guard nextValue > 0 else { return nil }
            defer { nextValue -= 1 }
            return nextValue
        }
    }
    let start: Int
    func makeAsyncIterator() -> Iterator {
        Iterator(nextValue: start)
    }
}

struct Pipe<Base: AsyncSequence, Signal: AsyncSequence>: AsyncSequence {
    typealias Element = Base.Element
    struct Iterator: AsyncIteratorProtocol {
        var iter: Base.AsyncIterator
        mutating func next() async throws -> Base.Element? {
            try await iter.next()
        }
    }
    let base: Base
    let signal: Signal
    func makeAsyncIterator() -> Iterator {
        Iterator(iter: base.makeAsyncIterator())
    }
}

struct Runner {
    func pair(_ n: Int) -> Pipe<Counter, Counter> {
        Pipe(base: Counter(start: n), signal: Counter(start: 1))
    }
}

extension AsyncSequence {
    func withCounter(_ n: Int) -> Pipe<Self, Counter> {
        Pipe(base: self, signal: Counter(start: n))
    }
}
