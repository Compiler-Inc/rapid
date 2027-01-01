func slow(_ x: Int) async -> Int {
    await Task.yield()
    return x * 2
}

func fails(_ x: Int) async throws -> Int {
    if x > 2 { throw CancellationError() }
    return x
}

func pair() async -> Int {
    async let a = slow(1)
    async let b = slow(2)
    return await a + b
}

func checked(_ x: Int) async -> String {
    async let value = fails(x)
    do {
        return "\(try await value)"
    } catch {
        return "failed"
    }
}
