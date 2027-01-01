public struct Wrap<Base: Sequence, E>: Sequence {
    public typealias Element = E
    public let base: Base
    public let value: E

    public init(base: Base, value: E) {
        self.base = base
        self.value = value
    }

    public struct Iterator: IteratorProtocol {
        var done = false
        let value: E
        public mutating func next() -> E? {
            if done { return nil }
            done = true
            return value
        }
    }

    public func makeIterator() -> Iterator {
        Iterator(value: value)
    }
}

public struct Holder<Base: Sequence>: Sequence {
    public let base: Base
    public let extra: Base.Element

    public struct Iterator: IteratorProtocol {
        let extra: Base.Element
        var done = false
        public mutating func next() -> Base.Element? {
            if done { return nil }
            done = true
            return extra
        }
    }

    public func makeIterator() -> Iterator {
        Iterator(extra: extra)
    }
}

public struct Outer<Base: Sequence, E> {
    public let inner: Holder<Wrap<Base, E>>
    public let lazyInner: Holder<LazyMapSequence<Base, E>>

    public init(base: Base, value: E, transform: @escaping (Base.Element) -> E) {
        self.inner = Holder(base: Wrap(base: base, value: value), extra: value)
        self.lazyInner = Holder(base: base.lazy.map(transform), extra: value)
    }
}
