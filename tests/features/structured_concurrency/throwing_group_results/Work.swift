struct Boom: Error { let p: Probe }
func child(_ i: Int) async throws -> Probe {
    if i == 7 { throw Boom(p: Probe(i)) }
    while !Task.isCancelled { await Task.yield() }
    try Task.checkCancellation()
    return Probe(i)
}
func run(_ rounds: Int) async -> String {
    var bad = 0, booms = 0
    for _ in 0..<rounds {
        do {
            let n = try await withThrowingTaskGroup(of: Probe.self) { g in
                for i in 0..<12 { g.addTask { try await child(i) } }
                var n = 0
                for try await p in g { n += p.id }
                return n
            }
            bad += n + 1
        } catch let b as Boom { booms += 1; if b.p.id != 7 { bad += 1 } } catch { bad += 1 }
        let results = await withThrowingTaskGroup(of: Int.self) { g -> Int in
            for i in 0..<9 { g.addTask { if i % 2 == 0 { throw Boom(p: Probe(i)) }; return i } }
            var ok = 0, failed = 0
            while let r = await g.nextResult() { switch r { case .success: ok += 1; case .failure: failed += 1 } }
            return ok * 10 + failed
        }
        if results != 45 { bad += 1 }
        let waited = await withThrowingTaskGroup(of: Void.self) { g -> Bool in
            for i in 0..<5 { g.addTask { if i == 2 { throw Boom(p: Probe(2)) } } }
            do { try await g.waitForAll(); return false } catch { return error is Boom }
        }
        if !waited { bad += 1 }
    }
    return "bad \(bad) booms \(booms == rounds)"
}
