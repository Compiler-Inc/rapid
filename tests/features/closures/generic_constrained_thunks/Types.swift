public struct Box<T: Hashable & Sendable>: Sendable {
    public var value: T
    public init(_ value: T) { self.value = value }
}

public enum TaggedError<T: Hashable & Sendable>: Error, Sendable {
    case rejected(Set<T>)
}

public class SetHandler<T: Hashable> {
    public init() {}
    public func count(_ items: Set<T>) -> Int { items.count }
}

public struct Holder<T> {
    public var items: [T]
    public init(_ items: [T]) { self.items = items }
}

extension Holder where T: Hashable {
    public func withSet<R>(_ body: (Set<T>) -> R) -> R {
        func apply<U, V>(_ u: U, _ h: (U) -> V) -> V { h(u) }
        return apply(Set(items), body)
    }
}

public struct Outer<A> {
    public init() {}
    public func combine<B: Hashable>(_ a: A, _ b: B, _ body: @escaping (Set<B>) -> A) -> A {
        func apply<U, R>(_ u: U, _ h: (U) -> R) -> R { h(u) }
        return apply(Set([b]), body)
    }
}
