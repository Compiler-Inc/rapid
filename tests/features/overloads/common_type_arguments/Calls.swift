protocol P {}
struct S: P {}
class Base {}
class Sub: Base {}
class Other: Base {}
extension Int: P {}
extension Double: P {}
func one<T>(_ x: T) -> T { print(T.self); return x }
func two<T>(_ x: T, _ y: T) -> T { print(T.self); return y }
func cmp<T: Comparable>(_ x: T, _ y: T) -> T { print(T.self); return y }
func three<T>(_ x: T, _ y: T, _ z: T) -> T { print(T.self); return y }
func arr<T>(_ x: [T]) -> T { print(T.self); return x[0] }
func opt<T>(_ x: T?) -> T { print(T.self); return x! }
func vari<T>(_ x: T...) -> T { print(T.self); return x[0] }
func mk<T>(_ f: () -> T) -> T { print(T.self); return f() }
func mix<T>(_ x: T, _ f: () -> T) -> T { print(T.self); return f() }
func fold<T>(_ x: T, _ f: (T) -> T) -> T { print(T.self); return f(x) }
func auto<T>(_ x: @autoclosure () -> T) -> T { print(T.self); return x() }
func thr<T>(_ f: () throws -> T) rethrows -> T { print(T.self); return try f() }
func show(_ x: Any) {}
func gen<U>(_ x: U) { print("U", U.self) }
struct Box<T> { var x: T; init(_ x: T, _ y: T) { self.x = y; print(T.self) } }
extension S { func tw<T>(_ x: T, _ y: T) -> T { print(T.self); return y } }
struct M: ExpressibleByIntegerLiteral { var i = 0; init(integerLiteral v: Int) { i = v } }
func pp<T: P>(_ x: T, _ y: T) -> T { print(T.self); return y }
func h2<T>(_ x: T, _ y: [T]) -> T { print(T.self); return y[0] }
func twoc<T>(_ f: () -> T, _ g: () -> T) -> T { print(T.self); return g() }
func pmk<T: P>(_ f: () -> T) -> T { print(T.self); return f() }
func omk<T>(_ f: () -> T) -> T? { print(T.self); return f() }
func amk<T>(_ f: () -> T) -> [T] { print(T.self); return [f()] }
func x() -> Int { 7 }
func pair<T, U>(_ x: T, _ y: T, _ u: U) -> T { print(T.self, U.self); return y }
func into<T>(_ x: T, _ b: Box<T>) -> T { print(T.self); return b.x }
func add<T>(_ x: T, _ to: [T]) -> [T] { print(T.self); return to + [x] }
func cls<T: Base>(_ x: T, _ y: T) -> T { print(T.self); return y }
func same<T>(_ x: T, _ y: T) -> Int { print(T.self); return 3 }
class G<T> {}
class GSub: G<Int> {}
class GOther: G<Int> {}
enum E { case a, b(Int) }
func log(_ x: String) {}
