func assemble(base: Double) async -> String {
    async let wheel = loadPart("wheel", mass: base + 0.5, count: 4)
    async let frame = loadPart("frame", mass: base * 10, count: 1)
    let own = 3
    let parts = await [frame, wheel]
    var mass = 0.0
    var names = ""
    for part in parts {
        mass += part.mass * Double(part.count)
        names += part.name + ";"
    }
    return "\(names) \(mass) \(own)"
}

func codes(_ first: Int, _ second: Int) async throws -> [Int] {
    async let a = loadCode(first)
    async let b = loadCode(second)
    async let c = 40 + 2
    return try await [a, b, c]
}
