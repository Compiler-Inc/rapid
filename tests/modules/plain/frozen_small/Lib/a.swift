@frozen public struct P { public var x: Int; public init(x: Int) { self.x = x }; @inlinable public func up() -> Int { x + inner() } }
@usableFromInline func inner() -> Int { 2 }
