actor CounterSequence: AsyncSequence, AsyncIteratorProtocol {
    typealias Element = Int
    private var current = 0
    private let limit: Int

    init(limit: Int) {
        self.limit = limit
    }

    nonisolated func makeAsyncIterator() -> CounterSequence { self }

    func next() async throws -> Int? {
        guard current < limit else { return nil }
        current += 1
        return current
    }
}

actor Reader {
    var total = 0

    func sum(from seq: CounterSequence) async throws -> Int {
        for try await value in seq {
            total += value
        }
        return total
    }
}

func run() async throws {
    let reader = Reader()
    let seq = CounterSequence(limit: 4)
    print(try await reader.sum(from: seq))
}
