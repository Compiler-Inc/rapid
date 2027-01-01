// library
func d(_ a: Int, b: Int = 4) -> Int { return a }
func v(_ xs: Int...) -> Int { return xs[0] }
func lazily(_ a: Bool, _ b: Bool) -> Bool { return a && b }
func change(_ x: inout Int) { x += x }
struct S { var n: Int }
func useDefault() -> Int { return d(7) }
func useMany(_ a: Int) -> Int { return v(a, a) }
func useNone() -> Int { return v() }
func useInout(_ s: inout S) { change(&s.n) }
func apply(_ f: (Int) throws -> Int, _ a: Int) throws -> Int { return try f(a) }
