struct Tick {
    var number: Int
    var name: String?
    var level: Double
}

func ticks(_ count: Int) -> AsyncStream<Tick> {
    return AsyncStream { continuation in
        for n in 0..<count {
            let name = n % 2 == 0 ? "tick \(n)" : nil
            continuation.yield(Tick(number: n * 9, name: name, level: Double(n) / 8))
        }
        continuation.finish()
    }
}

func echo(_ words: [String]) -> AsyncStream<String> {
    let (stream, continuation) = AsyncStream.makeStream(of: String.self)
    Task {
        for word in words {
            continuation.yield(word)
            await Task.yield()
        }
        continuation.finish()
    }
    return stream
}
