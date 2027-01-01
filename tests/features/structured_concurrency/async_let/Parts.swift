struct Part {
    var name: String
    var mass: Double
    var count: Int8
}

func loadPart(_ name: String, mass: Double, count: Int8) async -> Part {
    for _ in 0..<Int(count) {
        await Task.yield()
    }
    return Part(name: name, mass: mass, count: count)
}

func loadCode(_ seed: Int) async throws -> Int {
    await Task.yield()
    if seed < 0 { throw CodeError(seed: seed) }
    return seed * 13
}

struct CodeError: Error {
    let seed: Int
}
