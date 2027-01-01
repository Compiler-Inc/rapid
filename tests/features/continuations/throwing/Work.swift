import Dispatch
struct Lost: Error { let p: Probe }
func fetch(_ i: Int) async throws -> String {
    try await withCheckedThrowingContinuation { c in
        DispatchQueue.global().async { if i % 4 == 0 { c.resume(throwing: Lost(p: Probe(i))) } else { c.resume(with: .success("v\(i)")) } }
    }
}
func run(_ rounds: Int) async -> String {
    var ok = 0, lost = 0
    for _ in 0..<rounds {
        for i in 0..<20 { do { if try await fetch(i) == "v\(i)" { ok += 1 } } catch let l as Lost { if l.p.id == i { lost += 1 } } catch {} }
    }
    return "\(ok / rounds) \(lost / rounds)"
}
