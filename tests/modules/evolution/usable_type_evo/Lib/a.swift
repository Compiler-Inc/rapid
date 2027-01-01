@usableFromInline struct U { @usableFromInline var a: Int; @usableFromInline init(a: Int) { self.a = a } }
@usableFromInline func g(_ u: U) -> Int { u.a * 2 }
@inlinable public func f(_ a: Int) -> Int { g(U(a: a)) }
