final class Ticker: AsyncSequence, AsyncIteratorProtocol {
    typealias Element = Int
    var now: Int
    init(_ n: Int) { now = n }
    deinit { print("ticker gone") }
    func next() async -> Int? {
        now -= 1
        return now >= 0 ? now : nil
    }
    func makeAsyncIterator() -> Ticker { self }
}
