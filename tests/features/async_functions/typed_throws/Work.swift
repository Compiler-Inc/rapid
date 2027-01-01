enum Fail: Error, Equatable { case low(Int), text(String) }
func half(_ i: Int) async throws(Fail) -> Int { if i < 0 { throw .low(i) }; await Task.yield(); if i % 2 == 1 { throw .text("odd \(i)") }; return i / 2 }
func pass<E: Error>(_ f: () async throws(E) -> Int) async throws(E) -> Int { try await f() + 1 }
actor Half { let p = Probe(0); func of(_ i: Int) async throws(Fail) -> Int { try await half(i) } }
func run(_ rounds: Int) async -> String {
    var bad = 0
    let h = Half()
    for r in 0..<rounds {
        do throws(Fail) { let v = try await h.of(r - 2); if v != (r - 2) / 2 { bad += 1 } }
        catch { switch error { case .low(let i): if i != r - 2 { bad += 1 }; case .text(let s): if s != "odd \(r - 2)" { bad += 1 } } }
        do { _ = try await pass { () async throws(Fail) -> Int in try await half(-5) }; bad += 1 } catch { if error != .low(-5) { bad += 1 } }
    }
    return "bad \(bad)"
}
