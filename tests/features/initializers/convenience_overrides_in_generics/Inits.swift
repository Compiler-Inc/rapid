class A<T> { var n: T; init(x: T) { n = x } }
class B: A<Int> { init(a: Int) { super.init(x: a) }; override convenience init(x: Int) { self.init(a: x + 100) }; func g() -> String { "B.g" } }
class G<T>: A<T> { init(a: T) { super.init(x: a) }; public override convenience init(x: T) { self.init(a: x) }; func g() -> String { "G.g" } }
func here() -> String { "\(B(x: 1).n) \(B(a: 1).g()) \(G(x: "s").n) \(G(a: 2).g())" }
