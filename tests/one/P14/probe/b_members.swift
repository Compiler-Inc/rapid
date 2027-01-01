protocol P { }
class C0 {}
struct S {
  var n: Int
  var s: String
  var p: P
  let c: C0
  var comp: Int { get { 1 } nonmutating set {} }
  var comp2: String { get { "" } set {} }
  var comp3: String { mutating get { "" } set {} }
  var obs: String = "" { willSet {} didSet {} }
  var rm: String { _read { yield s } _modify { yield &s } }
  var rm2: P { _read { yield p } _modify { yield &p } }
  var thr: String { get throws { "" } }
  var asy: String { get async throws { "" } }
  lazy var lz: String = "a"
  static var st: Int = 1
  static let sl: String = "x"
  static var sc: String { get { "" } set {} }
  func m1() {}
  func m2(_ x: String) -> String { x }
  mutating func m3(_ x: Int) {}
  consuming func m4() {}
  __consuming func m5() {}
  borrowing func m6() {}
  static func m7(_ x: Int) {}
  func m8<T>(_ x: T) -> T { x }
  func m9() async throws -> Int { 1 }
  init(a: Int) { fatalError() }
  init?(b: String) { return nil }
  init(c: P) throws { fatalError() }
  init(d: String) async { fatalError() }
  init(e: Int, f: borrowing String) { fatalError() }
  init<T>(g: T) { fatalError() }
  subscript(i: Int) -> String { get { "" } set {} }
  subscript(s i: String, t j: P) -> P { get { p } set {} }
  subscript(q i: String) -> String { _read { yield s } _modify { yield &s } }
  static subscript(z i: String) -> String { "" }
}
struct T1 { var a: Int; var b: Int
  func m1() {}
  mutating func m2() {}
  consuming func m3() {}
  var v: Int { a }
  init(x: Int) { a = x; b = x }
}
struct E0 { func m() {}; init() {} }
struct M1 { var a: Int; var s: String; var p: P; var o: Int?; let k: Int = 3; var d: String = "z"; var f: () -> Void }
struct M2 { }
struct M3 { var x: Int = 4 }
struct G<T> {
  var t: T
  var n: Int
  var comp: T { get { t } set { t = newValue } }
  func m1() {}
  func m2(_ x: T) -> T { x }
  mutating func m3(_ x: T) {}
  consuming func m4() -> T { t }
  static func m5(_ x: T) {}
  func m6<U: P>(_ x: U, _ y: T) -> (U, T) { (x, y) }
  init(z: T) { t = z; n = 1 }
  subscript(i: Int) -> T { get { t } set { t = newValue } }
  var rm: T { _read { yield t } _modify { yield &t } }
}
struct Ph<T> { var n: Int; func m1() {}; mutating func m2() {}; static func m3() {}; init(q: Int) { n = q } }
extension G where T == Int { func w1() {}; init(w: Int) { t = w; n = w } }
extension G where T: P { func w2(_ x: T) {} }
class C {
  var n: Int = 1
  var s: String = ""
  let l: String = ""
  weak var w: C0?
  unowned var u: C0
  final var fin: Int = 1
  var opt: P?
  var comp: String { get { "" } set {} }
  func m1() {}
  func m2(_ x: String) -> String { x }
  final func m3() {}
  class func m4() {}
  static func m5(_ x: P) {}
  func m6<T>(_ x: T) {}
  consuming func m7() {}
  func m8() -> Self { self }
  func m9() async throws {}
  init(a: Int, s: String) { u = C0() }
  init?(b: P) { u = C0(); return nil }
  init(c: Int) throws { u = C0() }
  convenience init(d: Int) { self.init(a: d, s: "") }
  required init(e: Int) async { u = C0() }
  subscript(i: String) -> String { get { "" } set {} }
  deinit {}
}
class D: C {
  override func m1() {}
  override var s: String { get { "" } set {} }
  override var n: Int { didSet {} }
  override init(a: Int, s: String) { super.init(a: a, s: s) }
  required init(e: Int) async { fatalError() }
}
class GC<T> {
  var t: T
  init(t: T) { self.t = t }
  func m1(_ x: T) -> T { x }
  func m2(_ f: (T) -> T) {}
  func m3(_ f: @escaping (T) -> Int) -> (T) -> T { fatalError() }
}
class GD: GC<Int> {
  override func m1(_ x: Int) -> Int { x }
  override func m2(_ f: (Int) -> Int) {}
  override func m3(_ f: @escaping (Int) -> Int) -> (Int) -> Int { fatalError() }
  var q: Int = 0
}
actor A {
  var n: Int = 1
  let k: String = ""
  func m1(_ x: Int) {}
  func m2() async -> Int { n }
  nonisolated func m3() {}
  init() {}
  init(a: Int) async {}
}
actor A2 { isolated deinit {} }
@MainActor class MA { var n: Int = 0; isolated deinit {}; func f() {} }
enum E {
  case a
  case b(Int)
  case c(String, Int)
  case d(P)
  case e(x: C0)
  case g(() -> Int)
  indirect case r(E)
  func m() {}
  mutating func mm() {}
  var v: Int { 1 }
  init(q: Int) { self = .a }
}
enum GE<T> { case a(T), b, c(T, Int), d((T) -> T); func m() {} }
enum RV: Int { case one = 1, two }
enum RS: String, CaseIterable { case one, two }
struct NCS: ~Copyable {
  var n: Int
  var s: String
  init(a: Int) { n = a; s = "" }
  borrowing func b() {}
  consuming func c() {}
  mutating func m() {}
  func d() {}
  deinit {}
}
extension P {
  func e1() {}
  mutating func e2() {}
  consuming func e3() {}
  static func e4() {}
  var e5: Int { get { 1 } set {} }
  var e6: Self { get { self } set {} }
  init(z: Int) { fatalError() }
}
extension Int { func x1() {}; mutating func x2() {}; static func x3() {}; init(xq: String) { self = 1 } }
extension Array { func x1() {}; mutating func x2(_ e: Element) {} }
extension Array where Element: P { func x4(_ e: Element) {} }
extension C { func x5() {}; convenience init(x: P) { self.init(d: 1) } }
let gl: String = "a"
var gv: Int = r()
var gt = (r(), "s")
var (g1, g2) = (r(), "t")
func r() -> Int { 1 }
var gc: String { get { "" } set {} }
@MainActor var gm: C0 = C0()
struct Def { var a: String = "x" + "y"; var b: [Int] = []; var c: P? = nil; var d: () -> Int = { 1 } }
func da(_ x: Int = 1, _ s: String = "a", _ p: P? = nil, _ f: () -> Int = { 2 }, _ l: Int = #line) {}
func daT<T>(_ a: Int = 1, _ x: T) {}
struct DAG<T> { func m(_ x: Int = 1, _ t: T? = nil) {}; init(_ x: Int = 5) {} }
