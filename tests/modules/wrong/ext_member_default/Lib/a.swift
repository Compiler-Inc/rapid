func d() -> Int { 1 }
public struct S { public init() {}; @inlinable public func f(a: Int = d()) {} }
