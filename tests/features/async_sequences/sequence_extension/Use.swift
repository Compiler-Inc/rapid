struct Stop: Error { let at: Int }

func words(_ list: [String]) -> AsyncStream<String> {
    AsyncStream { c in
        for w in list { c.yield(w) }
        c.finish()
    }
}
func failing(_ n: Int) -> AsyncThrowingStream<Int, any Error> {
    AsyncThrowingStream { c in
        for i in 0..<n { c.yield(i) }
        c.finish(throwing: Stop(at: n))
    }
}
func shout(_ list: [String]) async -> String {
    var s = ""
    await words(list).forEach { s += $0.uppercased() }
    return s
}
func pings(_ n: Int) async -> Int {
    let stream = AsyncStream<Void> { c in
        for _ in 0..<n { c.yield(()) }
        c.finish()
    }
    var seen = 0
    for await () in stream { seen += 1 }
    return seen
}
