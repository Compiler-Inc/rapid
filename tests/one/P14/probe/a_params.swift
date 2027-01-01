struct Triv { var a: Int; var b: Bool }
struct Hold { var s: String; var n: Int }
struct Empty {}
enum Plain { case a, b }
enum Load { case none; case one(String); case two(Int, Hold); indirect case rec(Load) }
enum TrivE { case x(Int), y(Double, Bool) }
class Cls {}
final class Fin: Cls {}
actor Act {}
protocol P {}; struct SomeP: P { var s: String = "" }; class SomeCP: CP {}
protocol CP: AnyObject {}
struct Gen<T> { var v: T }
struct Phantom<T> { var n: Int }
class GCls<T> {}
struct Exi { var p: P }
struct Weak { weak var c: Cls? }
struct Unow { unowned var c: Cls }
struct Unman { unowned(unsafe) var c: Cls }
struct Fns { var f: () -> Void }
struct Metas { var a: Int.Type; var b: Any.Type; var c: Cls.Type }
struct NC: ~Copyable { var n: Int }
struct NCD: ~Copyable { var n: Int; deinit {} }
func p_int(_ x: Int) {}
func p_triv(_ x: Triv, _ y: Plain, _ z: TrivE, _ e: Empty) {}
func p_str(_ x: String, _ y: Hold, _ z: Load) {}
func p_cls(_ x: Cls, _ y: Fin, _ z: Act) {}
func p_opt(_ x: Cls?, _ y: Int?, _ z: String??, _ w: P?) {}
func p_arr(_ x: [Int], _ y: [String: P], _ z: Set<Int>) {}
func p_exi(_ x: P, _ y: CP, _ z: Any, _ w: AnyObject, _ e: Error) {}
func p_exi2(_ x: P & CP, _ y: Cls & P, _ z: Sendable, _ w: any Sendable & AnyObject) {}
func p_tup(_ x: (Int, String), _ y: (P, Int), _ z: (), _ w: ((Cls, Int), Bool)) {}
func p_gen(_ x: Gen<Int>, _ y: Gen<String>, _ z: Gen<P>, _ w: GCls<P>) {}
func p_agg(_ x: Exi, _ y: Weak, _ z: Unow, _ u: Unman, _ f: Fns, _ m: Metas) {}
func p_phantom<T>(_ x: Phantom<T>, _ y: Phantom<Int>, _ z: Gen<T>) {}
func p_T<T>(_ x: T, _ y: T?, _ z: [T], _ w: (T, Int), _ g: GCls<T>) {}
func p_TC<T: Cls, U: AnyObject, V: CP>(_ x: T, _ y: U, _ z: V, _ w: U?) {}
func p_assoc<S: Sequence>(_ x: S, _ y: S.Element, _ z: S.Element?) {}
func p_same<S: Sequence>(_ x: S, _ y: S.Element) where S.Element == Int {}
func p_meta(_ a: Int.Type, _ b: Cls.Type, _ c: P.Type, _ d: Any.Type, _ e: AnyClass, _ f: Plain.Type, _ g: (Int, Int).Type) {}
func p_metaT<T, U: AnyObject>(_ a: T.Type, _ b: U.Type, _ c: Gen<T>.Type, _ d: [T].Type) {}
func p_metaO(_ a: Int.Type?, _ b: Cls.Type?, _ c: Any.Type?, _ d: (Int.Type, Int)) {}
func p_inout(_ a: inout Int, _ b: inout String, _ c: inout P, _ d: inout Cls) {}
func p_inoutT<T>(_ a: inout T, _ b: inout [T]) {}
func p_owned(_ a: __owned String, _ b: consuming Cls, _ c: consuming P, _ d: consuming Int) {}
func p_ownedT<T>(_ a: __owned T, _ b: consuming T, _ c: sending T) {}
func p_borrow(_ a: borrowing String, _ b: __shared Cls, _ c: borrowing P, _ d: borrowing Int) {}
func p_send(_ a: sending String, _ b: sending Cls, _ c: sending Int, _ d: sending P) {}
func p_nc(_ a: borrowing NC, _ b: consuming NC, _ c: inout NC, _ d: borrowing NCD, _ e: consuming NCD) {}
func p_ncT<T: ~Copyable>(_ a: borrowing T, _ b: consuming T, _ c: inout T) {}
func p_var(_ a: Int..., b: P..., c: String...) {}
func p_auto(_ a: @autoclosure () -> Int, _ b: @autoclosure @escaping () -> String) {}
func p_any(_ a: Any?, _ b: [Any], _ c: Error?, _ d: AnyObject?) {}
func p_iuo(_ a: Cls!, _ b: String!) {}
func p_ptr(_ a: UnsafePointer<Int>, _ b: UnsafeMutableRawPointer?, _ c: OpaquePointer) {}
func p_std(_ a: Character, _ b: Substring, _ c: AnyHashable, _ d: ClosedRange<Int>, _ e: KeyPath<Hold, Int>) {}
func p_some(_ a: some P, _ b: some AnyObject) {}
func p_result(_ a: Result<Int, Error>, _ b: Result<P, Error>, _ c: Result<String, Never>) {}
func p_never(_ a: Never) {}
func p_unm(_ a: Unmanaged<Cls>) {}
func p_self(_ a: any Equatable, _ b: any Sequence<Int>) {}
func r_int() -> Int { 1 }
func r_str() -> String { "" }
func r_cls() -> Cls { Cls() }
func r_p() -> P { fatalError() }
func r_cp() -> CP { fatalError() }
func r_tup() -> (Int, String, (Cls, Bool)) { fatalError() }
func r_tupP() -> (Int, P, String) { fatalError() }
func r_void() {}
func r_empty() -> Empty { Empty() }
func r_never() -> Never { fatalError() }
func r_T<T>(_ x: T) -> T { x }
func r_optT<T>(_ x: T) -> T? { x }
func r_tupT<T>(_ x: T) -> (T, Int) { (x, 1) }
func r_arrT<T>(_ x: T) -> [T] { [x] }
func r_meta() -> Int.Type { Int.self }
func r_metaC() -> Cls.Type { Cls.self }
func r_metaT<T>(_ x: T) -> T.Type { T.self }
func r_metaA() -> Any.Type { Int.self }
func r_some() -> some P { SomeP() }
func r_someC() -> some CP { SomeCP() }
func r_someS() -> some Sequence<Int> { [1] }
func r_nc() -> NC { NC(n: 1) }
func r_send() -> sending Cls { Cls() }
func r_opt() -> Cls? { nil }
func r_tupvoid() -> ((), Int) { ((), 1) }
func t_err() throws {}
func t_errI(_ x: String) throws -> Int { 1 }
struct EE: Error { var s: String }
enum ET: Error { case a }
func t_typed() throws(EE) {}
func t_typedE() throws(ET) -> Int { 1 }
func t_any() throws(any Error) {}
func t_never() throws(Never) {}
func t_gen<E: Error>(_ e: E) throws(E) {}
func t_genf<T, E: Error>(_ f: () throws(E) -> T) throws(E) -> T { try f() }
func t_re(_ f: () throws -> Void) rethrows {}
func a_1() async {}
func a_2(_ x: String) async throws -> String { x }
nonisolated(nonsending) func a_3(_ x: Int) async {}
@concurrent func a_4(_ x: Int) async {}
@MainActor func a_5(_ x: Int) async {}
@MainActor func a_6(_ x: Int) {}
func a_7(_ x: isolated Act, _ y: Int) {}
func a_8(_ x: isolated (any Actor)? = #isolation) async {}
func k_pack<each T>(_ x: repeat each T) {}
func k_pack2<each T>(_ x: repeat each T) -> (repeat each T) { (repeat each x) }
func k_pack3<each T>(_ x: (repeat each T)) {}
func k_pack4<each T: P>(_ x: repeat (each T).Type) {}
func v_val<let N: Int>(_ x: InlineArray<N, Int>) {}
