struct Tree28<T> { var v: T; var kids: [Tree28<T>] }
indirect enum L28<T> { case nilL, cons(T, L28<T>) }
final class N28<T> { var v: T; var peer: N28<T>?; var other: M28<T>?; init(_ v: T) { self.v = v } }
final class M28<T> { var n: N28<T>?; var a: [M28<[T]>] = [] }
struct Al28<A: Collection> { var c: A; var i: A.Index; var e: A.Element? }
enum Ei28<A, B> { case l(A), r(B), n }
struct Emp28<T> {}
func nest28<T>(_ t: T, _ n: Int) { if n == 0 { print(String(reflecting: T.self), MemoryLayout<T>.size) } else { nest28(Ei28<T, Int>.l(t), n - 1) } }
func runGenericRuntime() {
  let t = Tree28(v: 1, kids: [Tree28(v: 2, kids: [])]); print(t); print(L28<Int>.cons(1, .cons(2, .nilL))); dump(L28.cons("a", .nilL)); let n = N28(1), m = M28<Int>(); n.other = m; print(Mirror(reflecting: n).children.map { "\(type(of: $0.value))" })
  print(Al28(c: [1, 2], i: 0, e: 1)); print(Mirror(reflecting: Al28(c: "ab", i: "ab".startIndex, e: nil)).children.map { "\(type(of: $0.value))" }); nest28(UInt8(1), 4); print([Ei28<Int, String>.l(1), .r("x"), .n]); print(MemoryLayout<Ei28<Int, String>>.size, MemoryLayout<Ei28<Bool, Bool>>.size, MemoryLayout<Emp28<Int>>.size, MemoryLayout<Ei28<Emp28<Int>, ()>?>.size) }
