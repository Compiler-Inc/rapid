// The types of the test with the real layouts. generate.c reads the variables, main.swift makes the values.
class Cls { var a: Int; var b: Int; init(_ a: Int) { self.a = a; b = a + 1; live += 1 }; deinit { live -= 1 } }
final class Sub: Cls {}
protocol P { func number() -> Int }
protocol CP: AnyObject { func number() -> Int }
struct Tri { var a: UInt16; var b: UInt8 }
struct Five { var a: UInt32; var b: UInt8 }
struct Seven { var a: Five; var b: Bool; var c: UInt8 }
struct Pad { var a: Int8; var c: Cls; var b: Bool }
struct Un { unowned let c: Cls; var n: Int32 }
struct Wide { var a: Cls; var b: String; var c: (Int, Int, Int); var d: Cls; var e: [Int]; var f: Int8 }
struct Gen<T> { var a: Int8; var v: T; var o: T? }
struct None {}
struct Handle: ~Copyable { var c: Cls; var n: Int8; deinit { ended += 1 } }
struct Bare: ~Copyable { deinit { ended += 1 } }
struct Holder: ~Copyable { var c: Cls; var h: Handle; var b: Bare }
enum Lock: ~Copyable { case on(Cls), off }
struct Acts { var f: (Int) -> Int; var c: Cls }
enum Three { case a, b, c }
enum Tris { case a(Tri), b(Tri), c, d, e }
enum Fives { case a(Five), b(Tri), c(UInt8), d, e, f }
enum Sevens { case a(Seven), b(Seven), c }
enum Refs { case a(Cls), b(Cls), c, d, e }
enum Kinds { case a([Int]), b([String: Int]), c(Set<Int>), d, e }
enum Texts { case a(String), b(String), c(String), d, e }
enum Mixed { case a(Bool), b(Three), c, d, e, f }
enum Inner { case a(Refs), b(Cls), c }
enum Outer { case a(Inner), b(Refs), c(Cls), d }
enum Tables { case a(any CP), b(any CP), c, d }
enum Faults { case a(any Error), b(Cls), c }
enum Calls { case f((Int) -> Int), g(Cls), h }
enum Uns { case a(Un), b(Un), c }
enum Pads { case a(Pad), b(Wide), c }
enum Pairs { case a(Int8, Cls), b(x: Cls, y: Cls), c }
enum Hollow { case x(()), y(Cls), z, n(None) }
enum GE<T> { case a(T), b, c(T, Int), d }
enum Halves { case a(Double), b(Float), c }
enum Big1 { case p(Bool), q0, q1, q2, q3 }
enum Order { case x, a(Cls), y, b(String), z }
enum Metas { case a(Any.Type), b(Cls.Type), c }

var s0: Tri = Tri(a: 1, b: 2)
var s1: Seven = Seven(a: Five(a: 1, b: 2), b: true, c: 3)
var s2: Pad = pad(1)
var s3: Un = Un(c: kept, n: 1)
var s4: Wide = wide(1)
var s5: Gen<Cls> = Gen(a: 1, v: kept, o: nil)
var s6: Gen<String> = Gen(a: 1, v: "", o: nil)
var s7: (Int8, String, Cls?) = (1, "", nil)
var s8: Acts = Acts(f: { $0 }, c: kept)
var o0: Cls??? = nil
var o1: Bool?? = nil
var o2: String??? = nil
var o3: (any CP)? = nil
var o4: (any Error)? = nil
var o5: ((Int) -> Int)?? = nil
var o6: Pad?? = nil
var o7: (Int8, Cls)? = nil
var o8: Un? = nil
var o9: [Int]?? = nil
var e0: Tris = .c
var e1: Fives = .d
var e2: Sevens = .c
var e3: Refs = .c
var e4: Kinds = .d
var e5: Texts = .d
var e6: Mixed = .c
var e7: Inner = .c
var e8: Outer = .d
var e9: Tables = .c
var f0: Faults = .c
var f1: Calls = .h
var f2: Uns = .c
var f3: Pads = .c
var f4: Pairs = .c
var f5: Hollow = .z
var f6: GE<Cls> = .b
var f7: GE<String> = .b
var f8: GE<Bool> = .b
var f9: Halves = .c
var g0: Big1 = .q0
var g1: Result<Cls, any Error> = .success(kept)
var g2: Result<String, Never> = .success("")
var g3: Three = .a
var g4: Order = .x
var g5: Metas = .c
var g6: Outer? = nil
var g7: Kinds?? = nil
var g8: Many = .c0
var g9: Lots = .c0
enum Many { case p(Bool), c0, c1, c2, c3, c4, c5, c6, c7, c8, c9, c10, c11, c12, c13, c14, c15, c16, c17, c18, c19, c20, c21, c22, c23, c24, c25, c26, c27, c28, c29, c30, c31, c32, c33, c34, c35, c36, c37, c38, c39, c40, c41, c42, c43, c44, c45, c46, c47, c48, c49, c50, c51, c52, c53, c54, c55, c56, c57, c58, c59, c60, c61, c62, c63, c64, c65, c66, c67, c68, c69, c70, c71, c72, c73, c74, c75, c76, c77, c78, c79, c80, c81, c82, c83, c84, c85, c86, c87, c88, c89, c90, c91, c92, c93, c94, c95, c96, c97, c98, c99, c100, c101, c102, c103, c104, c105, c106, c107, c108, c109, c110, c111, c112, c113, c114, c115, c116, c117, c118, c119, c120, c121, c122, c123, c124, c125, c126, c127, c128, c129, c130, c131, c132, c133, c134, c135, c136, c137, c138, c139, c140, c141, c142, c143, c144, c145, c146, c147, c148, c149, c150, c151, c152, c153, c154, c155, c156, c157, c158, c159, c160, c161, c162, c163, c164, c165, c166, c167, c168, c169, c170, c171, c172, c173, c174, c175, c176, c177, c178, c179, c180, c181, c182, c183, c184, c185, c186, c187, c188, c189, c190, c191, c192, c193, c194, c195, c196, c197, c198, c199, c200, c201, c202, c203, c204, c205, c206, c207, c208, c209, c210, c211, c212, c213, c214, c215, c216, c217, c218, c219, c220, c221, c222, c223, c224, c225, c226, c227, c228, c229, c230, c231, c232, c233, c234, c235, c236, c237, c238, c239, c240, c241, c242, c243, c244, c245, c246, c247, c248, c249, c250, c251, c252, c253, c254, c255, c256, c257, c258, c259, c260, c261, c262, c263, c264, c265, c266, c267, c268, c269, c270, c271, c272, c273, c274, c275, c276, c277, c278, c279, c280, c281, c282, c283, c284, c285, c286, c287, c288, c289, c290, c291, c292, c293, c294, c295, c296, c297, c298, c299 }
enum Lots { case p(Cls), q(Sub), c0, c1, c2, c3, c4, c5, c6, c7, c8, c9, c10, c11, c12, c13, c14, c15, c16, c17, c18, c19, c20, c21, c22, c23, c24, c25, c26, c27, c28, c29, c30, c31, c32, c33, c34, c35, c36, c37, c38, c39, c40, c41, c42, c43, c44, c45, c46, c47, c48, c49, c50, c51, c52, c53, c54, c55, c56, c57, c58, c59, c60, c61, c62, c63, c64, c65, c66, c67, c68, c69, c70, c71, c72, c73, c74, c75, c76, c77, c78, c79 }
