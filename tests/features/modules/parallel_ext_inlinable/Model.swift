public struct Box<T> {
    @usableFromInline var storage: [T]
    public init(_ items: [T]) { self.storage = items }
    @inlinable public var count: Int { storage.count }
    @inlinable public func element(at index: Int) -> T { storage[index] }
}

@usableFromInline
internal func scaleValue(_ x: Int, factor: Int) -> Int {
    x * factor + 1
}

public protocol Summarizable {
    func summary() -> String
}
