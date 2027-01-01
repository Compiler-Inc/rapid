@available(macOS 15.0, *)
struct Mapped<Base: AsyncSequence, NewFailure: Error>: AsyncSequence, Sendable
    where Base: Sendable, Base.Element: Sendable {
    typealias Element = Base.Element
    typealias Failure = NewFailure
    let base: Base
    struct AsyncIterator: AsyncIteratorProtocol {
        var inner: Base.AsyncIterator
        mutating func next() async throws(NewFailure) -> Element? { nil }
    }
    func makeAsyncIterator() -> AsyncIterator { AsyncIterator(inner: base.makeAsyncIterator()) }
}
@available(macOS 15.0, *)
extension AsyncSequence where Self: Sendable {
    func remapFailure<E: Error>(_ f: @escaping @Sendable (Failure) -> E) -> some AsyncSequence<Element, E> & Sendable
        where Element: Sendable {
        Mapped(base: self)
    }
}
@available(macOS 15.0, *)
struct Flattened<Base: AsyncSequence & Sendable, Inner: AsyncSequence & Sendable>: AsyncSequence, Sendable
    where Base.Element: Sendable, Inner.Element: Sendable, Base.Failure == Inner.Failure {
    typealias Element = Inner.Element
    typealias Failure = Inner.Failure
    let base: Base
    let transform: @Sendable (Base.Element) -> Inner
    struct AsyncIterator: AsyncIteratorProtocol {
        mutating func next() async throws(Failure) -> Element? { nil }
    }
    func makeAsyncIterator() -> AsyncIterator { AsyncIterator() }
}
@available(macOS 15.0, *)
extension AsyncSequence where Self: Sendable {
    func flattenLatest<T: AsyncSequence & Sendable>(_ transform: @escaping @Sendable (Element) -> T) -> some AsyncSequence<T.Element, T.Failure> & Sendable
        where Failure == Never, T.Element: Sendable, Element: Sendable {
        Flattened(base: self.remapFailure { _ -> T.Failure in fatalError() }, transform: transform)
    }
}
print("ok")
