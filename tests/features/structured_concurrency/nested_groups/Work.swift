func tree(_ depth: Int) async -> Int {
    if depth == 0 { return Probe(1).id }
    return await withTaskGroup(of: Int.self) { g in
        for _ in 0..<3 { g.addTask { await tree(depth - 1) } }
        async let extra = tree(depth - 1)
        var s = 0
        for await v in g { s += v }
        return await s + extra
    }
}
func run(_ rounds: Int) async -> String {
    var bad = 0
    for _ in 0..<rounds { if await tree(4) != 256 { bad += 1 } }
    return "bad \(bad)"
}
