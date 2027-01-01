struct A63<T> { let t: T; let c: Int8; let u: T }; enum P63<T> { case a(T, T), b(Int8), c(T?) , d}
func valuesTwoGenericLet() -> [Any] { [A63(t: UInt16(1), c: 2, u: 3), P63.a(1, 2), P63<String>.b(3), P63<Int8>.c(nil), P63<Int>.d] }
func typesTwoGenericLet() -> [Any.Type] { [A63<Bool>.self, A63<(Int, Bool)>.self, P63<Int8>.self, P63<Bool>.self, P63<()>.self] }
