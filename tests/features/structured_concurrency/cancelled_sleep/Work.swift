func nap(_ p: Probe) async -> String {
    do { try await Task.sleep(for: .seconds(100)); return "slept" }
    catch is CancellationError { return "cancelled" }
    catch { return "other" }
}
func check(_ n: Int) async throws -> Int {
    var i = 0
    while true { try Task.checkCancellation(); i += 1; await Task.yield(); if i > n { return i } }
}
func run(_ rounds: Int) async -> String {
    var bad = 0
    for r in 0..<rounds {
        let ts = (0..<20).map { i in Task { await nap(Probe(i)) } }
        if r % 2 == 0 { await Task.yield() }
        for t in ts { t.cancel() }
        for t in ts { if await t.value != "cancelled" { bad += 1 } }
        let c = Task { try await check(1_000_000_000) }
        c.cancel()
        do { _ = try await c.value; bad += 1 } catch { if !(error is CancellationError) { bad += 1 } }
        if (try? await check(3)) != 4 { bad += 1 }
        try? await Task.sleep(nanoseconds: 1000)
    }
    return "bad \(bad)"
}
