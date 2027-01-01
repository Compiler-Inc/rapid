import Foundation
@MainActor final class Model {
    var n = 0
    let p = Probe(0)
    func bump() { MainActor.preconditionIsolated(); n += 1 }
    nonisolated func later() { Task { @MainActor in self.bump() } }
    nonisolated func queued() { DispatchQueue.main.async { MainActor.assumeIsolated { self.bump() } } }
}
func isMain() -> Bool { Thread.isMainThread }
@concurrent func off() async -> Bool { isMain() }
@MainActor func round(_ m: Model) async -> Bool {
    let before = isMain()
    let there = await off()
    let after = isMain()
    return before && !there && after
}
func run(_ rounds: Int) async -> String {
    var bad = 0
    let m = await Model()
    for _ in 0..<rounds {
        await withTaskGroup(of: Void.self) { g in
            for _ in 0..<10 { g.addTask { await m.bump(); await MainActor.run { m.bump() }; m.later(); m.queued() } }
        }
        if await !round(m) { bad += 1 }
    }
    for _ in 0..<2000 { if await m.n == rounds * 40 { break }; try? await Task.sleep(nanoseconds: 1_000_000) }
    return await "bad \(bad) \(m.n == rounds * 40)"
}
