class C { func m(_ x: Int) -> Int { x }; static func s(_ x: Int) -> Int { x }; init(_ i: Int) {} }
class D: C { override func m(_ x: Int) -> Int { let f = super.m; return f(x) } }
struct S { func m(_ x: Int) -> Int { x }; init(_ i: Int) {} }
enum E { case a(Int), b }
protocol P { func m(_ x: Int) -> Int }
func f1(_ c: C) -> (Int) -> Int { c.m }
func f2() -> (C) -> (Int) -> Int { C.m }
func f3(_ s: S) -> (Int) -> Int { s.m }
func f4() -> (Int) -> Int { C.s }
func f5() -> (Int) -> C { C.init }
func f6() -> (Int) -> E { E.a }
func f7(_ p: any P) -> (Int) -> Int { p.m }
func f8<T: P>(_ p: T) -> (Int) -> Int { p.m }
func f9() -> [S] { [1, 2].map(S.init) }
