class A: A { func f() {}; init() {} }
class B: C { override func f() {} }
class C: B { func f() {}; override init(x: Int) {} }
class D: Missing { override func f() {}; init() {} }
class E: Int { func f() {} }
class F { func f() {}; func f() {}; var f: Int = 1; init() {}; init() {} }
class G: F { override func f() {}; override var f: Int { 2 }; override init() {} }
protocol P: P { func a() }
protocol Q: R { func a(); func a() }
protocol R: Q { associatedtype T: Q where T == T.T }
protocol U: Missing, Int { func a(_ x: Missing) -> Nope }
struct S: P, P, Q, Missing { func a() {}; func a() {} }
struct T: U { }
extension Nope: P { func a() {} }
extension S: Q {}
enum H: H { case a, a; indirect case b(H) }
struct I { var i: I; let (a, b) = (1, 2); var x, x: Int }
class J<T: J<T>>: J<T> { func g(_ x: T) {} }
protocol P { associatedtype A; func f(_ a: A) }
extension P { func f(_ a: A) {} }
struct S: P { typealias A = A }
struct T2: P { typealias A = B; typealias B = A }
struct U: P { typealias A = U.A }
struct V: P {}
struct W<X: P>: P { typealias A = W<W<X>>.A }
struct Y: P { func f(_ a: Int) {}; func f(_ a: String) {} }
func outer() { class L { func f() {} }; class M: L { override func f() {}; struct N: P { func f(_ a: Int) {} } } }
class Below: B { override func zz() {}; init(q: Int) {} }
protocol Pz { func m() }
class Circ: Circ2, Pz {}
class Circ2: Circ { func m() {} }
class Below2: Circ, Pz { override func m() {} }
class Uses { func g(_ x: Circ) -> Circ2 { x }; func m() {} }
class Uses2: Uses, Pz { override func g(_ x: Circ2) -> Circ { x } }
