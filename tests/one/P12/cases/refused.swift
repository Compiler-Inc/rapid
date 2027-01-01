// library
struct S { var n: Int }
func unknown(_ s: S) -> Int { return s.n }
func gap(_ s: S) -> Int { return 1 }
func fine(_ a: Int) -> Int { return a }
let (left, right): (Int, Int) = (2, 3)
func soft(_ s: S) -> S? { return s as? S }
protocol Q { }
func show<T: Q>(_ x: T) { }
func opened(_ x: any Q) { }
func packs<each T>(_ x: repeat each T) { }
func usePack(_ a: Int) { packs(a) }
struct K { static let a: Int = 1 }
func path() -> KeyPath<K.Type, Int> { return \K.Type.a }
