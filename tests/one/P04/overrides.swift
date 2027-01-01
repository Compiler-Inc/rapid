public protocol P {}
protocol CP: AnyObject {}
class K: CP, P {}
class L: K {}
class Base {
  func a01() -> K? { nil }
  func a02() -> K? { nil }
  func a03() -> K? { nil }
  func a04() -> AnyObject? { nil }
  func a05() -> (any CP)? { nil }
  func a06() -> (any P)? { nil }
  func a07() -> K.Type? { nil }
  func a08() -> String? { nil }
  func a09() -> () -> K { { K() } }
  func a10() -> (() -> K)? { nil }
  func a11() -> (K, Int) { (K(), 1) }
  func a12() -> K { K() }
  func a13() -> (Int) throws -> Int { { $0 } }
  func a14() -> UnsafePointer<Int>? { nil }
  func a15() -> K?? { nil }
  func a16() -> [Int]? { nil }
  func a17() -> (() -> K?) { { nil } }
  func a18() -> Void? { nil }
  func b01(_ x: L) {}
  func b02(_ x: L) {}
  func b03(_ x: K) {}
  func b04(_ x: String) {}
  func b05(_ x: @escaping (L) -> Void) {}
  func b06(_ x: (K, Int)) {}
  func b07(_ x: @escaping () -> Void) {}
  func b08(_ x: inout Int) {}
  func b09(_ x: Int...) {}
  func b10(_ x: K?) {}
  func b11(_ x: any CP) {}
  func b12(_ x: K.Type) {}
  func b13(_ x: @escaping @Sendable () -> Void) {}
  func b14(_ x: @escaping () -> Void) {}
  func c01() throws {}
  func c03() async throws {}
  func c04() async {}
  nonisolated func c06() {}
  func c07() throws -> K? { nil }
  var d01: K? { nil }
  var d02: K? { nil }
  var d03: Int? { nil }
  var d04: K { K() }
  var d05: Int { get async { 1 } }
  var d06: Int { get throws { 1 } }
  let d07 = 1
  var d08: Int { 1 }
  var d09: Int = 1
  var d10: K? = nil
  subscript(a a: L) -> K? { nil }
  subscript(b b: Int) -> Int? { nil }
  func e01<T: P>(_ x: T) -> T? { nil }
  func e02<T: K>(_ x: T) -> T? { nil }
  func e03<T: P>(_ x: T) {}
  func e04<T>(_ x: T) where T: P {}
  func e05(_ x: some P) {}
  func e06() -> Self? { nil }
  func e07() -> Base? { nil }
  func e08() -> Self { self }
  init?(f: Int) {}
  init?(g: Int) {}
  init(h: Int) throws {}
  init(i: L) {}
  init(j: Int) {}
  required init?(k: Int) {}
}
class Der: Base {
  override func a01() -> K { K() }
  override func a02() -> L? { nil }
  override func a03() -> L { L() }
  override func a05() -> any CP { K() }
  override func a06() -> any P { K() }
  override func a07() -> K.Type { K.self }
  override func a08() -> String { "" }
  override func a09() -> () -> L { { L() } }
  override func a10() -> () -> K { { K() } }
  override func a11() -> (L, Int) { (L(), 1) }
  override func a12() -> L { L() }
  override func a13() -> (Int) -> Int { { $0 } }
  override func a14() -> UnsafePointer<Int> { fatalError() }
  override func a16() -> [Int] { [] }
  override func a17() -> (() -> K) { { K() } }
  override func a18() -> Void { }
  override func b01(_ x: K) {}
  override func b02(_ x: K?) {}
  override func b03(_ x: K?) {}
  override func b04(_ x: String?) {}
  override func b06(_ x: (K?, Int)) {}
  override func b07(_ x: (() -> Void)?) {}
  override func b08(_ x: inout Int) {}
  override func b09(_ x: Int...) {}
  override func b10(_ x: K!) {}
  override func b11(_ x: (any CP)?) {}
  override func b12(_ x: K.Type?) {}
  override func b13(_ x: @escaping () -> Void) {}
  override func b14(_ x: @escaping () throws -> Void) {}
  override func c01() {}
  override func c03() async {}
  override func c04() async {}
  nonisolated override func c06() {}
  override func c07() -> K { K() }
  override var d01: K { K() }
  override var d02: L? { nil }
  override var d03: Int { 1 }
  override var d04: L { L() }
  override var d05: Int { get async { 1 } }
  override var d06: Int { 1 }
  override var d08: Int { get { 1 } set {} }
  override var d09: Int { didSet {} }
  override var d10: K? { willSet {} }
  override subscript(a a: K) -> L { L() }
  override subscript(b b: Int) -> Int { 1 }
  override func e01<U: P>(_ x: U) -> U { x }
  override func e02<U: K>(_ x: U) -> U { x }
  override func e03<T>(_ x: T) {}
  override func e04<U: P>(_ x: U) {}
  override func e05(_ x: some P) {}
  override func e06() -> Self { self }
  override func e07() -> Self { self }
  override func e08() -> Self { self }
  override init(f: Int) { super.init(j: 1) }
  override init?(g: Int) { nil }
  override init(h: Int) { super.init(j: 1) }
  override init(i: K) { super.init(j: 1) }
  override init(j: Int) { super.init(j: 1) }
  required init(k: Int) { super.init(j: 1) }
}
public class V { public init() {}; @usableFromInline func u() {}; package func k() {}; func i() {}; public internal(set) var s = 1; public private(set) var ps = 1; fileprivate func fp() {}; package func k2() {}; public class func pc() {} }
public class VV: V { public override func u() {}; public override func k() {}; @usableFromInline override func i() {}; public override var s: Int { get { 1 } set {} }; public override var ps: Int { get {1} set {} }; override func fp() {}; package override func k2() {} ; public final override class func pc() {} }
class VP: V { package override func i() {}; private class Z: V { public override func fp() {} } }
