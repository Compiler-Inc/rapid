@_alwaysEmitIntoClient public func aeic(_ a: Int) -> Int { a + base() }
@usableFromInline func base() -> Int { 40 }
@_transparent public func trans(_ a: Int) -> Int { a &* 2 }
@inlinable public func withDefault(_ a: Int = base(), _ f: (Int) -> Int = { $0 + 1 }) -> Int { f(a) }
public struct G<T> { @usableFromInline var t: T; @inlinable public init(_ t: T) { self.t = t }; @inlinable public var get: T { t } }
