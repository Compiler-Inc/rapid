public struct Handle<T: ~Copyable>: ~Copyable {
    public var value: T
    public init(_ value: consuming T) { self.value = value }
}

extension Handle where T: ~Copyable {
    public func read<R>(_ body: (borrowing T) -> R) -> R where T: Copyable {
        body(value)
    }
    public subscript<R>(_ key: KeyPath<T, R>) -> R where T: Copyable {
        value[keyPath: key]
    }
}

public struct Pair {
    public var count: Int
    public init(_ count: Int) { self.count = count }
}
