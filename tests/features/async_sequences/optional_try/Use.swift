struct E: Error {}
func rough(_ n: Int) -> AsyncThrowingStream<Int, Error> {
    AsyncThrowingStream { c in
        for i in 0..<n { c.yield(i) }
        c.finish(throwing: E())
    }
}
func quiet(_ n: Int) async -> Int? {
    try? await rough(n).reduce(0, +)
}
func first(_ n: Int) async -> Int? {
    try? await rough(n).first { $0 > 1 }
}
func inClosure(_ n: Int) async -> Result<Int, Error> {
    let t = Task {
        var k = 0
        for try await v in rough(n) { k += v; if k > 5 { return k } }
        return k
    }
    return await t.result
}
