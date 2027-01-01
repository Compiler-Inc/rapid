// The source of convert.tt, for the names of the stock compiler.
class B {}
class D: B {}
struct Big { var a, b, c, d, e: Int }
func toOpt(_ f: @escaping (Int) -> Int) -> (Int) -> Int? { f }
func toAny(_ f: @escaping (Any) -> Int) -> (Int) -> Any { f }
func up(_ f: @escaping (B) -> D) -> (D) -> B { f }
func thr(_ f: @escaping (Int) -> Int) -> (Int) throws -> Int { f }
func asy(_ f: @escaping (Int) -> Int) -> (Int) async -> Int { f }
func opt(_ f: ((Int) -> Int)?) -> ((Int) -> Int?)? { f }
func same<T>(_ x: T) -> T { x }
func store(_ f: @escaping (Int, D) -> Big) -> (Int, D) -> Big { same(f) }
func tup(_ f: @escaping ((Int, D)) -> (Int, D)) -> ((Int, D)) -> (Int, D) { same(f) }
func wae(_ f: (Int) -> Int, _ n: Int) -> Int { withoutActuallyEscaping(f) { g in g(n) } }
func waet(_ f: (Int) throws -> Int, _ n: Int) throws -> Int { try withoutActuallyEscaping(f) { g in try g(n) } }
func kept(_ f: @escaping (Int) -> Int) -> (Int) throws -> Int { let g = f; return g }
func nx(_ f: (Int) throws -> Int?) -> Int { 0 }
func nn(_ f: (Int) -> Int) -> Int { nx(f) }
func mapped<A, R>(_ f: (A) -> R) {}
func closures(_ n: Int, _ d: D) { mapped { (a: Int) -> Int in n }; mapped { (a: D) -> D in _ = d; return a } }
