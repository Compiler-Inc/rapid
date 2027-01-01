func squares(_ count: Int) -> [Int] {
    return collect(count) { $0 * $0 }
}

func limited(_ count: Int, _ limit: Int) throws -> [Int] {
    return try collect(count) { i in
        if i == limit { throw StopError(at: i * 10) }
        return i - 100
    }
}

func runs(failingAt n: Int) -> String {
    var calls = 0
    do {
        try twice {
            calls += 1
            if calls == n { throw StopError(at: n) }
        }
        return "finished \(calls)"
    } catch let stop as StopError {
        return "stopped at \(stop.at) after \(calls)"
    } catch {
        return "unexpected"
    }
}

func total(_ texts: [String]) throws -> Int {
    return try texts.map { text in
        guard let n = Int(text) else { throw StopError(at: text.count) }
        return n
    }.reduce(0, +)
}
