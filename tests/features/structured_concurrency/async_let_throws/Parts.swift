struct Low: Error { let n: Int }

func square(_ n: Int) async -> Int {
    await Task.yield()
    return n * n
}

func text(_ n: Int) async throws -> String {
    await Task.yield()
    if n < 0 { throw Low(n: n) }
    return "t\(n)"
}

func plainly(_ n: Int) throws -> Int {
    if n == 0 { throw Low(n: 100) }
    return 60 / n
}
