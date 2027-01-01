/// Self(...) makes one of the class of the object, and is of the type Self.
class A { var n = 0; required init() {}; init?(failing b: Bool) { if b { return nil } }; required init(n: Int) { self.n = n }
  convenience init(twice k: Int) { self.init(n: k * 2) }
  deinit { print("end \(type(of: self)) \(n)") } }
class B: A { var extra = "b" }
final class F { init() {}; func dup() -> Self { Self() }; static func make() -> F { Self() } }
protocol Makes: AnyObject { init() }
class M: Makes { required init() {} }
class N: M {}
class G<T> { var t: T?; required init(_ t: T?) { self.t = t } }
class H: G<Int> {}
extension A { func dup() -> Self { let n = Self(); return n } }
extension A { static func make() -> Self { Self() } }
extension A { static func many() -> [A] { [Self(), Self(n: 4)] } }
extension A { func copy() -> Self { let c = Self(n: n); c.n += 1; return c } }
extension A { func maybe(_ b: Bool) -> Self? { b ? Self(n: 9) : nil } }
extension A { func other() -> A { let x = Self(); x.n = 5; return x } }
extension A { func inBox() -> Any { Self() } }
extension A { func chained() -> Int { Self(n: 8).copy().n } }
extension Makes { func fresh() -> Self { Self() } }
extension G { func with(_ t: T) -> Self { Self(t) } }
extension G { func none() -> Self { return Self(nil) } }
extension A { func looped() -> [Int] { (0..<2).map { Self(n: $0).n } } }
extension A { var twin: Self { Self(n: n) } }
extension A { func link() -> Self { if n > 100 { return self }; return type(of: self).init(n: n + 1) } }
extension A { static func opt() -> Self? { let s: Self? = Self(); return s } }
extension A { static func pair() -> (A, Int) { (Self(), 3) } }
