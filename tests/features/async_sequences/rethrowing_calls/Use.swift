func sum(_ v: [Int], _ k: Int) async -> Int? { try? await Steps(values: v, failsAt: k).reduce(0, +) }
func calm(_ n: Int) async -> Int { await Calm(left: n).reduce(0, +) }
func calmOdd(_ n: Int) async -> Int { await count(Calm(left: n)) { $0 % 2 == 1 } }
func big(_ v: [Int], _ k: Int) async -> String {
    do {
        let n = try await count(Steps(values: v, failsAt: k)) { $0 > 2 }
        let has = try await Steps(values: v, failsAt: k).contains(3)
        return "\(n) \(has)"
    } catch let l as Late {
        return "late \(l.at)"
    } catch {
        return "?"
    }
}
func passed<S: AsyncSequence>(_ s: S) async throws -> [S.Element] where S.Element: Comparable {
    guard let low = try await s.min(), let high = try await s.max() else { return [] }
    return [low, high]
}
func task(_ v: [Int], _ k: Int) async -> String {
    let t = Task { try await Steps(values: v, failsAt: k).reduce(1, *) }
    switch await t.result {
    case .success(let n): return "ok \(n)"
    case .failure(let e): return "failed \(e)"
    }
}
func throwing(_ n: Int) async throws -> Int {
    try await Calm(left: n).reduce(0) { a, b in
        if b == 3 { throw Late(at: b) }
        return a + b
    }
}
