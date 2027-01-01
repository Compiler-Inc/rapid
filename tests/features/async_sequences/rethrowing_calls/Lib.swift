struct Late: Error { let at: Int }
struct Steps: AsyncSequence {
    typealias Element = Int
    let values: [Int]
    let failsAt: Int
    struct AsyncIterator: AsyncIteratorProtocol {
        let values: [Int]
        let failsAt: Int
        var at = 0
        mutating func next() async throws -> Int? {
            if at == failsAt { throw Late(at: at) }
            guard at < values.count else { return nil }
            defer { at += 1 }
            return values[at]
        }
    }
    func makeAsyncIterator() -> AsyncIterator { AsyncIterator(values: values, failsAt: failsAt) }
}
struct Calm: AsyncSequence, AsyncIteratorProtocol {
    typealias Element = Int
    var left: Int
    mutating func next() async -> Int? {
        left -= 1
        return left >= 0 ? left : nil
    }
    func makeAsyncIterator() -> Calm { self }
}
func count<S: AsyncSequence>(_ s: S, where test: (S.Element) -> Bool) async rethrows -> Int {
    var n = 0
    for try await e in s where test(e) { n += 1 }
    return n
}
