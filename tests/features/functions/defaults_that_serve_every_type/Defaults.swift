// A default says what T is only where it cannot serve for every T that the bounds allow, in brackets or behind `where`.
func wh<T>(_ a: T = 5) -> T where T: BinaryInteger { a + 1 }
func two<T, U>(_ a: T = 5, _ u: U = 2.5) -> String where T: Numeric, U: FloatingPoint & ExpressibleByFloatLiteral { "\(a * 2) \(u.squareRoot())" }
struct Vec<T> where T: Numeric { var x: T; init(x: T = 3) { self.x = x }; func plus(_ d: T = 4) -> T { x + d }; static func one(_ t: T = 1) -> Vec { Vec(x: t) }; func mix<U>(_ u: U = 6, _ t: T = 7) -> String where U: BinaryInteger { "\(u.description) \(t * x)" } }
enum Opt<T> where T: ExpressibleByIntegerLiteral { case v(T = 8), many([T] = [1, 2]) }
class Cls<T> where T: ExpressibleByFloatLiteral { let t: T; init(_ t: T = 1.25) { self.t = t } }
func pieces<T: ExpressibleByStringInterpolation>(_ a: T = "a\(1 + 1)") -> T where T.StringInterpolation == DefaultStringInterpolation { a }
protocol Txt: ExpressibleByStringInterpolation where StringInterpolation == DefaultStringInterpolation {}
extension String: Txt {}
extension Substring: Txt {}
func refined<T: Txt>(_ a: T = "p\(3)") -> T { a }
func half<T: Numeric>(_ a: T = 2.5 + 1) -> T { a * 2 }
func sum<T: ExpressibleByIntegerLiteral>(_ a: T = 1 + 2) -> T { a }
func joined<T: ExpressibleByStringInterpolation>(_ a: T = "a\(1 + 1)") -> T { a }
func none<T: ExpressibleByNilLiteral>(_ a: T = nil) -> T { a }
func larger<T: Numeric & Comparable>(_ a: T = 2 > 1 ? 5 : 6, _ b: (T, String) = (7, "x")) -> T { max(a, b.0) }
func made<T: ExpressibleByIntegerLiteral>(_ a: T = 1) -> T { a }
