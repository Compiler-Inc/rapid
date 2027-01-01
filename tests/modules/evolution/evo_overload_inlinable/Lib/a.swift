@inlinable public func f() -> Int { g() }
@usableFromInline func g() -> Int { 4 }
public func h(_ a: Int = 3) -> Int { a }
