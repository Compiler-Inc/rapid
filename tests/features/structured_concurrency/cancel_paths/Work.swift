struct Stop: Error {}
func spin(_ p: Probe) async -> Int { while !Task.isCancelled { await Task.yield() }; return p.id }
func strict(_ p: Probe) async throws -> Int { while true { try Task.checkCancellation(); await Task.yield() } }
func run(_ rounds: Int) async -> String {
    var bad = 0
    for r in 0..<rounds {
        let t = Task { await spin(Probe(r)) }, u = Task { try await strict(Probe(r)) }
        if r % 2 == 0 { await Task.yield() }
        t.cancel(); u.cancel()
        if await t.value != r || !t.isCancelled { bad += 1 }
        do { _ = try await u.value; bad += 1 } catch { if !(error is CancellationError) { bad += 1 } }
        let n = await withTaskGroup(of: Int.self) { g -> Int in
            for i in 0..<6 { g.addTask { await spin(Probe(i)) } }
            g.cancelAll()
            let more = g.addTaskUnlessCancelled { 100 }
            var s = more ? 1000 : 0
            while let v = await g.next() { s += v }
            return s
        }
        if n != 15 { bad += 1 }
        do {
            _ = try await withThrowingTaskGroup(of: Int.self) { g -> Int in
                for i in 0..<6 { g.addTask { if i == 3 { throw Stop() }; return try await strict(Probe(i)) } }
                var s = 0
                while let v = try await g.next() { s += v }
                return s
            }
            bad += 1
        } catch { if !(error is Stop) && !(error is CancellationError) { bad += 1 } }
        let parent = Task { () -> Int in
            async let a = spin(Probe(1))
            async let b = spin(Probe(2))
            return await a + b
        }
        parent.cancel()
        if await parent.value != 3 { bad += 1 }
    }
    return "bad \(bad)"
}
