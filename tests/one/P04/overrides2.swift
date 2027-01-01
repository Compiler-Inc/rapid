class K {}
class L: K {}
class Base {
  func a(_ f: @escaping () -> Void) {}
  func d(_ x: borrowing K) {}
  func e(_ x: K) {}
  func f() -> Int.Type? { nil }
  func g() -> any Sendable { 1 }
  func h() -> @Sendable () -> Void { {} }
  func i() -> () -> Void { {} }
  func j(_ x: (Int, Int)) {}
  func k(_ x: Int, _ y: Int) {}
  func l<T: K>(_ x: T) -> T { x }
  func m<T: Equatable, U>(_ x: T, _ y: U) {}
  func n() -> [K] { [] }
  func o(_ f: (K) -> Void) {}
  func p(_ x: sending K) {}
  func q() -> sending K { K() }
  func r() -> (a: Int, b: K) { (1, K()) }
  func w(_ x: @autoclosure () -> K) {}
  func x(_ x: Int = 1) {}
  func ab(_ x: inout K) {}
  func ac() throws -> Int { 1 }
  static func ad() {}
  class func ae() -> K? { nil }
}
protocol CPX: AnyObject {}
class Der: Base {
  override func d(_ x: consuming K) {}
  override func e(_ x: consuming K) {}
  override func f() -> Int.Type { Int.self }
  override func h() -> () -> Void { {} }
  override func i() -> @Sendable () -> Void { {} }
  override func j(_ x: (Int, Int)) {}
  override func k(_ x: Int, _ y: Int) {}
  override func l<T: K>(_ x: T) -> T { x }
  override func m<A, B>(_ x: A, _ y: B) {}
  override func o(_ f: (L) -> Void) {}
  override func p(_ x: K) {}
  override func r() -> (a: Int, b: L) { (1, L()) }
  override func w(_ x: @autoclosure () -> K) {}
  override func x(_ x: Int = 2) {}
  override func ab(_ x: inout K) {}

  override class func ae() -> L { L() }
}

