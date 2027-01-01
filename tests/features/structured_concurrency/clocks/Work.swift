import Dispatch
final class Manual: Clock, @unchecked Sendable {
    struct Instant: InstantProtocol {
        var at: Duration
        func advanced(by d: Duration) -> Instant { Instant(at: at + d) }
        func duration(to o: Instant) -> Duration { o.at - at }
        static func < (a: Instant, b: Instant) -> Bool { a.at < b.at }
    }
    private let q = DispatchQueue(label: "clock")
    private var time = Instant(at: .zero)
    private var waiting: [(Instant, CheckedContinuation<Void, any Error>)] = []
    var now: Instant { q.sync { time } }
    var minimumResolution: Duration { .zero }
    var sleepers: Int { q.sync { waiting.count } }
    func sleep(until deadline: Instant, tolerance: Duration?) async throws {
        try await withCheckedThrowingContinuation { c in q.sync { if deadline <= time { c.resume() } else { waiting.append((deadline, c)) } } }
    }
    func advance(_ d: Duration) {
        q.sync { time = time.advanced(by: d); for w in waiting where w.0 <= time { w.1.resume() }; waiting.removeAll { $0.0 <= time } }
    }
}
func run(_ rounds: Int) async -> String {
    var bad = 0
    let c = Manual()
    for _ in 0..<rounds {
        let ts = (1...5).map { i in Task { try await c.sleep(for: .seconds(i)); return i } }
        while c.sleepers < 5 { await Task.yield() }
        c.advance(.seconds(5))
        var s = 0
        for t in ts { s += (try? await t.value) ?? 100 }
        if s != 15 { bad += 1 }
        let took = await ContinuousClock().measure { try? await Task.sleep(for: .microseconds(200)) }
        if took < .microseconds(200) { bad += 1 }
        try? await Task.sleep(until: .now + .microseconds(50), clock: .suspending)
    }
    return "bad \(bad)"
}
