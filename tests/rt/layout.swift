// Declarations whose layouts tests/test_rt_layout.c compares with swiftc and the runtime.
import Foundation

class C { var a = 0 }
class D: NSObject { var a = 0 }
class GC<T> { var a: T? = nil }
actor Act {}
protocol P {}
protocol P2 {}
protocol PP: P {}
protocol Q: AnyObject {}
protocol R {}
struct S0 {}
struct S1 { var a: Int8; var b: Int }
struct S2 { var c: C; var n: Int; var b: Bool }
struct S3 { var a: String; var b: Bool }
struct S4 { var a: Int; var b: Int8 }
struct S5 { var a: S4; var b: Int8; var c: Bool }
struct Tup { var a: Int8; var b: (Int8, Int32); var c: Int8 }
struct Metas { var m: Any.Type; var p: any P.Type; var e: any Error; var k: any (P & P2).Type }
struct Thin { var a: Int.Type; var b: C.Type; var c: S1.Type; var d: Int8 }
struct Voids { var a: Void?; var b: Int }
struct Funcs { var a: () -> Void; var b: @convention(block) () -> Void; var c: @convention(c) () -> Void }

struct Weak { weak var c: C? }
struct WeakB { weak var c: C?; var b: Bool }
struct WeakD { weak var c: D? }
struct WeakObj { weak var c: AnyObject? }
struct WeakQ { weak var c: (any Q)? }
struct WeakQB { weak var c: (any Q)?; var b: Bool }
struct Uno { unowned var c: C }
struct UnoOpt { unowned var c: C? }
struct UnoD { unowned var c: D }
struct UnoDOpt { unowned var c: D? }
struct UnoNS { unowned var c: NSObject }
struct UnoQ { unowned var c: any Q }
struct UnoQOpt { unowned var c: (any Q)? }
struct Unm { unowned(unsafe) var c: C }
struct UnmOpt { unowned(unsafe) var c: C? }
struct UnmNS { unowned(unsafe) var c: NSObject }
struct UnmQ { unowned(unsafe) var c: any Q }
struct UnmQOpt { unowned(unsafe) var c: (any Q)? }
struct UnoCP { unowned var c: any C & P }
struct UnoDP { unowned var c: any D & P }
struct UnmCP { unowned(unsafe) var c: any C & P }
struct UnoGC<T: C> { unowned var c: T }
struct WeakG<T: AnyObject> { weak var c: T?; var b: Bool }
struct UnoG<T: AnyObject> { unowned var c: T }

enum Zero {}
enum E1 { case a }
enum E2 { case a, b }
enum E3 { case a, b, c }
enum E5: Int { case a, b, c, d, e }
indirect enum Ind { case a(Int), b(Int), c }
indirect enum IndOne { case a(Int), b, c }
indirect enum IndSelf { case a, b(IndSelf) }
struct Wrap { var a: Int8; var next: IndWrap }
enum IndWrap { case none; indirect case some(Wrap), other(Wrap, Int) }
indirect enum IndT<T> { case leaf(T), node(IndT<T>, IndT<T>), nothing }
enum IndT2<T> { case leaf(T); indirect case node(IndT2<T>, IndT2<T>) }
enum IndMix { indirect case a(Int); case b(C), c(Int8) }
enum IndMix2 { indirect case a(Int); case b(C), c }

enum M1 { case a(C), b(C) }
enum M2 { case a(C), b(C), c, d, e }
enum M3 { case a(Int), b(Bool) }
enum M4 { case a(String), b(Int), c }
enum M5 { case a(S2), b(C) }
enum M6 { case a(Bool), b(Bool), c }
enum M7 { case a(Int8), b(Int8), c, d }
enum M8 { case a(S1), b(Bool) }
enum M9 { case a((Int, Bool)), b(Int) }
enum M10 { case a(E3), b(E3), c(E3), d }
enum M11 { case a(()), b(Int) }
enum M12 { case a(S0), b(C) }
enum M13 { case a(C?), b(C?) }
enum M14 { case a(M1), b(M1) }
enum M15 { case a(C), b(NSObject), c(AnyObject), d(C), e(C) }
enum M16 { case a(C, Int), b(Int8, C) }
enum M17 { case a(Int8), b(Int32), c(C), d }
enum M18 { case e, a(S0), f, b(C), g, c(C) }
enum M19 { case a(Int.Type), b(C) }
enum M20 { case a(Never), b(C) }
enum M21 { case a(Data), b(Data) }
enum M22 { case a(Data), b(Data), c(Data), d(Data), e(Data) }
enum One { case a(C) }
enum One2 { case a(Bool) }
enum SP1 { case a(()), b }
enum SP2 { case a(S0) }
enum SP3 { case a(Int32), b, c }
enum SP4 { case a(C), b, c, d }

enum K2 { case a(Bool), b(Bool) }
enum H4 { case a(K2), b(K2) }
enum H8 { case a(H4), b(H4) }
enum H16 { case a(H8), b(H8) }
enum H32 { case a(H16), b(H16) }
enum H64 { case a(H32), b(H32) }
enum H128 { case a(H64), b(H64) }
enum F3 { case a(H64), b(H64), c(H64) }
enum F5 { case a(H64), b(H64), c(H64), d(H64), e(H64) }
enum F5e { case a(H64), b(H64), c(H64), d(H64), e(H64), x, y, z }
enum F2e { case a(H64), b(H64), x, y, z }
enum F2n { case a(H128), b(H128), x, y, z }

struct G1<T> { var a: T; var b: Bool }
struct G2<T, V> { var a: T; var b: V }
struct GTwice<T> { var a: G1<T>; var b: [T]; var c: G1<G1<T>> }
struct GMeta<T> { var a: T.Type; var b: Bool }
struct GCls<T: AnyObject> { var a: T; var b: Bool }
struct GE<T> {}
struct GNest<T> {
    enum In { case a(C), b(C) }
    enum Dep { case a(T), b(C) }
    var x: T
    var i: In
}
enum G3<T> { case a(T), b(T), c }
enum GMix<T> { case a(T), b(Int8), c }
enum GOne<T> { case a(T), b, c }
enum GNo<T> { case a(Int), b(Bool), c }
enum X1<T> { case a(T), b(()) }
enum X2<T> { case a(T), b(S0), c }
enum X3<T: AnyObject> { case a(T), b(T) }
enum X4<T: AnyObject> { case a(T), b, c }
enum X5<T> { case a(GC<T>), b(GC<T>) }
enum X6<T> { case a([T]), b(Int) }
enum X7<T> { case a(UnsafePointer<T>), b(C) }
enum X8<T: C> { case a(T), b(T) }
enum X9<T> { case a(T.Type), b(C) }
enum X10<T> { case a(GE<T>), b(C) }
enum X11<T> { case a(Optional<T>), b(C) }
enum X12<T: AnyObject> { case a(GCls<T>), b(GCls<T>) }
final class Qc: Q {}
enum X14 { case a(@convention(c) () -> Void, x: @Sendable (Int) -> Void), b(@convention(block) () -> Void) }
enum X15<T: AnyObject> { case a(G2<T, C>), b(G2<Int, C>) }
enum X13<T: Q> { case a(T), b(C) }
struct Buf { var a: Any; var c: C }
struct BufG<T> { var a: any P; var n: Int32; var t: [T] }
enum Buf1 { case a(Buf), b(Buf) }
enum Buf2 { case a(Any), b(C, C, C, C), c }
enum Buf3 { case a((any P)?, C), b(Int8), c, d }
enum Buf4 { case a(BufG<Int>), b(C) }
enum Buf5 { case a(Buf1, C), b(Buf1, C) }
enum Buf6 { case a([Any], C), b([Any], C) }
