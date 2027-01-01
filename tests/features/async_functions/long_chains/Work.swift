func one(_ i: Int) async -> Int { i & 1 }
func maybe(_ i: Int) async throws -> Int { if i % 1000 == 999 { throw CancellationError() }; return 1 }
func down(_ n: Int) async -> Int { n == 0 ? 0 : await down(n - 1) + 1 }
protocol Step: Sendable { func step(_ i: Int) async -> Int }
struct Add: Step { func step(_ i: Int) async -> Int { i + 1 } }
actor Cell { var n = 0; func add() { n += 1 } }
@MainActor func onMain(_ i: Int) -> Int { i }
func run(_ rounds: Int) async -> String {
    var s = 0, thrown = 0
    for i in 0..<30000 { s += await one(i) }
    for i in 0..<10000 { do { s += try await maybe(i) } catch { thrown += 1 } }
    let d = await down(20_000)
    let a: any Step = Add()
    var k = 0
    for _ in 0..<20000 { k = await a.step(k) }
    let c = Cell()
    for _ in 0..<5000 { await c.add() }
    let f: @Sendable (Int) async -> Int = { $0 + 1 }
    var m = 0
    for _ in 0..<20000 { m = await f(m) }
    var q = 0
    for i in 0..<200 { q += await onMain(i) }
    for i in 0..<2000 { async let x = one(i); q += await x }
    return "\(s) \(thrown) \(d) \(k) \(await c.n) \(m) \(q)"
}
