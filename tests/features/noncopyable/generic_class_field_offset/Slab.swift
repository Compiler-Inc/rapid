public final class Slab<T: ~Copyable> {
    public var count: Int
    public init(_ count: Int) {
        self.count = count
    }
}

public func bump<T: ~Copyable>(_ slab: Slab<T>, by delta: Int) -> Int {
    slab.count += delta
    return slab.count
}
