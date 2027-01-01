public class A {
  public func m1() {}
  var st = 1
  let k = 2
  init(a: Int) {}
  convenience init() { self.init(a: 1) }
  required init(r: Int) {}

  init?(f: Int) {}
  var comp: Int { 1 }
  var gs: Int { get { 1 } set {} }
  var obs: Int = 1 { didSet {} }
  static func sf() {}
  class func cf() {}
  static var ss = 1
  class var cv: Int { 1 }
  class var cv2: Int { get {1} set {} }
  subscript(i: Int) -> Int { get { 1 } set {} }
  class subscript(i: Int) -> Int { 1 }
  private func priv() {}
  private var pv = 1
  fileprivate func fpriv() {}
  final func fin() {}
  final var finv = 1
  weak var wk: A?
  unowned var un: A! = nil
  func gen<T>(_ t: T) {}
  func asy() async {}
  var rd: Int { _read { yield st } }
  var rm: Int { _read { yield st } _modify { yield &st } }
  var gm: Int { get { 1 } _modify { yield &st } }
  var thr: Int { get throws { 1 } }
  public private(set) var ps = 1
  @available(*, unavailable) func una() {}
  dynamic func dy() {}
  @inline(__always) func ia() {}
  class N { func n() {} }
  var a = 1, b = 2
  static func == (l: A, r: A) -> Bool { true }
  @usableFromInline internal func ufi() {}
  @discardableResult func opt() -> Int? { 1 }
  func dflt(x: Int = 1) {}
  func callAsFunction() {}
  deinit {}
}
class E0 {}
class E1 { var x = 1 }
class E2 { var x: Int; init(x: Int) { self.x = x } }
class E3: E2 {}
class E4: E2 { var y = 1; func z() {} }
class E5: E2 { override init(x: Int) { super.init(x: x) } ; init(y: Int) { super.init(x: y) } }
class E6: E5 { convenience init(z: Int) { self.init(y: z) } }
class E7: E5 { init(w: Int) { super.init(x: 1) } }
class E8: E5 { convenience override init(x: Int) { self.init(w: 1) }; init(w: Int) { super.init(x: 1) } }
final class FF { init() {}; func f() {}; var v = 1 }
final class FG: A { override func m1() {}; func nw() {} ; required init(r: Int) { super.init(r: r) } }
struct St { class I { func q() {} } }
private class PC { func f() {}; var x = 1 }
class SubP: E0 { private override init() {} }
public class B { func f() -> B { self }; func o() -> Int? { 1 }; func a(_ x: Int) {}; var v: Int { 1 }; var w: Int = 1; func g<T>(_ t: T) {}; fileprivate func h() {}; internal func pub() {}; class func c() {}; subscript(i: Int) -> B { self }; required init(r: Int) {}; init() {}; var ro: B? { nil }; private func pr() {}; func iuo(_ x: Int) {}; func th() throws {}; func met() -> B.Type { B.self }; func tup() -> (B, Int) { (self, 1) }; func fn() -> (Int) -> Int { { $0 } }; func cl(_ x: C1) {}; func cop(_ x: B?) {}; func ex(_ x: Int) -> Any { 1 }; func sf() -> Self { self } }
class C1: B {
  func new0() {}
  override func f() -> C1 { self }
  override func o() -> Int { 1 }
  override func a(_ x: Int?) {}
  override var v: Int { get { 1 } set {} }
  override var w: Int { get { 1 } set {} }
  override func g<U>(_ t: U) {}
  override func h() {}
  public override func pub() {}
  override class func c() {}
  override subscript(i: Int) -> C1 { self }
  required init(r: Int) { super.init(r: r) }
  override init() { super.init() }
  override var ro: C1? { nil }
  func new1() {}
  func pr() {}
  override func iuo(_ x: Int!) {}
  override func th() {}

  override func tup() -> (B, Int) { (self, 1) }
  override func fn() -> (Int) -> Int { { $0 } }
  override func cl(_ x: B) {}
  override func sf() -> Self { self }
}
class C2: C1 {
  override func f() -> C2 { self }
  override func o() -> Int { 1 }
  override func a(_ x: Int?) {}
  override var v: Int { didSet {} }
  override var w: Int { didSet {} }
  override func pub() {}
  override func h() {}
  required init(r: Int) { super.init(r: r) }
  override func pr() {}
  override func cl(_ x: B) {}
  final override func new1() {}
}
class C3: C2 { override func a(_ x: Int?) {}; override func new0() {} ; override func f() -> C3 { self } }
class G<T> { func f(_ t: T) -> T { t }; var v: T; init(_ t: T) { v = t }; func h<U: Equatable>(_ u: U) {}; func opt(_ t: T) -> T? { t }; func k() where T: Equatable {} }
class GI: G<Int> { override func f(_ t: Int) -> Int { t }; override var v: Int { get { 1 } set {} }; override init(_ t: Int) { super.init(t) }; override func h<U>(_ u: U) {}; override func opt(_ t: Int) -> Int { t }  }
class GJ: GI { override func f(_ t: Int) -> Int { t }; override func opt(_ t: Int) -> Int { t } }
class Cn { convenience init(a: Int) { self.init() }; init() {} }
class Cn2: Cn { override init() { super.init() } }
class Cn3: Cn { convenience init(a: Int) { self.init(b: a) }; init(b: Int) { super.init() } }

class Df { func a(_ x: Int = 1, y: String = "") {} }
class Ov { func f(_ a: Int) {}; func f(_ a: String) {}; func f(x: Int) {}; var f: Int { 1 } }
class Ow: Ov { override func f(_ a: String) {}; override func f(x: Int) {} }
class Fa { func f() {}; func g() -> Int? { 1 }; var v: Int { 1 }; class func h() {} }
class Fb: Fa { final override func f() {}; final override func g() -> Int { 1 }; final override var v: Int { get { 1 } set {} }; override static func h() {} }
class Fc: Fb { func n() {} }
