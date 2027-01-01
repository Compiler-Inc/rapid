class B {}; class D: B {}
struct Big { var a, b, c, d, e: Int }
func toOpt(_ f: @escaping (Int) -> Int) -> (Int) -> Int? { f }
func toAny(_ f: @escaping (Any) -> Int) -> (Int) -> Any { f }
func up(_ f: @escaping (B) -> D) -> (D) -> B { f }
func thr(_ f: @escaping (Int) -> Int) -> (Int) throws -> Int { f }
func asy(_ f: @escaping (Int) -> Int) -> (Int) async -> Int { f }
func ma(_ f: @escaping @MainActor (Int) -> Int) -> (Int) async -> Int { f }
func maa(_ f: @escaping @MainActor (Int) async -> Int) -> (Int) async -> Int { f }
func iso(_ f: @escaping @MainActor (Int) -> Int) -> @isolated(any) (Int) async -> Int { f }
func noni(_ f: nonisolated(nonsending) @escaping (Int) async -> Int) -> @concurrent (Int) async -> Int { f }
func noni2(_ f: @concurrent @escaping (Int) async -> Int) -> nonisolated(nonsending) (Int) async -> Int { f }
func ty<E: Error>(_ f: @escaping () throws(E) -> Int) -> () throws -> Int { f }
func opt(_ f: ((Int) -> Int)?) -> ((Int) -> Int?)? { f }
func id<T>(_ x: T) -> T { x }
func store(_ f: @escaping (Int, String) -> Big) -> (Int, String) -> Big { id(f) }
func arr(_ f: @escaping (Int) -> Int) -> [(Int) -> Int] { [f] }
func gg<T>(_ f: @escaping (T) -> Int) -> (T) -> Int { id(f) }
func tup(_ f: @escaping ((Int, String)) -> (Int, String)) -> ((Int, String)) -> (Int, String) { id(f) }
func wae(_ f: (Int) -> Int) -> Int { withoutActuallyEscaping(f) { g in g(1) } }
func waet(_ f: (Int) throws -> Int) throws -> Int { try withoutActuallyEscaping(f) { g in try g(1) } }
func nn(_ f: (Int) -> Int) -> Int { nx(f) }
func nx(_ f: (Int) throws -> Int?) -> Int { 0 }
func fr() -> (Int) -> Int { fr1 }
func fr1(_ x: Int) -> Int { x }
func gr() -> (Int) -> Int { id }
func lab(_ f: @escaping @Sendable (Int) -> Int) -> (Int) -> Int { f }
func snd(_ f: @escaping @Sendable (Int) -> Int) -> @Sendable (Int) -> Int? { f }
