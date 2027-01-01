// Function types stored where the language knows only `T`.
struct Bad: Error {}
class C {}
struct Box<T> { var v: T; func get() -> T { v } }
func e1(_ f: @escaping (Int) throws(Bad) -> C) -> Box<(Int) throws(Bad) -> C> { Box(v: f) }
func e2(_ f: @escaping @Sendable (Int) async throws -> C) -> Box<@Sendable (Int) async throws -> C> { Box(v: f) }
func e3(_ f: @escaping @MainActor (Int) -> Int) -> Box<@MainActor (Int) -> Int> { Box(v: f) }
func e4(_ f: @escaping (__owned C, consuming String) -> Int) -> Box<(__owned C, consuming String) -> Int> { Box(v: f) }
func e5(_ f: @escaping @convention(block) (Int) -> Int) -> Box<@convention(block) (Int) -> Int> { Box(v: f) }
func e6(_ f: @escaping (Int) async -> sending C) -> Box<(Int) async -> sending C> { Box(v: f) }
func e7(_ f: @escaping (sending C) -> Void) -> Box<(sending C) -> Void> { Box(v: f) }
func e8(_ f: @escaping (@autoclosure () -> Int) -> Void) -> Box<(@autoclosure () -> Int) -> Void> { Box(v: f) }
func e9(_ f: @escaping @isolated(any) (Int) async -> Int) -> Box<@isolated(any) (Int) async -> Int> { Box(v: f) }
func f1(_ f: nonisolated(nonsending) @escaping (Int) async -> Int) -> Box<nonisolated(nonsending) (Int) async -> Int> { Box(v: f) }
func f2(_ f: @escaping (isolated (any Actor)?) async -> Int) -> Box<(isolated (any Actor)?) async -> Int> { Box(v: f) }
func f3(_ f: @escaping () -> any Error.Type) -> Box<() -> any Error.Type> { Box(v: f) }
func f4(_ f: @escaping ((any Error).Type) -> AnyObject.Type) -> Box<((any Error).Type) -> AnyObject.Type> { Box(v: f) }
func f5<E: Error>(_ f: @escaping () throws(E) -> C) -> Box<() throws(E) -> C> { Box(v: f) }
func withE<T, E: Error>(_ f: () throws(E) -> T) throws(E) -> T { try f() }
func g1() -> (Int) -> Int { withE { { $0 } } }
func g2(_ x: [() -> Int]) -> [Int] { x.map { $0() } }
func g3(_ x: (Int) -> Int) -> Int { withoutActuallyEscaping(x) { $0(1) } }
func g4(_ x: () -> Int) -> Int { withE { x() } }
func g5(_ x: [any Error]) -> [any Error.Type] { x.map { type(of: $0) } }
func g6(_ x: [(Int) -> Int]) -> [((Int) -> Int)?] { x.map { $0 } }
