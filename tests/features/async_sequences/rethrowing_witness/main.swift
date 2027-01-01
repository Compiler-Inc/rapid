struct Forward<Base: AsyncSequence>: AsyncSequence {
    typealias Element = Base.Element
    struct Iterator: AsyncIteratorProtocol {
        var inner: Base.AsyncIterator
        mutating func next() async rethrows -> Element? {
            try await inner.next()
        }
    }
    let source: Base
    func makeAsyncIterator() -> Iterator { Iterator(inner: source.makeAsyncIterator()) }
}
extension Forward: Sendable where Base: Sendable, Base.Element: Sendable {}
extension AsyncSequence where Element: Equatable {
    func forwarded() -> Forward<Self> { Forward(source: self) }
}
@available(macOS 15.0, *)
func source() -> some AsyncSequence<Int, Error> & Sendable {
    AsyncThrowingStream<Int, Error> { $0.finish() }
}
@available(macOS 15.0, *)
func values() -> some AsyncSequence<Int, Error> & Sendable {
    source().forwarded()
}
if #available(macOS 15.0, *) {
    _ = values()
    print("ok")
}
