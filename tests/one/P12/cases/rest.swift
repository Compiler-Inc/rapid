// library
@dynamicMemberLookup struct Bag {
  subscript(dynamicMember name: String) -> Int { get { return 1 } nonmutating set { } }
}
func bag(_ b: Bag) -> Int { return b.size }
func bagSet(_ b: Bag, _ v: Int) { b.size = v }
class A {
  var v: Int
  init() throws { v = 1 }
  func same<T>(_ x: T) -> T { return x }
  func me() -> Self { return self }
}
class B: A {
  var up: Int { return super.v }
  override func same<T>(_ x: T) -> T { return super.same(x) }
}
func fails() throws -> A { return try A() }
func myself(_ b: B) -> B { return b.me() }
func later(_ x: Int) async -> Int { return x }
func waits(_ a: Int) async -> Int { return await later(a) }
struct Point { var x: Int; init(x: Int, y: Int = 2) { self.x = x } }
func point(_ a: Int) -> Point { return Point(x: a) }
func table(_ a: Int) -> [Int: Int] { return [a: 2] }
func packs<each T>(_ x: repeat each T) { }
func usePack(_ a: Int, _ b: Bool) { packs(a) }
protocol Q { static var zero: Self { get }; init?(_ x: Int) }
func zero<T: Q>(_ t: T.Type) -> T { return T.zero }
func perhaps<T: Q>(_ t: T.Type, _ a: Int) -> T? { return T(a) }
func nested(_ x: [[Int]], _ i: Int) -> Int { return x[i][i] }
func each(_ x: inout [[Int]], _ i: Int) { x[i][i] = i }
func value(_ f: (Int) -> Int, _ i: Int) -> Int { return f(f(i)) }
func run(_ g: @escaping () -> Int) -> Int { return g() }
func hold(_ f: () -> Int) -> Int { return withoutActuallyEscaping(f, do: run) }
func holdThrows(_ f: () -> Int, _ r: (@escaping () -> Int) throws -> Int) throws -> Int { return try withoutActuallyEscaping(f, do: r) }
