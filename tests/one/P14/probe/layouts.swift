class Cls {}
protocol P {}
protocol CP: AnyObject {}
struct Hold { var s: String; var n: Int }
struct Mix { var a: Int8; var b: Int; var c: Bool; var d: Int16; var e: String }
struct Flag { var n: Int32; var b: Bool }
struct Gen<T> { var a: Int8; var v: T; var o: T? }
enum One { case only }
enum Three { case a, b, c }
enum Load { case none; case one(String); case two(Int, Hold); indirect case rec(Load) }
enum Refs { case a(Cls), b(Cls), c, d, e }
enum Words { case a(Int), b(Double), c, d }
enum Small { case a(Bool), b(Three), c, d, e, f }
enum Bytes { case v(UInt8), a, b, c }
enum Bools { case v(Bool), a, b, c }
enum Ints { case v(Int), a, b, c }
enum Hollow { case x(()), y(Int), z }
enum GE<T> { case a(T), b, c(T, Int), d }
enum Deep { case p(Refs), q(Cls), r }
enum Fun { case f(() -> Int), g(any P), h(any Error), i }
var v0: Bool = true
var v1: Mix = Mix(a: 1, b: 2, c: true, d: 3, e: "abc")
var v2: Gen<Bool> = Gen(a: 1, v: true, o: nil)
var v3: (Int8, String, Bool) = (1, "a", true)
var v4: Gen<String> = Gen(a: 1, v: "x", o: "y")
var v5: Flag = Flag(n: 1, b: true)
var v6: any P = PX()
var v7: any CP = CX()
var v8: () -> Void = {}
var v9: Any.Type = Int.self
var o0: Bool?
var o1: Bool??
var o2: String?
var o3: String??
var o4: Int?
var o5: Int??
var o6: Cls?
var o7: Cls??
var o8: (() -> Void)?
var o9: (any P)?
var p0: (any CP)?
var p1: (any Error)?
var p2: Any.Type?
var p3: UnsafeRawPointer?
var p4: UnsafeRawPointer??
var p5: Hold?
var p6: Flag?
var p7: Flag??
var p8: (Int, Bool)?
var p9: Three?
var q0: Load?
var q1: Refs?
var q2: Refs??
var q3: Words?
var q4: Small?
var q5: Bytes?
var q6: [Int]?
var q7: Gen<Cls>?
var q8: Load??
var e0: One = .only
var e1: Three = .a
var e2: Load = .none
var e3: Refs = .c
var e4: Words = .c
var e5: Small = .c
var e6: Bytes = .a
var e7: Bools = .a
var e8: Ints = .a
var e9: Hollow = .z
var g0: GE<Int> = .b
var g1: GE<Bool> = .b
var g2: GE<Cls> = .b
var g3: Result<Int, any Error> = .success(1)
var g4: Result<String, Never> = .success("a")
var g5: Deep = .r
var g6: Fun = .i
var g7: GE<String> = .b
struct PX: P { var a = 1 }
class CX: CP {}
struct XE: Error {}
enum Runs { case a(UnownedSerialExecutor), b(UnownedSerialExecutor), c, d, e }
enum Jobs { case a(UnownedJob), b(UnownedJob), c(UnownedJob), d, e }
enum Waits { case a(UnsafeContinuation<Int, Never>), b(UnsafeContinuation<Int, Never>), c, d }
enum Second { case a(UnownedSerialExecutor), b(Int, Cls), c }
struct Place { var n: Int8; var r: UnownedSerialExecutor; var j: UnownedJob?; var b: Bool }
var h0: UnownedSerialExecutor?
var h1: UnownedSerialExecutor??
var h2: UnownedJob??
var h3: UnsafeContinuation<Int, Never>??
var h4: Runs = .c
var h5: Jobs = .d
var h6: Waits = .c
var h7: Second = .c
var h8: Place?
var h9: Runs?
