// library
struct S { var u: Int!; var p: (Int, Int); var list: [Int] }
actor Counter { var n: Int; init(_ x: Int) { n = x } }
func element(_ s: inout S) { s.p.0 = 1 }
func add(_ s: inout S) { s.list[0] += 1 }
func forced(_ s: S) -> Int { return s.u }
func kept(_ s: S) -> Int? { return s.u }
func chainCall(_ s: S?) -> Int? { return s?.list[0] }
func pointer(_ x: inout Int) { take(&x) }
func take(_ p: UnsafeMutablePointer<Int>) {}
func ask(_ c: Counter) async -> Int { return await c.n }
func quiet(_ f: () throws -> Int) -> Int? { return try? f() }
func sure(_ f: () throws -> Int) -> Int { return try! f() }
func parens(_ a: Int) -> Int { return (a) }
func name() -> String { return #function }
