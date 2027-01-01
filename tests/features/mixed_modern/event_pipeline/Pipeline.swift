func readings(_ items: [Reading]) -> AsyncStream<Reading> {
    return AsyncStream { continuation in
        for item in items {
            continuation.yield(item)
        }
        continuation.finish()
    }
}

func drain(_ stream: AsyncStream<Reading>, into tally: Tally) async -> Double {
    var correction = 1.0
    for await reading in stream {
        switch reading {
        case .amount(let amount, let source):
            await tally.add(amount, from: source)
        case .correction(let factor):
            correction *= factor
            continue
        case .stop:
            return -correction
        }
    }
    return correction
}

func runPipeline(_ items: [Reading], waitingFor target: Int) async -> [String] {
    let tally = Tally()
    async let signal = tally.reached(target)
    async let correction = drain(readings(items), into: tally)
    let parts = await (signal, correction)
    return await tally.lines() + ["signal \(parts.0)", "correction \(parts.1)"]
}
