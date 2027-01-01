// The types of test_values.c. A line that begins with two slashes, = and a name has values of that type.
import Foundation
protocol P {}
protocol Q {}
@objc protocol OP {}
enum Abc { case a, b, c }
//= Abc .a, .b, .c
enum One { case a }
//= One .a
enum M2 { case a(C), b(C) }
//= M2 .a(C()), .b(C())
enum M3 { case a(C), b(C), c(C), n, m }
//= M3 .a(C()), .b(C()), .c(C()), .n, .m
enum MI { case a(Int), b(Int) }
//= MI .a(1), .b(-1)
enum MIe { case a(Int), b(Int), c, d }
//= MIe .a(1), .b(-1), .c, .d
enum MB { case a(Bool), b(Bool) }
//= MB .a(true), .b(false)
enum MB3 { case a(Bool), b(Bool), c(Bool), n, m }
//= MB3 .a(true), .b(false), .c(true), .n, .m
enum MS { case a(String), b(String) }
//= MS .a("x"), .b("a string that is not small any more"), .a(String(repeating: "long", count: 20))
enum MSI { case a(String), b(Int), c }
//= MSI .a("x"), .b(4), .a(String(repeating: "long", count: 20)), .c
enum M8 { case a(Int32), b(Int32, Bool), c(Bool) }
//= M8 .a(5), .b(-1, true), .c(true)
enum MA { case a([Int]), b([Int: Int]), c }
//= MA .a([1, 2]), .b([1: 2]), .c, .a([]), .b([:])
enum MU { case a(UInt8), b(UInt8) }
//= MU .a(255), .b(0)
struct P5 { var x: Int32; var y: Bool }
//= P5 P5(x: 1, y: true), P5(x: -1, y: false)
enum MP { case a(P5), b(P5), c }
//= MP .a(P5(x: 1, y: true)), .b(P5(x: -1, y: false)), .c
enum S1 { case a(Bool), b, c }
//= S1 .a(true), .a(false), .b, .c
enum S2 { case a(Int32), b, c }
//= S2 .a(0), .a(-1), .b, .c
enum MF { case a(() -> Void), b(() -> Void) }
//= MF .a(fn(C())), .b(fn(C()))
enum ML { case a(C, C), b(C, C), c(C, C), d }
//= ML .a(C(), C()), .b(C(), C()), .c(C(), C()), .d
struct SE { var e: any Error }
//= SE SE(e: Small()), SE(e: NSError(domain: "x", code: 1)), SE(e: Large())
struct SA { var e: Any }
//= SA SA(e: 1), SA(e: C()), SA(e: Large()), SA(e: "text"), SA(e: Small())
struct SP { var e: any P & Q; var o: (any P)? }
//= SP SP(e: C(), o: nil), SP(e: C(), o: Large()), SP(e: C(), o: Small())
struct SCP { var e: OP; var f: (any OP)? }
//= SCP SCP(e: O(), f: nil), SCP(e: O(), f: O())
struct SPO { var e: any P & AnyObject; var f: (any P & Q & AnyObject)? }
//= SPO SPO(e: C(), f: nil), SPO(e: C(), f: C())
struct SM { var e: Any.Type; var c: C.Type? }
//= SM SM(e: Int.self, c: nil), SM(e: C.self, c: C.self)
struct SF { var f: () -> Void }
//= SF SF(f: fn(C())), SF(f: finish2)
struct SFO { var f: (() -> Void)?; var b: (@convention(block) () -> Void)? }
//= SFO SFO(f: nil, b: nil), SFO(f: fn(C()), b: block(C())), SFO(f: finish2, b: nil)
struct SW { unowned var c: C; unowned(unsafe) var u: C; unowned var o: C? }
//= SW SW(c: kept, u: kept, o: nil), SW(c: kept, u: kept, o: kept)
struct SWO { unowned var c: O; unowned(unsafe) var u: O?; unowned var a: AnyObject }
//= SWO SWO(c: keptO, u: nil, a: keptO), SWO(c: keptO, u: keptO, a: kept)
struct SK { weak var c: C?; var n: Int; weak var o: O?; weak var p: (any P & AnyObject)? }
//= SK SK(c: kept, n: 1, o: keptO, p: kept), SK(c: nil, n: 2, o: nil, p: nil)
enum EK { case a(SK), b(SW), c, d(Int) }
//= EK .a(SK(c: kept, n: 1, o: keptO, p: kept)), .b(SW(c: kept, u: kept, o: nil)), .c, .d(3)
struct SO { var a: Int; var s: String; var b: Bool }
//= SO SO(a: 1, s: "s", b: true), SO(a: 1, s: String(repeating: "long", count: 20), b: false)
struct Strings { var a: String?; var b: String??; var c: [String]?; var d: ArraySlice<String> }
//= Strings Strings(a: nil, b: nil, c: nil, d: ["x"]), Strings(a: "a", b: .some(nil), c: ["a"], d: []), Strings(a: "", b: String(repeating: "long", count: 20), c: [], d: [])
enum MO { case a(C?), b(C?) }
//= MO .a(nil), .b(nil), .a(C()), .b(C())
struct Oo { var a: C?; var b: C??; var c: Int?; var d: Bool??; var e: Abc? }
//= Oo Oo(a: nil, b: nil, c: nil, d: nil, e: nil), Oo(a: C(), b: C(), c: 1, d: true, e: .c), Oo(a: C(), b: .some(nil), c: 0, d: .some(nil), e: .a)
enum MBl { case a(f: @convention(block) () -> Void), b(f: @convention(block) () -> Void), c(C) }
//= MBl .a(f: block(C())), .b(f: block(C())), .c(C())
enum MAny { case a(Any), b(any P), c(C), d }
//= MAny .a(1), .a(Large()), .b(Large()), .b(C()), .c(C()), .d
indirect enum Tree { case leaf, node(Tree, Int, Tree), text(String) }
//= Tree .leaf, .node(.leaf, 1, .leaf), .text("x"), .node(.text("long enough to be a real object"), 1, .leaf)
enum Mixed: Error { indirect case a(Int); case b(C), c(String), d }
//= Mixed .a(1), .b(C()), .c("x"), .d
enum Deep { case a(M2), b(M3), c(MO), d(MA) }
//= Deep .a(.a(C())), .a(.b(C())), .b(.c(C())), .b(.n), .c(.b(nil)), .c(.a(C())), .d(.c), .d(.a([1])), .d(.b([1: 2]))
enum Deeper { case a(Deep), b(Deep, C), c(M2, M2), d(MBl), e }
//= Deeper .a(.a(.b(C()))), .b(.b(.n), C()), .c(.a(C()), .b(C())), .d(.a(f: block(C()))), .d(.c(C())), .e, .a(.c(.a(nil)))
struct Many { var a: Deep; var b: Deep; var c: Deeper; var d: Deeper?; var e: Tree }
//= Many Many(a: .a(.a(C())), b: .c(.b(nil)), c: .e, d: nil, e: .leaf), Many(a: .d(.a([1])), b: .b(.b(C())), c: .b(.a(.b(C())), C()), d: .c(.a(C()), .b(C())), e: .text("a long text, not a small one"))
enum K32 { case a(Int32, Int), b(Int32, Int) }
//= K32 .a(1, -1), .b(-1, -1)
enum K32c { case a(Int32, Int), b(Int32, Int), c(Int32, Int), d, e }
//= K32c .a(1, -1), .b(-1, -1), .c(3, 4), .d, .e
enum K35 { case a(C, C, C, C, C), b(C, C, C, C, C) }
//= K35 .a(C(), C(), C(), C(), C()), .b(C(), C(), C(), C(), C())
enum K39 { case a(Int32, Int, Bool), b(Int32, Int, Bool) }
//= K39 .a(1, 2, true), .b(-1, -1, false)
enum K56 { case a(Int8, Int), b(Int8, Int), c }
//= K56 .a(1, 2), .b(-1, -1), .c
struct Big { var a: (Int, Int, Int, Int), b: (Int, Int, Int, Int, Int, Int), s: String, c: (Int, Int, Int, Int, Int, Int, Int, Int, Int) }
//= Big Big(a: (1, 2, 3, 4), b: (1, 2, 3, 4, 5, 6), s: "x", c: (1, 2, 3, 4, 5, 6, 7, 8, 9)), Big(a: (1, 2, 3, 4), b: (1, 2, 3, 4, 5, 6), s: String(repeating: "long", count: 20), c: (1, 2, 3, 4, 5, 6, 7, 8, 9))
enum EBig { case a(Big), b(Big, C), c, d }
//= EBig .a(Big(a: (1, 2, 3, 4), b: (1, 2, 3, 4, 5, 6), s: String(repeating: "long", count: 20), c: (1, 2, 3, 4, 5, 6, 7, 8, 9))), .b(Big(a: (1, 2, 3, 4), b: (1, 2, 3, 4, 5, 6), s: "x", c: (1, 2, 3, 4, 5, 6, 7, 8, 9)), C()), .c, .d
struct U24 { var a: UInt8; var b: UInt8; var c: UInt8 }
//= U24 U24(a: 1, b: 2, c: 3)
enum S24 { case a(U24), b, c }
//= S24 .a(U24(a: 1, b: 2, c: 3)), .b, .c
enum M24 { case a(U24), b(U24), c, d }
//= M24 .a(U24(a: 1, b: 2, c: 3)), .b(U24(a: 255, b: 254, c: 253)), .c, .d
struct U7 { var a: UInt32; var b: UInt16; var c: UInt8 }
//= U7 U7(a: 1, b: 2, c: 3)
enum M7 { case a(U7), b(U7), c(Bool, Abc) }
//= M7 .a(U7(a: 1, b: 2, c: 3)), .b(U7(a: 1, b: 2, c: 3)), .c(true, .b)
struct Wrap { var a: Int }
//= Wrap Wrap(a: 1)
struct WrapC { var a: C }
//= WrapC WrapC(a: C()), WrapC(a: C())
struct WrapO { var a: O }
//= WrapO WrapO(a: O())
struct WrapA { var a: [C] }
//= WrapA WrapA(a: [C()]), WrapA(a: [])
struct Fl { var a: Float; var b: Double; var c: Int16 }
//= Fl Fl(a: 1, b: 2, c: 3)
struct Empty {}
//= Empty Empty()
struct Gen<T: AnyObject> { var a: T; var b: [T]; var c: T?; weak var d: T? }
//= Gen Gen(a: kept, b: [kept], c: nil, d: nil), Gen(a: C(), b: [], c: C(), d: kept)
enum GenE<T: AnyObject, U> { case a(T), b([U]), c(T, T), d }
//= GenE GenE<C, Int>.a(C()), .b([1]), .c(C(), C()), .d
struct GenO<T> { var a: [T]; var b: C?; var c: [T]? }
//= GenO GenO<Int>(a: [1], b: nil, c: nil), GenO(a: [], b: C(), c: [2])
