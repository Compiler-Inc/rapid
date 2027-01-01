func run(_ rounds: Int) async -> String {
    var bad = 0
    for r in 0..<rounds {
        let (s, c) = AsyncStream.makeStream(of: Probe.self)
        let ended = AsyncStream.makeStream(of: Bool.self)
        c.onTermination = { why in if case .cancelled = why { ended.continuation.yield(true) } else { ended.continuation.yield(false) }; ended.continuation.finish() }
        let reader = Task { var n = 0; for await _ in s { n += 1 }; return n }
        for i in 0..<(r % 6) { c.yield(Probe(i)); await Task.yield() }
        reader.cancel()
        _ = await reader.value
        var why = false
        for await e in ended.stream { why = e }
        if !why { bad += 1 }
        c.yield(Probe(1))
    }
    return "bad \(bad)"
}
