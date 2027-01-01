@MainActor var closed = 0
@available(macOS 15.4, iOS 18.4, *)
@MainActor final class Window {
    let p = Probe(0)
    var n = 1
    isolated deinit { MainActor.assertIsolated(); closed += n }
}
@available(macOS 15.4, iOS 18.4, *)
actor Session {
    let p = Probe(1)
    var log: [Int] = []
    func add(_ i: Int) { log.append(i) }
    isolated deinit { self.assertIsolated(); log.removeAll() }
}
func run(_ rounds: Int) async -> String {
    guard #available(macOS 15.4, iOS 18.4, *) else { return "" }
    for _ in 0..<rounds {
        await withTaskGroup(of: Void.self) { g in
            for i in 0..<20 { g.addTask {
                let w = await Window(); _ = w
                let s = Session(); await s.add(i)
            } }
        }
    }
    for _ in 0..<2000 { if await closed == rounds * 20 { break }; try? await Task.sleep(nanoseconds: 1_000_000) }
    return await "closed \(closed / max(rounds, 1))"
}
