// library
protocol P { var count: Int { get set }; func run() -> Int; mutating func grow() }
extension P { func extra() -> Int { return run() } }
struct S: P { var count: Int; func run() -> Int { return count }; mutating func grow() {} }
func gen<T: P>(_ x: T) -> Int { return x.run() }
func ex(_ x: any P) -> Int { return x.run() }
func exRead(_ x: any P) -> Int { return x.count }
func exWrite(_ x: inout any P, _ v: Int) { x.count = v }
func id<T>(_ x: T) -> T { return x }
func useId(_ a: Int) -> Int { return id(a) }
func useExtra(_ s: S) -> Int { return s.extra() }
