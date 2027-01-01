struct Big: Sendable { var a = 1, b = 2, c = 3, d = 4, e = 5; var s = "text"; var p: Probe }
struct Oops: Error, Equatable { let n: Int }
func one(_ i: Int) async throws -> Int { if i % 3 == 0 { throw Oops(n: i) }; await Task.yield(); return i }
func run(_ rounds: Int) async -> String {
    var bad = 0, threw = 0
    for r in 0..<rounds {
        let a = Task { r * 2 }
        let b = Task { () -> Big in await Task.yield(); return Big(a: r, p: Probe(r)) }
        let c = Task { try await one(r) }
        let d = Task.detached { "s\(r)" }
        let e = Task { }
        await e.value
        let v = await a.value, w = await a.result
        if v != r * 2 || w != .success(r * 2) { bad += 1 }
        let big = await b.value
        if big.a != r || big.e != 5 || big.p.id != r || big.s != "text" { bad += 1 }
        do { if try await c.value != r { bad += 1 } } catch let o as Oops { threw += 1; if o.n != r { bad += 1 } } catch { bad += 1 }
        if await d.value != "s\(r)" { bad += 1 }
    }
    return "bad \(bad) threw \(threw)"
}
