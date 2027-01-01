protocol P {}
protocol CP: AnyObject { func a(); var v: Int { get set } }
class Cls { init() {} }
struct Big: Error { var p: P }
struct EE: Error { var s: String }
struct Hold { var s: String }
actor Act { var n: Int = 0
  func m() { }
  func mk() -> () async -> Void { { await self.m() } } }
func e1() throws(Big) {}
func e2(_ f: () throws(Big) -> Int) {}
struct Obs { var a: String { didSet { _ = oldValue } }; var b: P { willSet {} didSet { _ = oldValue } }; var c: Int = 1 { didSet(o) {} willSet(n) {} }; init(a: String, b: P) { self.a = a; self.b = b } }
class ObsC { var a: String = "" { didSet { _ = oldValue } willSet {} } }
struct UA { unowned var o: AnyObject }
struct UP { unowned let o: CP }
struct UO { unowned var o: Cls? }
struct UM { unowned(unsafe) var o: AnyObject }
func ua(_ a: UA, _ b: UP, _ c: UO, _ d: UM) {}
func keep(_ f: @escaping () -> Void) {}
func use(_ f: () -> Void) {}
func cap1<T>(_ t: T) { keep { }; use { } }
func cap2<T: P>(_ t: T) { keep { _ = T.self }; func l() {}; func m(_ x: T) {}; l(); m(t) }
func cap3(_ a: AnyObject, _ c: CP) { keep { [unowned a] in _ = a }; keep { [unowned c] in _ = c }; keep { [weak c] in _ = c }; keep { [unowned(unsafe) c] in _ = c } }
struct NC: ~Copyable { var n: Int }
func cap4(_ a: borrowing NC) { use { _ = a.n } }
func cap5() { let n = NC(n: 1); use { _ = n.n }; var m = NC(n: 2); use { m.n = 1 } }
func cap6(_ p: P) { let q = p; var r = p; use { _ = q; r = p }; keep { _ = q; r = p } }
func cap7(_ s: consuming String) { use { s = "a" } }
func cap8<each T>(_ t: repeat each T) { use { _ = (repeat each t) } }
class GC<T> { static func s() { keep { _ = Self.self } }; func i() { keep { _ = Self.self }; use { _ = self } } }
func cap9(_ a: isolated Act) { use { _ = a.n }; Task { _ = a.n } }
func cap10() { Task { }; Task { @MainActor in }; Task.detached { } }
func cap11(_ x: inout P) { func l() { x = id(x) }; l() }
func cap12() { func f(_ n: Int) { if n > 0 { g(n - 1) } }; func g(_ n: Int) { f(n) }; var k = 1; func h() { k += 1; i() }; func i() { h() }; i() }
func cap13(_ a: Int.Type, _ m: Any.Type, _ c: Cls.Type) { keep { _ = (a, m, c) } }
func cap14() { let f = { (x: Int, s: inout String, p: P) throws -> (Int, P) in (x, p) }; _ = f }
func cap15() -> () -> Int { var n = 0; defer { n += 1 }; return { n } }
func cap16(_ f: @escaping () -> Void, _ o: (() -> Void)?) { keep { f(); o?() } }
func cap17(_ e: Error, _ c: Cls & P) { keep { _ = (e, c) } }
protocol EC { static func b(_ x: Int) -> Self; static var a: Self { get } }
enum E1: EC { case a, b(Int) }
enum E2<T>: EC { case a, b(Int), c(T) }
func id<T>(_ x: T) -> T { x }
func idc<T: AnyObject>(_ x: T) -> T { x }
func ids() {
  _ = id({ (x: Int, y: String) in })
  _ = id({ (x: (Int, String)) in })
  _ = id({ (x: Int) -> (Int, String) in (1, "") })
  _ = id({ (x: inout Int) in })
  _ = id({ (x: __owned String) in })
  _ = id({ () throws -> Int in 1 })
  _ = id({ () throws(EE) -> Int in 1 })
  _ = id({ () async -> Cls in Cls() })
  _ = id({ (f: () -> Int) in })
  _ = id({ () -> () -> Int in { 1 } })
  _ = id({ (f: (() -> Int)?) in })
  _ = id({ (f: Int.Type) -> Cls.Type in Cls.self })
  _ = id({ (f: Int.Type?) in })
  _ = id({ @MainActor () in })
  _ = id({ @Sendable () in })
  _ = id({ (_: P, _: Hold?, _: Int...) in })
  _ = id({ () -> Never in fatalError() })
  let o: (() -> Int)? = id({ 1 }); _ = o
  _ = id((1, { (x: Int) in x }))
}
struct Gen<T> { var v: T }
func g1<T>(_ f: (T) -> Void, _ t: T) {}
func g2<T>(_ f: (T?) -> T?, _ t: T) {}
func g3<T>(_ f: ((T, Int)) -> (T, Int), _ t: T) {}
func g4<T>(_ f: (T.Type) -> T.Type, _ t: T) {}
func g5<T>(_ f: (Gen<T>) -> [T], _ t: T) {}
func g6<T, U>(_ f: (T) -> (U) -> T, _ t: T, _ u: U) {}
func g7<T, U>(_ f: ((T) -> U) -> U, _ t: T, _ u: U) {}
func g8<T: Cls>(_ f: (T) -> T, _ t: T) {}
func g9<T: Sequence>(_ f: (T.Element) -> T, _ t: T) {}
func g10<each T>(_ f: (repeat each T) -> Void, _ t: repeat each T) {}
func gs() {
  g1({ (x: (Int, String)) in }, (1, "")); g1({ (x: Int.Type) in }, Int.self); g1({ (x: () -> Void) in }, {})
  g2({ (x: Int?) in x }, 1); g2({ (x: Int.Type?) in x }, Int.self)
  g3({ $0 }, "a"); g4({ $0 }, 1); g4({ $0 }, Cls()); g5({ _ in [] }, 1)
  g6({ x in { y in x } }, 1, "a"); g7({ $0(1) }, 1, "a"); g8({ $0 }, Cls()); g9({ [$0] }, [1])
  g10({ (a: Int, b: String) in }, 1, "")
}
func h1(_ a: Int.Type?, _ b: Int.Type??, _ c: (Int.Type?, Int), _ d: Result<Int.Type, Error>) {}
func h2() -> Int.Type? { nil }
func h3<T>(_ a: T.Type?) -> T.Type? { a }
func h4<T>(_ a: T.Type?) { let b: Any.Type? = a; _ = b }
extension CP { func x() {}; static func z() {} }
class K3: P2 { func f() {}; static func s() {}; func me() -> Self { self }; required init(z: Int) {}; var q: Int = 0 }
protocol P2 { func f(); static func s(); func me() -> Self; init(z: Int); func dflt(); var q: Int { get set }; func dflt2() -> Self }
extension P2 { func dflt() {}; func dflt2() -> Self { self } }
class K4<T>: P2 { func f() {}; static func s() {}; func me() -> Self { self }; required init(z: Int) {}; var q: Int = 0 }
protocol TT { associatedtype E: Error; func a() throws(E); func b(_ x: Big) throws(Big) }
struct TTi: TT { func a() throws(EE) {}; func b(_ x: Big) throws(Big) {} }
struct TTn: TT { typealias E = Never; func a() {}; func b(_ x: Big) {} }
struct Cond<T> { var t: T }
extension Cond: CustomStringConvertible where T: P { var description: String { "" } }
struct Addr { var p: UnsafeMutablePointer<String>; var x: String { unsafeAddress { UnsafePointer(p) } nonmutating unsafeMutableAddress { p } } }
nonisolated(nonsending) func ns(_ x: String) async throws -> Int { 1 }
struct NSm { nonisolated(nonsending) func m(_ x: Int) async {}; var g: Int { get async { 1 } } }
func pf(_ f: nonisolated(nonsending) @escaping (Int) async -> Void) {}
func pfc() { pf { _ in } }
func outer() { struct L { func m() {} }; func inner<T>(_ t: T) {}; inner(1); L().m(); class LC { var x = 1 }; _ = LC() }
struct Tup { var (a, b) = (1, "s"); var c: (Int, String) = (1, ""); var d: () = () }
@propertyWrapper struct Wr<T> { var wrappedValue: T; init(wrappedValue: T) { self.wrappedValue = wrappedValue } }
struct UW { @Wr var a: Int = 1; @Wr var b: String }
func npk<each T, each U>(_ a: (repeat (each T, each U)), _ b: repeat [each T]) -> Int where (repeat (each T, each U)): Any { 1 }
struct VP<each T> { var t: (repeat each T); func m() -> (Int, repeat each T) { fatalError() }; init(_ t: repeat each T) { self.t = (repeat each t) } }
