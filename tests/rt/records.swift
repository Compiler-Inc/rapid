public protocol P { associatedtype A }
public protocol CB: AnyObject {}
public class C {}
public struct Empty {}
public struct Two { public var a: Int; let b: String; weak var c: C?; unowned let d: C; unowned(unsafe) var e: C }
struct Internal { var x: [Two]; var y: (Int, Empty)? }
private struct Hidden { var z: Int }
fileprivate enum HiddenE { case p, q }
public struct Outer { private struct In { var a: Int }; private var i: In; fileprivate enum Q<T> { case a(T) } ; struct Vis { var h: Int } }
public struct OuterG<T> { private struct In { var a: Int }; private var i: Int; fileprivate enum Q<U> { case a(T), b(U) } }
public enum Flat { case one, two, three }
public enum Pay { case a(Int), b(x: String, Two), c, d(Internal2) , e }
public struct Internal2 { public enum Deep { case r, s(Flat) }; var h: Deep }
indirect enum Tree { case leaf, node(Tree, Tree), val(Int) }
enum HalfTree { case leaf(Int); indirect case node(HalfTree) }
public struct G<T> { public var v: T; var w: [T]; public struct In<U: Hashable> { var t: T; var u: U } ; public enum E { case m(T), n } }
public struct GP<T: P & Hashable, U: Sequence> where U.Element == T.A, T.A: Hashable { var t: T; var a: T.A; var u: U }
public struct GC<T: C, U: CB, V: AnyObject> { var t: T; var u: U; var v: V }
public struct GS<T: Collection> where T.Element == Int, T.Index: Hashable { var t: T; var i: T.Index; var e: T.Element }
extension Two { struct Plain { var c: Int } }
extension G { public struct Ext { var q: Int }; struct Ext2<W> { var q: W; var r: T } }
public enum GE<T, U> { case a(T), b(U), c }
public enum One<T> { case only(T) }
enum Never2 {}
public struct Pk<each T> { var v: (repeat each T) }
public struct Pk2<A: P, each T: Hashable> { var a: A; var v: (repeat each T); var f: (repeat [each T]) -> Int }
public struct DeepP<each T> { struct In<A> { var a: A; var t: (repeat each T) } }
public struct NCS: ~Copyable { var a: Int }
public enum NCE: ~Copyable { case a(Int), b }
public struct NCG<T: ~Copyable>: ~Copyable { var a: Int }
public struct NE<T: ~Copyable, U, V: ~Copyable>: ~Copyable where U: Hashable { var u: U }
public struct SameT<T: Collection, U: Collection> where T.Element == U.Element { var t: T; var u: U; var x: U.Element; var y: T.Element }
public struct SameU<T: Collection, U: Collection> where U.Element == T.Element { var t: [U.Element]; var y: T.Element }
struct EqP<T, U: Collection> where T == U.Element { var a: T; var b: U.Element }
struct EqQ<T, U: Collection> where U.Element == T { var a: T; var b: [U.Element] }
struct Deep<T: Collection> where T.Element: Collection, T.Element.Element: Hashable { var a: T.Element; var b: T.Element.Element }
public struct GO<U: Sendable, V: Error> { var u: U; var v: V }
public struct GFixed<T> { var t: [T]; var n: Int }
public struct GFixed3<T> { var t: [T]; var n: Int8; var m: T.Type }
public enum GFixedE<T> { case a([T]), b(Int, String), c }
public enum GIndirect<T> { case a(T); indirect case b(GIndirect<T>, T); case c }
public indirect enum GAll<T> { case a(T), b(GAll<T>), c }
public enum ZeroE { case a(()), b(Int), c(Void), d }
public enum ZeroG<T> { case a(()), b(T), c(Void), d(T) }
public enum Lab { case one(x: Int), two(Int, y: String), three((Int, Int)), f((Int) -> Void), t(Int.Type) }
public struct Fn { var f: (Int) -> String; var g: (@Sendable () async throws -> Void)?; var m: any CB; var t: (a: Int, b: Any); var ar: [String: any CB] }
protocol PB {}
struct Again { var a: ([C], any CB, [C], any CB & PB, [Two], any PB, [Two]); var b: (any PB, [PB], C & CB, [String: PB]?, [PB]) }
enum AgainE<T: P> { case a(any PB, T.A, [T.A], any PB, T.A, [T.A]), b(any P) }
struct Res<T> { var a: Result<Int, Never>; var b: [Result<T, any Error>] }
protocol PC { associatedtype A: C; associatedtype B: CB; associatedtype D: PC }
struct Eq1<T: Collection> where T.Element == Int { var e: T.Element; var p: (T.Element, Bool)? }
enum Eq2<T: Collection> where T.Element == C { case a(T.Element), b(T.Element), c([T.Element]) }
struct Eq3<T: Collection> where T.Element == C { var e: T.Element }
struct InC1<T: PC> { var a: T.A }
struct InC2<T: PC> { var a: T.B; var b: T.D.A }
enum InC3<T: PC> { case a(T.A), b(T.D.B) }
struct InC4<T: PC> { unowned var a: T.A; unowned var b: T.B }
protocol PH { associatedtype A: Hashable; associatedtype L: PH }
protocol PHH: PH where L: CB {}
struct Imp1<T: PH, U: PHH> where T.A: Hashable, T.L.A == Int, U.A: Hashable, U.L: CB { var t: T; var u: U }
struct Imp2<T: PH> where T.A: Hashable, T.L.A: P { var t: T.L; var a: T.L.L }
protocol PX { associatedtype X: PH }
struct Imp3<T: PX> where T.X.A: Hashable, T.X.L: P { var a: T.X.A }
struct Fns { var a: (borrowing String, __shared Int, consuming C, inout Int) -> Void; var b: (Int...) -> Void; var c: (String, [Int]...) -> Int }
struct FnSends { var a: (consuming sending C, __shared sending C, sending Int) -> Void; var b: (sending C, inout sending C) -> Void }
@usableFromInline struct Inl { var a: Int }
@usableFromInline enum InlE<T> { case a(T), b }
public struct InlO { @usableFromInline struct In { var q: Int }; struct Out { var q: Int } }
private struct Hid2 { fileprivate struct In { var a: Int }; fileprivate enum InE { case a, b } }
public struct Dei: ~Copyable { var a: Int; deinit {} }
struct ErName { var a: (any Error, Internal2, Z0<Int>) }
enum WrE<T> { case a(T) }
struct WrS<T> { var a: T }
enum WrI { indirect case a(Int) }
struct Wr1 { var a: WrS<C> }
struct Wr2 { var a: WrE<[Int]> }
struct Wr3<T: AnyObject> { var a: WrE<WrS<T>> }
struct Wr4 { var a: WrI }
struct Wr5 { var a: WrS<Int> }
protocol PBB: PB {}
protocol CBB: CB {}
struct Impl { var a: any PB & PBB; var b: [any PBB & PB]; var c: C & AnyObject; var d: any CBB & CB; var e: any (PB & PBB).Type }
struct Names { var a: (Two, PayN.In, PayN, Two, G<C>, PayN) }
struct PayN { struct In { var b: Int8 } }
protocol PMany: PB, PH, CustomStringConvertible {}
struct Many<T: PMany> where T.A: Hashable { var a: T; var b: T.A; var c: any PB & PMany }
struct A_type_with_a_name_that_is_long_enough_to_fill_a_buffer_when_it_is_nested_a_few_times_in_others_0 { struct A_type_with_a_name_that_is_long_enough_to_fill_a_buffer_when_it_is_nested_a_few_times_in_others_1 { struct A_type_with_a_name_that_is_long_enough_to_fill_a_buffer_when_it_is_nested_a_few_times_in_others_2 { struct A_type_with_a_name_that_is_long_enough_to_fill_a_buffer_when_it_is_nested_a_few_times_in_others_3 { struct A_type_with_a_name_that_is_long_enough_to_fill_a_buffer_when_it_is_nested_a_few_times_in_others_4 { struct A_type_with_a_name_that_is_long_enough_to_fill_a_buffer_when_it_is_nested_a_few_times_in_others_5 { struct Z<T> { var t: T; struct Y { var u: T } } } } } } } }
struct Dp0 { var a: C }
struct Dp1 { var a: Dp0 }
struct Dp2 { var a: Dp1 }
struct Dp3 { var a: Dp2 }
struct Dp4 { var a: Dp3 }
struct Dp5 { var a: Dp4 }
struct Dp6 { var a: Dp5 }
struct Dp7 { var a: Dp6 }
struct Dp8 { var a: Dp7 }
struct Dp9 { var a: Dp8 }
struct Dp10 { var a: Dp9 }
struct Dp11 { var a: Dp10 }
struct Dp12 { var a: Dp11 }
struct Dp13 { var a: Dp12 }
struct Dp14 { var a: Dp13 }
struct Dp15 { var a: Dp14 }
struct Dp16 { var a: Dp15 }
struct Dp17 { var a: Dp16 }
struct Dp18 { var a: Dp17 }
struct Dp19 { var a: Dp18 }
struct Dp20 { var a: Dp19 }
struct Dp21 { var a: Dp20 }
struct Dp22 { var a: Dp21 }
struct Dp23 { var a: Dp22 }
struct Dp24 { var a: Dp23 }
struct Dp25 { var a: Dp24 }
struct Dp26 { var a: Dp25 }
struct Dp27 { var a: Dp26 }
struct Dp28 { var a: Dp27 }
struct Dp29 { var a: Dp28 }
struct Dp30 { var a: Dp29 }
struct Dp31 { var a: Dp30 }
struct Dp32 { var a: Dp31 }
struct Dp33 { var a: Dp32 }
struct Dp34 { var a: Dp33 }
struct Dp35 { var a: Dp34 }
struct Dp36 { var a: Dp35 }
struct Dp37 { var a: Dp36 }
struct Dp38 { var a: Dp37 }
struct Dp39 { var a: Dp38 }
struct Dp40 { var a: Dp39 }
struct Dp41 { var a: Dp40 }
struct Dp42 { var a: Dp41 }
struct Dp43 { var a: Dp42 }
struct Dp44 { var a: Dp43 }
struct Dp45 { var a: Dp44 }
struct Dp46 { var a: Dp45 }
struct Dp47 { var a: Dp46 }
struct Dp48 { var a: Dp47 }
struct Dp49 { var a: Dp48 }
struct Dp50 { var a: Dp49 }
struct Dp51 { var a: Dp50 }
struct Dp52 { var a: Dp51 }
struct Dp53 { var a: Dp52 }
struct Dp54 { var a: Dp53 }
struct Dp55 { var a: Dp54 }
struct Dp56 { var a: Dp55 }
struct Dp57 { var a: Dp56 }
struct Dp58 { var a: Dp57 }
struct Dp59 { var a: Dp58 }
struct Dp60 { var a: Dp59 }
struct Dp61 { var a: Dp60 }
struct Dp62 { var a: Dp61 }
struct Dp63 { var a: Dp62 }
struct Dp64 { var a: Dp63 }
struct Dp65 { var a: Dp64 }
struct Dp66 { var a: Dp65 }
struct Dp67 { var a: Dp66 }
struct Dp68 { var a: Dp67 }
struct Dp69 { var a: Dp68 }
struct Dp70 { var a: Dp69 }
enum DpE { indirect case a(Dp70); case b, c }
struct Same<T, U: PB> where T == T, U == U { var a: T; var b: U }
protocol PSup {}
protocol PSup2: PSup {}
class ClQ: PSup {}
class ClD: ClQ {}
class ClE: ClD, CB {}
extension ClD: PSup2 {}
struct SupA<T: ClD & PSup2 & PSup> { var a: T }
struct SupB<T: ClE> where T: ClQ, T: CB { var a: T }
struct SupC<T: ClQ & CB> { var a: T }
enum InvA<T: ~Copyable, U: ~Copyable>: ~Copyable where T == Int {}
enum InvB<T: ~Copyable, U: ~Copyable>: ~Copyable where T == U {}
enum InvC<T: ~Copyable, U, V: ~Copyable>: ~Copyable where U == V {}
struct RawA { unowned(unsafe) let f: AnyObject? }
struct RawB<T: AnyObject> { unowned(unsafe) let f: T }
enum RawE { case a(RawA), b(RawA) }
enum RawF { case a(RawB<AnyObject>), b(RawB<AnyObject>), c(RawB<C>) }
enum RawG { case a(RawB<C>), b(RawB<C>) }
struct Z0<T> {}
struct Param6<A, B, C, D, E, F> { var a: A; var f: F }
public struct WithDate { var a: Int; var d: Date }
public enum EnDate { case a(Date), b(Int), c }
public enum EnDate1 { case a(Date), c }
public struct GDate<T> { var t: T; var d: Date }
public struct OfDate { var w: WithDate }
/* which table of value witnesses is used */
public class OC: NSObject {}
struct S1 { var a: Int8 }
struct S2 { var a: Int16 }
struct S3 { var a: Int32 }
struct S5 { var a: Bool }
struct S6 { var a: Double }
struct S8 { var a, b: Int }
struct S9 { var a: Int32; var b: Int32 }
struct S10 { var a: C }
struct S11 { var a: OC }
struct S12 { var a: AnyObject }
struct S13 { var a: [Int] }
struct S14 { var a: String }
struct S15 { var a: C? }
struct S16 { var a: () -> Void }
struct S17 { var a: any P }
struct S18 { var a: any CB }
struct S19 { var a: Int.Type }
struct S21 { var a: UnsafeRawPointer }
struct S22 { var a: UnsafeRawPointer? }
struct S23 { weak var a: C? }
struct S24 { unowned var a: C }
struct S25 { unowned(unsafe) var a: C }
struct S26 { var a: Int8; var b: Int8 }
struct S27 { var a: () }
struct S29 { var a: S1; var b: S27 }
struct S32 { var a: Int? }
struct S33 { var a: S27; var b: S10 }
struct S34 { var a: S13 }
struct S35 { var a: S11 }
struct S36 { var a: Set<Int> }
struct S37 { var a: any Error }
struct S38 { var a: @convention(block) () -> Void }
struct S39 { var a: @convention(c) () -> Void }
struct S40 { var a: Dictionary<Int, String> }
struct S41 { var a: Any }
struct S42 { var a: Int; var b: Void }
struct S43 { var a: ContiguousArray<Int> }
struct S44 { var a: (Int8, Int8, Int8, Int8) }
struct S45 { var a: C & CB }
struct S46 { var a: (C, Void) }
struct S47 { var a: C.Type }
struct S48 { var a: S43 }
enum E1 { case a }
enum E3 { case a(Int) }
enum E4 { case a(C) }
enum E9 { indirect case a(Int) }
enum E10 { case a(()) }
struct G2<T> { var a: C }
struct G3<T> { var a: [T] }
struct G4<T: C> { var a: T }
struct G5<T: AnyObject> { var a: T }
struct G6<T> { var a: G2<T> }
struct G7<T> { var a: GFixed<T> }
enum G8<T> { case a }
enum G9<T> { case a, b }
