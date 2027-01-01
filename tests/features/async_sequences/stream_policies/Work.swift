func run(_ rounds: Int) async -> String {
    var bad = 0
    for r in 0..<rounds {
        let s = AsyncStream<Probe> { c in
            let t = Task { for i in 0..<30 { c.yield(Probe(i)); if i % 7 == 0 { await Task.yield() } }; c.finish() }
            c.onTermination = { _ in t.cancel() }
        }
        var sum = 0
        for await p in s { sum += p.id }
        if sum != 435 { bad += 1 }
        let (out, c) = AsyncStream.makeStream(of: Int.self, bufferingPolicy: .bufferingNewest(3))
        for i in 0..<10 { c.yield(i) }
        c.finish()
        var kept: [Int] = []
        for await i in out { kept.append(i) }
        if kept != [7, 8, 9] { bad += 1 }
        _ = r
    }
    return "bad \(bad)"
}
