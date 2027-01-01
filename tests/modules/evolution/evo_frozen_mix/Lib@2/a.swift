public struct Inner { var s = "pad"; var k = 1.0; public var v: Int; public init(v: Int) { self.v = v } }
@frozen public struct Outer { public var i: Inner; public var n: Int; public init(i: Inner, n: Int) { self.i = i; self.n = n }
  @inlinable public func total() -> Int { i.v + n } }
@frozen public enum Pick { case one(Inner), two(Int), none }
@inlinable public func pick(_ b: Bool) -> Pick { b ? .one(Inner(v: 3)) : .two(1) }
