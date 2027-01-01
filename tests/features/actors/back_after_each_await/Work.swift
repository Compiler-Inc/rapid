struct Oh: Error {}
@concurrent func off(_ i: Int) async throws -> Int { if i < 0 { throw Oh() }; await Task.yield(); return i }
actor Other { func hi(_ i: Int) -> Int { i }; func fail() throws { throw Oh() } }
actor Mine {
    private var inside = 0, most = 0, n = 0
    let other = Other()
    private func critical() { inside += 1; most = max(most, inside); n += 1; inside -= 1 }
    func go() async -> Int {
        preconditionIsolated(); critical()
        _ = try? await off(1); preconditionIsolated(); critical()
        do { _ = try await off(-1) } catch { preconditionIsolated(); critical() }
        _ = await other.hi(3); preconditionIsolated(); critical()
        do { try await other.fail() } catch { preconditionIsolated(); critical() }
        async let x = off(5)
        async let y = other.hi(6)
        let z = await y; preconditionIsolated(); critical()
        let w = (try? await x) ?? 0; preconditionIsolated(); critical()
        let t = Task { self.critical(); self.preconditionIsolated(); return 1 }
        let v = await t.value; preconditionIsolated(); critical()
        await MainActor.run { }; preconditionIsolated(); critical()
        return z + w + v
    }
    var state: (Int, Int) { (n, most) }
}
func run(_ rounds: Int) async -> String {
    var bad = 0
    for _ in 0..<rounds {
        let m = Mine()
        await withTaskGroup(of: Int.self) { g in
            for _ in 0..<10 { g.addTask { await m.go() } }
            while let r = await g.next() { if r != 12 { bad += 1 } }
        }
        let s = await m.state
        if s.0 != 100 || s.1 != 1 { bad += 1 }
    }
    return "bad \(bad)"
}
