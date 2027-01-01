public struct Bag<T: Hashable>: Hashable { public var v: T, n: Int; public init(_ v: T, _ n: Int) { self.v = v; self.n = n } }
public typealias IntBag = Bag<Int>
extension IntBag { public func hash(into h: inout Hasher) { h.combine(0) } }
