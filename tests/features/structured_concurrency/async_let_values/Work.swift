struct Late: Error {}
func num(_ i: Int) async -> Int { await Task.yield(); return i }
func text(_ i: Int) async throws -> String { if i < 0 { throw Late() }; return "t\(i)" }
func hang(_ p: Probe) async -> Int { while !Task.isCancelled { await Task.yield() }; return p.id }
func early(_ i: Int) async throws -> Int {
    async let a = num(i)
    async let forgotten = hang(Probe(i))
    async let s = text(i % 4 == 3 ? -1 : i)
    if i % 4 == 0 { return await a }
    let v = try await s
    return await a + v.count
}
func run(_ rounds: Int) async -> String {
    var bad = 0, threw = 0
    for r in 0..<rounds {
        async let x = num(r), y = Probe(r), z = [num(1), num(2)]
        let sum = await x + y.id + z.reduce(0, +) + x
        if sum != 3 * r + 3 { bad += 1 }
        do { let e = try await early(r); if e != (r % 4 == 0 ? r : r + "t\(r)".count) { bad += 1 } } catch { threw += 1 }
        for i in 0..<5 { async let q = num(i); if await q != i { bad += 1 } }
    }
    return "bad \(bad) threw \(threw == (rounds + 0) / 4)"
}
