protocol P {}; class A: P { required init() {}; func dyn() -> Any.Type { type(of: self) }; static func me() -> Any.Type { self } }; final class B: A {}; struct S<T>: P { var t: T }
extension P { func t() -> Any.Type { type(of: self) }; func s() -> Any.Type { Self.self } }
func g<T>(_ t: T) -> Any.Type { T.self }
func h<T>(_ t: T) -> Any.Type { type(of: t) }
func a(_ x: Any) -> Any.Type { type(of: x) }
func p(_ x: any P) -> any P.Type { type(of: x) }
func c(_ x: A) -> A.Type { type(of: x) }
func b() -> A { B() }
