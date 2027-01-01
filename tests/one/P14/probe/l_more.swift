// What a second look at the signatures tried in order to break them: packs, nested generics, odd nesting, ownership.
class Cls {}
class Sub: Cls {}
protocol P { associatedtype A; func p(_ x: A) -> A; consuming func eat(); mutating func mut(_ x: inout A); static func make(_ x: A) -> Self }
protocol Q: AnyObject { associatedtype A; var a: A { get set }; func q(_ x: consuming A) -> A? }
struct Gen<T> { var v: T }
struct Two<T, U> { var a: T; var b: U
  struct In<V> { var x: (T, U, V)
    func all(_ t: T, _ u: consuming U, _ v: inout V) -> (T, (U, V)) { fatalError() }
    subscript<W>(_ w: W, _ v: V) -> [W: V]? where W: Hashable { get { nil } set {} }
    init(_ x: (T, U, V)) { self.x = x } }
  func swapped() -> Two<U, T> { Two<U, T>(a: b, b: a) }
  static func of<X>(_ x: Two<X, X>) -> X { x.a } }
struct NC: ~Copyable { var i: Int; deinit {} }
struct NG<T: ~Copyable>: ~Copyable { var v: T
  borrowing func look(_ f: (borrowing T) -> Int) -> Int { f(v) }
  consuming func give() -> T { v } }
extension NG: Copyable where T: Copyable {}
enum Tree<T> { case leaf(T); indirect case node(Tree<T>, Tree<T>); case none; case named(a: T, b: Int); case f((T) -> Void) }
enum Deep { case a((Int, (String, (Cls, Double))), x: Int?); case b(() -> Void); case c(Never) }

func l1(_ a: (((Int), (String, ())), ((), Cls))) -> ((), ((Int, ()), (Cls, (String)))) { fatalError() }
func l2(_ a: ((Int, String), Cls)?, _ b: [(Int, String)], _ c: [String: (Int, () -> Void)]) {}
func l3(_ a: inout (Int, String), _ b: consuming (Int, String), _ c: borrowing (Int, String), _ d: __shared Cls, _ e: __owned Cls) {}
func l4(_ a: borrowing NC, _ b: consuming NC, _ c: inout NC) -> NC { NC(i: 1) }
func l5(_ a: borrowing NG<Int>, _ b: consuming NG<String>, _ c: borrowing NG<NC>, _ d: consuming NG<NC>) {}
func l6<T: ~Copyable>(_ a: borrowing T, _ b: consuming NG<T>) {}
func l7<T: P>(_ a: T, _ b: T.A, _ c: (T.A) -> T.A, _ d: Gen<T.A>) -> T.A? { nil }
func l8<T: P>(_ a: T, _ b: T.A) -> (T.A, Int) where T.A: Cls { (b, 1) }
func l9<T: P>(_ a: T, _ b: T.A) -> T.A where T.A == String { b }
func l10<T: P, U: Q>(_ a: T, _ b: U) -> U.A where U.A == Gen<T.A>, T: Cls { b.a }
func l11(_ a: some P, _ b: some Q, _ c: any Q, _ d: any P & Cls, _ e: any (Q & Sendable)) {}
func l12<each T>(_ a: repeat each T) -> (repeat each T) { (repeat each a) }
func l13<each T>(_ a: repeat (each T) -> Int, b: inout Int) {}
func l14<each T, U>(_ a: Int, _ b: repeat Gen<each T>, c: U) -> (U, repeat Gen<each T>) { (c, repeat each b) }
func l15<each T, each U>(_ a: repeat each T, b: repeat each U) -> (repeat (each T)?, repeat [each U]) { fatalError() }
func l16<each T: P>(_ a: (repeat each T), _ b: repeat (each T).A) {}
func l17(_ a: @escaping (@escaping (@escaping (Int) -> String) -> Cls) -> () -> (Int) -> Void) {}
func l18(_ a: @escaping ((inout Cls, consuming String) throws -> (Int, String)?) async -> [() -> Void]) {}
func l19<T>(_ a: T, _ f: @escaping (T) -> (T) -> (T) -> T) -> ((T) -> T)? { nil }
func l20(_ a: Int.Type, _ b: (Int, String).Type, _ c: (() -> Void).Type, _ d: (any P).Type, _ e: any P.Type, _ f: Gen<Cls>.Type?, _ g: Cls.Type.Type) {}
func l21<T>(_ a: T.Type, _ b: Gen<T>.Type, _ c: [T].Type) -> T.Type { a }
func l22<T: Cls>(_ a: T.Type, _ b: T?, _ c: Gen<T>?, _ d: (T, T)) -> T { d.0 }
func l23(_ a: Tree<Int>, _ b: Tree<Cls>?, _ c: Deep) -> Deep { c }
func l24<T>(_ a: Tree<T>, _ b: Tree<Tree<T>>) -> Tree<T>? { nil }
func l25(_ a: Int???, _ b: Cls???, _ c: (Int, Cls?)??) -> Int??? { a }
func l26(_ a: Two<Int, String>.In<Cls>, _ b: Two<Two<Int, Int>, Two<Cls, Int>>.In<Two<Int, Int>.In<Int>>) {}
func l27(a: @autoclosure () -> Int = 1, b: @autoclosure @escaping () -> String = "", c: String = "x", d: (Int, Cls) = (1, Cls()), e: () -> Void = {}) {}
func l28<T>(_ a: T, b: T? = nil, c: [T] = [], d: Int = 0) -> some Sequence<T> { [a] }
func l29(_ a: UnsafeBufferPointer<Cls>, _ b: UnsafeMutablePointer<(Int, Cls)>?, _ c: ObjectIdentifier, _ d: ContiguousArray<Int>) -> Unmanaged<Cls>? { nil }
func l30(_ a: sending Cls, _ b: isolated MainActor, _ c: sending (Cls, Int)) -> sending Cls { a }
func l31() async throws -> (Int, String) { (1, "") }
func l32<E: Error>(_ f: () throws(E) -> (Int, Cls)) throws(E) -> (Int, Cls) { try f() }
func l33() -> Never { fatalError() }
func l34(_ a: Never, _ b: Never?, _ c: Result<Never, Never>) {}
func l35(_ a: any Error, _ b: (any Error)?, _ c: Result<Int, any Error>, _ d: any Error & Sendable) -> any Error { a }
func l36(_ a: AnyObject, _ b: AnyObject?, _ c: any AnyObject & Sendable, _ d: Cls & Sendable, _ e: any Sendable) {}

struct Tup { var t: (Int, String) = (1, ""); var c: (Cls, (Int, Int)) { get { fatalError() } set {} }
  var r: (Int, Cls) { _read { let x = (1, Cls()); yield x } _modify { var x = (1, Cls()); yield &x } }
  subscript(_ i: Int, k: (Int, String)) -> (String, Cls) { _read { let x = ("", Cls()); yield x } _modify { var x = ("", Cls()); yield &x } }
  lazy var z: (Int, String) = (1, "") }
class Ref<T> { var t: (T, Int); weak var w: Cls?; unowned var u: Cls; unowned(unsafe) var x: Cls; var o: (T) -> T?
  init(_ t: T) { self.t = (t, 1); u = Cls(); x = u; o = { $0 } }
  func get<U>(_ f: (T, U) -> U, _ u: U) -> U { u }
  subscript(_ t: T) -> T { get { t } set {} }
  class func k(_ x: T) -> Self { fatalError() }
  func me() -> Self { self }
  func mine(_ x: Int) -> Self? { nil }
  deinit {} }
class RefSub: Ref<String> { override func get<U>(_ f: (String, U) -> U, _ u: U) -> U { u }
  override subscript(_ t: String) -> String { get { t } set {} } }
struct PP: P { func p(_ x: (Int, String)) -> (Int, String) { x }; consuming func eat() {}; mutating func mut(_ x: inout (Int, String)) {}
  static func make(_ x: (Int, String)) -> PP { PP() } }
struct PG<T>: P { func p(_ x: @escaping (T) -> Int) -> (T) -> Int { x }; func eat() {}; func mut(_ x: inout (T) -> Int) {}
  static func make(_ x: @escaping (T) -> Int) -> PG { PG() } }
final class QQ: Q { var a: Cls = Cls(); func q(_ x: consuming Cls) -> Cls? { x } }
class QG<T>: Q { var a: (T, T); init(_ a: (T, T)) { self.a = a }; func q(_ x: consuming (T, T)) -> (T, T)? { x } }
enum EP: P { case x; func p(_ x: Cls) -> Cls { x }; __consuming func eat() {}; func mut(_ x: inout Cls) {}; static func make(_ x: Cls) -> EP { .x } }
actor Act { var s: (Int, Cls) = (1, Cls()); func f(_ x: sending Cls) async -> Cls { x }; nonisolated func g() {}; init(a: Int) {}; init(b: Int) async {} }
extension P { func ext(_ x: A) -> (A, Self) { (x, self) }; consuming func extc() -> Self { self }; var ev: A? { nil } }
extension P where Self: Cls { func cext(_ x: A) {} }
extension Q where A == Int { func qi(_ x: A) -> A { x } }
extension Gen where T == () -> Void { func call() { v() } ; init(f: @escaping () -> Void) { v = f } }
