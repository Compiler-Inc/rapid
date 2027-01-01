func ticks(_ n: Int) async -> [Int] {
    var out: [Int] = []
    for await t in Ticker(n) { out.append(t) }
    return out
}
func early(_ n: Int) async -> Int {
    for await t in Ticker(n) where t < 3 { return t }
    return -1
}
