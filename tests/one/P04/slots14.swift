protocol Pr { associatedtype E; func m() -> E }
protocol Pw: Pr where E == String {}
struct Js: Pr { func m() -> String { "" } }
class K {}
class Q1<T: Pr> { func a(_ e: T.E) {}; func b(_ e: [T.E]) -> T.E? { nil }; var v: T.E { fatalError() }; func g<X>(_ x: X, _ e: T.E) {} }
class B1<T> { func a(_ e: T) {}; func c(_ e: Int) {} }
class W1<V: Pr>: Q1<V> where V.E == String { override func a(_ e: String) {}; override func b(_ e: [String]) -> String? { nil }; override var v: String { "" }; override func g<Y>(_ x: Y, _ e: String) {} }
class W2<V: Pr>: Q1<V> where V.E == String { override func a(_ e: V.E) {}; override func b(_ e: [V.E]) -> V.E? { nil } }
class W4<V: Pr, U>: Q1<V> where V.E == U { override func a(_ e: U) {} }
class W5<V: Pr>: Q1<V> where V.E == String { typealias N = V.E; override func a(_ e: N) {} }
class W6<V: Pr>: W1<V> where V.E == String { override func a(_ e: String) {} }
class Y1<V: Pw>: Q1<V> { override func a(_ e: String) {} }
class Y3<V: Pr, U: Pr>: Q1<V> where V.E == U.E { override func a(_ e: U.E) {} }
class Y5<U: Pr, V: Pr>: Q1<V> where V.E == U.E { override func a(_ e: U.E) {} }
class Z1<V: Pr>: Q1<V> where V.E == String {}
class Z2: Z1<Js> { override func a(_ e: String) {} }
class Z3<V: Pr>: Z1<V> where V.E == String { override func a(_ e: String) {} }
class C1<V: Pr>: B1<V.E> where V.E == String { override func a(_ e: String) {} }
class C3<V: Pr, U>: B1<U> where V.E == U { override func a(_ e: U) {} }
class D1<T: Pr> where T.E == String { typealias N = T.E; func a(_ e: T.E) {}; func b(_ e: String) {}; func c(_ e: [N]) {}; func d() -> N { "" } }
class D2<T: Pr>: D1<T> where T.E == String { override func a(_ e: String) {}; override func b(_ e: T.E) {}; override func c(_ e: [String]) {}; override func d() -> String { "" } }
class E1<V: Pr>: Q1<V> where V.E == K { override func a(_ e: K) {} }
class G1<T> { func h<X: Pr>(_ e: X.E, _ x: X) where X.E == String {}; func i<X: Pr>(_ e: String, _ x: X) where X.E == String {} }
class G2<T>: G1<T> { override func h<X: Pr>(_ e: String, _ x: X) where X.E == String {}; override func i<X: Pr>(_ e: X.E, _ x: X) where X.E == String {} }
class H1<T: Pr> where T.E == String { func a(_ e: [T.E]) {} }
class H2: H1<Js> { override func a(_ e: [String]) {} }
class Q8<T: Pr> { init(_ e: T.E) {}; init(n: Int) {} }
class W8<V: Pr>: Q8<V> where V.E == String {}
class W9<V: Pr>: W8<V> where V.E == String {}
class D8<T: Pr> where T.E == String { init(_ e: T.E) {}; init(s: String) {} }
class D9<T: Pr>: D8<T> where T.E == String {}
class H9: D8<Js> {}
