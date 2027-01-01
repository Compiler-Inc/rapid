class O<T> {
  class I<U> { func f(_ t: T, _ u: U) {}; func g() {}; var v: (T, U)? { nil }; func k<X>(_ x: X, _ t: T) {} }
  class J<U>: I<U> { override func f(_ t: T, _ u: U) {}; override func k<Y>(_ x: Y, _ t: T) {} }
  struct S { class K { func q(_ t: T) {}; init(t: T) {} } }
}
class P1: O<Int>.I<String> { override func f(_ t: Int, _ u: String) {}; override var v: (Int, String)? { nil } }
class P2<Z>: O<[Z]>.J<Z> { override func f(_ t: [Z], _ u: Z) {}; override func g() {}; override func k<Y>(_ x: Y, _ t: [Z]) {} }
class P3: P2<Int> { override func f(_ t: [Int], _ u: Int) {} }
class P4<Z>: O<Z>.S.K { override func q(_ t: Z) {} }
protocol Pr { associatedtype E; func m() -> E }
class Q1<T: Pr> { func a(_ e: T.E) {}; func b(_ e: [T.E]) -> T.E? { nil } }
struct Im: Pr { func m() -> Int { 1 } }
class Q2: Q1<Im> { override func a(_ e: Int) {}; override func b(_ e: [Int]) -> Int? { nil } }
class Q3<V: Pr>: Q1<V> where V.E == String { override func a(_ e: String) {}; override func b(_ e: [String]) -> String? { nil } }
class R3 { func deep() {} }
enum En { class InE { func i() {} } }
