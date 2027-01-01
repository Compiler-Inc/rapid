class Cls {}
protocol Q {}
protocol P {
  associatedtype A
  func f(_ x: A) -> A
  mutating func g(_ x: Int)
  static func h(_ x: Self) -> Self
  init(a: A)
  var v: A { get set }
  var r: String { get }
  var m: String { mutating get }
  subscript(i: Int) -> A { get set }
  func t<U>(_ u: U, _ a: A) -> U
  func e() throws
  func y() async throws -> A
  consuming func con()
  borrowing func bor()
  func clo(_ f: (A) -> A) -> () -> A
  static var s: A { get }
}
struct S1: P { typealias A = Int; func f(_ x: Int) -> Int { x }; func g(_ x: Int) {}; static func h(_ x: S1) -> S1 { x }; init(a: Int) { v = a }; var v: Int; var r: String { "" }; var m: String = ""; subscript(i: Int) -> Int { get { 1 } set {} }; func t<U>(_ u: U, _ a: Int) -> U { u }; func e() {}; func y() async throws -> Int { 1 }; func con() {}; func bor() {}; func clo(_ f: (Int) -> Int) -> () -> Int { { 1 } }; static var s: Int { 1 } }
struct S2<T>: P { typealias A = T; func f(_ x: T) -> T { x }; mutating func g(_ x: Int) {}; static func h(_ x: S2<T>) -> S2<T> { x }; init(a: T) { v = a }; var v: T; var r: String { "" }; var m: String = ""; subscript(i: Int) -> T { get { v } set {} }; func t<U>(_ u: U, _ a: T) -> U { u }; func e() {}; func y() async throws -> T { v }; func con() {}; func bor() {}; func clo(_ f: (T) -> T) -> () -> T { fatalError() }; static var s: T { fatalError() } }
final class S3: P { typealias A = String; func f(_ x: String) -> String { x }; func g(_ x: Int) {}; static func h(_ x: S3) -> S3 { x }; init(a: String) { v = a }; var v: String; var r: String { "" }; var m: String = ""; subscript(i: Int) -> String { get { "" } set {} }; func t<U>(_ u: U, _ a: String) -> U { u }; func e() {}; func y() async throws -> String { "" }; func con() {}; func bor() {}; func clo(_ f: (String) -> String) -> () -> String { { "" } }; static var s: String { "" } }
protocol CP: AnyObject { func a(_ x: Int); var b: String { get set }; init(z: Int); static func s(); func me() -> Self }
final class K1: CP { func a(_ x: Int) {}; var b: String = ""; init(z: Int) {}; static func s() {}; func me() -> K1 { self } }
class K2: CP { func a(_ x: Int) {}; var b: String = ""; required init(z: Int) {}; class func s() {}; func me() -> Self { self } }
struct W: Equatable, Hashable, Codable, Comparable, CustomStringConvertible, Sequence { var a: String; static func < (l: W, r: W) -> Bool { true }; var description: String { a }; func makeIterator() -> AnyIterator<Int> { fatalError() } }
enum W2: String, CaseIterable, Error, Codable { case a, b }
protocol Def { func d1(_ x: Int); var d2: String { get } }
extension Def { func d1(_ x: Int) {}; var d2: String { "" } }
struct DD: Def {}
@MainActor protocol MP { func z(); func zz() async }
@MainActor class MC: MP { func z() {}; func zz() async {} }
actor AA: Q2 { func nn() async {} }
protocol Q2: Actor { func nn() async }
func gen<X: P>(_ x: X, _ i: Int) async throws -> X.A { var y = x; y.g(1); _ = X.h(x); _ = X(a: y.v); y.v = x[1]; y[2] = y.v; _ = y.r; _ = y.m; _ = x.t(1, y.v); try x.e(); _ = try await x.y(); x.bor(); _ = x.clo { $0 }; _ = X.s; return x.f(y.v) }
func dyn(_ x: any CP, _ y: any Def, _ z: any Q2) async { x.a(1); x.b = "s"; _ = x.b; _ = x.me(); y.d1(1); _ = y.d2; await z.nn() }
struct OpS { var a: Int; func f(_ x: String) -> Int { 1 }; static func g(_ x: Int) -> Int { x }; mutating func h() {} }
class OpC { func f(_ x: String) -> Int { 1 }; init() {}; init(a: Int) {}; class func g(_ x: Int) {} }
func curry(_ s: OpS, _ c: OpC) { let a = s.f; let b = OpS.f; let d = c.f; let e = OpC.f; let f = OpC.init(a:); let g = OpS.init(a:); let h = Optional<Int>.some; let i = OpS.g; let j = c.f(_:); _ = (a, b, d, e, f, g, h, i, j); _ = [1].map(String.init(describing:)) }
class Base1<T> { func f(_ x: T) {}; func g() -> T? { nil }; var p: T? { nil }; init() {}; init(x: T) {} }
class Der1: Base1<String> { override func f(_ x: String) {}; override func g() -> String { "" }; override var p: String? { "" }; override init(x: String) { super.init() } }
class Der2: Base1<Cls> { override func f(_ x: Cls?) {} ; override func g() -> Cls? { nil } }
let kp1 = \OpS.a
struct KP { var c: Int { 1 }; var d: String { get { "" } set {} }; subscript(i: Int, s: String) -> Cls { get { Cls() } set {} } }
let kp2 = \KP.c, kp3 = \KP.d, kp4 = \KP.[1, "a"]
func kpg<T: P>(_ t: T) -> KeyPath<T, String> { \T.r }
class KC { var z: String { get { "" } set {} } }
let kp5 = \KC.z
func kpf() { _ = [KP]().map(\.c) }
