// Prints the bytes of values as the stock compiler lays them out: variable, case, size, stride, alignment, bytes.
import Darwin
func show<T>(_ name: String, _ c: String, _ value: T) {
  let size = MemoryLayout<T>.size
  let memory = UnsafeMutableRawPointer.allocate(byteCount: max(size, 1), alignment: 16)
  memset(memory, 0, max(size, 1))
  memory.initializeMemory(as: T.self, repeating: value, count: 1)
  let bytes = UnsafeRawBufferPointer(start: memory, count: size).map { byte -> String in
    let digits = String(byte, radix: 16); return digits.count == 1 ? "0" + digits : digits }.joined()
  print(name, c, size, MemoryLayout<T>.stride, MemoryLayout<T>.alignment, bytes.isEmpty ? "-" : bytes)
}
func offsets(_ name: String, _ list: [Int?]) { print(name, "offsets", list.map { String($0!) }.joined(separator: " ")) }
@main struct Main { static func main() {
  show("v0", "-", v0); show("v1", "-", v1); show("v2", "-", v2); show("v3", "-", v3); show("v4", "-", v4)
  show("v5", "-", v5); show("v6", "-", v6); show("v7", "-", v7); show("v8", "-", v8); show("v9", "-", v9)
  offsets("v1", [MemoryLayout<Mix>.offset(of: \.a), MemoryLayout<Mix>.offset(of: \.b), MemoryLayout<Mix>.offset(of: \.c), MemoryLayout<Mix>.offset(of: \.d), MemoryLayout<Mix>.offset(of: \.e)])
  offsets("v4", [MemoryLayout<Gen<String>>.offset(of: \.a), MemoryLayout<Gen<String>>.offset(of: \.v), MemoryLayout<Gen<String>>.offset(of: \.o)])
  offsets("v2", [MemoryLayout<Gen<Bool>>.offset(of: \.a), MemoryLayout<Gen<Bool>>.offset(of: \.v), MemoryLayout<Gen<Bool>>.offset(of: \.o)])
  show("o0", "none", o0); show("o0", "some", Bool?.some(true)); show("o1", "none", o1); show("o1", "some", Bool??.some(nil))
  show("o2", "none", o2); show("o2", "some", String?.some("abc")); show("o3", "none", o3); show("o3", "some", String??.some(nil))
  show("o4", "none", o4); show("o4", "some", Int?.some(-1)); show("o5", "none", o5); show("o5", "some", Int??.some(nil)); show("o5", "some", Int??.some(5))
  show("o6", "none", o6); show("o6", "some", Cls?.some(Cls())); show("o7", "none", o7); show("o7", "some", Cls??.some(nil))
  show("o8", "none", o8); show("o8", "some", (() -> Void)?.some({})); show("o9", "none", o9); show("o9", "some", (any P)?.some(PX()))
  show("p0", "none", p0); show("p0", "some", (any CP)?.some(CX())); show("p1", "none", p1); show("p1", "some", (any Error)?.some(XE()))
  show("p2", "none", p2); show("p2", "some", Any.Type?.some(Int.self)); show("p3", "none", p3); show("p3", "some", UnsafeRawPointer?.some(UnsafeRawPointer(bitPattern: 16)!))
  show("p4", "none", p4); show("p4", "some", UnsafeRawPointer??.some(nil)); show("p5", "none", p5); show("p5", "some", Hold?.some(Hold(s: "a", n: 2)))
  show("p6", "none", p6); show("p6", "some", Flag?.some(v5)); show("p7", "none", p7); show("p7", "some", Flag??.some(nil))
  show("p8", "none", p8); show("p8", "some", (Int, Bool)?.some((1, true))); show("p9", "none", p9); show("p9", "some", Three?.some(.c))
  for l in [Load.none, .one("a"), .two(1, Hold(s: "b", n: 3)), .rec(.none)] {
    let c: String; switch l { case .none: c = "none"; case .one: c = "one"; case .two: c = "two"; case .rec: c = "rec" }
    show("e2", c, l); show("q0", "some", Load?.some(l)); show("q8", "some", Load??.some(l)) }
  show("q0", "none", q0); show("q8", "none", q8); show("q8", "some", Load??.some(nil))
  for l in [Refs.a(Cls()), .b(Cls()), .c, .d, .e] {
    let c: String; switch l { case .a: c = "a"; case .b: c = "b"; case .c: c = "c"; case .d: c = "d"; case .e: c = "e" }
    show("e3", c, l); show("q1", "some", Refs?.some(l)); show("q2", "some", Refs??.some(l)); show("g5", "p", Deep.p(l)) }
  show("q1", "none", q1); show("q2", "none", q2); show("q2", "some", Refs??.some(nil)); show("g5", "q", Deep.q(Cls())); show("g5", "r", g5)
  show("e4", "a", Words.a(-1)); show("e4", "b", Words.b(1)); show("e4", "c", Words.c); show("e4", "d", Words.d); show("q3", "none", q3); show("q3", "some", Words?.some(.d))
  show("e5", "a", Small.a(true)); show("e5", "b", Small.b(.c)); show("e5", "c", Small.c); show("e5", "d", Small.d); show("e5", "e", Small.e); show("e5", "f", Small.f)
  show("q4", "none", q4); show("q4", "some", Small?.some(.f)); show("q5", "none", q5); show("q5", "some", Bytes?.some(.c)); show("q6", "none", q6); show("q6", "some", [Int]?.some([1]))
  show("q7", "none", q7); show("q7", "some", Gen<Cls>?.some(Gen(a: 1, v: Cls(), o: nil)))
  show("e0", "only", e0); show("e1", "a", Three.a); show("e1", "b", Three.b); show("e1", "c", Three.c)
  show("e6", "v", Bytes.v(255)); show("e6", "a", Bytes.a); show("e6", "b", Bytes.b); show("e6", "c", Bytes.c)
  show("e7", "v", Bools.v(true)); show("e7", "a", Bools.a); show("e7", "b", Bools.b); show("e7", "c", Bools.c)
  show("e8", "v", Ints.v(-1)); show("e8", "a", Ints.a); show("e8", "b", Ints.b); show("e8", "c", Ints.c)
  show("e9", "x", Hollow.x(())); show("e9", "y", Hollow.y(-1)); show("e9", "z", Hollow.z)
  show("g0", "a", GE<Int>.a(-1)); show("g0", "b", GE<Int>.b); show("g0", "c", GE<Int>.c(1, -1)); show("g0", "d", GE<Int>.d)
  show("g1", "a", GE<Bool>.a(true)); show("g1", "b", GE<Bool>.b); show("g1", "c", GE<Bool>.c(true, -1)); show("g1", "d", GE<Bool>.d)
  show("g2", "a", GE<Cls>.a(Cls())); show("g2", "b", GE<Cls>.b); show("g2", "c", GE<Cls>.c(Cls(), -1)); show("g2", "d", GE<Cls>.d)
  show("g7", "a", GE<String>.a("a")); show("g7", "b", GE<String>.b); show("g7", "c", GE<String>.c("b", -1)); show("g7", "d", GE<String>.d)
  show("g3", "success", g3); show("g3", "failure", Result<Int, any Error>.failure(XE())); show("g4", "success", g4)
  show("g6", "f", Fun.f({ 1 })); show("g6", "g", Fun.g(PX())); show("g6", "h", Fun.h(XE())); show("g6", "i", Fun.i)
  let run = MainActor.shared.unownedExecutor, job = unsafeBitCast(0x10, to: UnownedJob.self)
  let wait = unsafeBitCast(0x20, to: UnsafeContinuation<Int, Never>.self)
  show("h0", "none", h0); show("h0", "some", UnownedSerialExecutor?.some(run)); show("h1", "none", h1); show("h1", "some", UnownedSerialExecutor??.some(nil)); show("h1", "some", UnownedSerialExecutor??.some(run))
  show("h2", "none", h2); show("h2", "some", UnownedJob??.some(nil)); show("h2", "some", UnownedJob??.some(job))
  show("h3", "none", h3); show("h3", "some", UnsafeContinuation<Int, Never>??.some(nil)); show("h3", "some", UnsafeContinuation<Int, Never>??.some(wait))
  for l in [Runs.a(run), .b(run), .c, .d, .e] {
    let c: String; switch l { case .a: c = "a"; case .b: c = "b"; case .c: c = "c"; case .d: c = "d"; case .e: c = "e" }
    show("h4", c, l); show("h9", "some", Runs?.some(l)) }
  show("h5", "a", Jobs.a(job)); show("h5", "b", Jobs.b(job)); show("h5", "c", Jobs.c(job)); show("h5", "d", Jobs.d); show("h5", "e", Jobs.e)
  show("h6", "a", Waits.a(wait)); show("h6", "b", Waits.b(wait)); show("h6", "c", Waits.c); show("h6", "d", Waits.d)
  show("h7", "a", Second.a(run)); show("h7", "b", Second.b(-1, Cls())); show("h7", "c", Second.c)
  show("h8", "none", h8); show("h8", "some", Place?.some(Place(n: 1, r: run, j: nil, b: true))); show("h9", "none", h9)
} }
