func pair(_ i: Int) async -> (Int, Probe) { await Task.yield(); return (i, Probe(i)) }
func one(_ i: Int) async -> String { await Task.yield(); return "v\(i)" }
func shape(_ k: Int) async -> Int {
    async let (a, b) = pair(k)
    switch k % 4 {
    case 0: return 0
    case 1: return await a
    case 2:
        async let c = one(k)
        if k > 5 { return await c.count }
        return await b.id
    default:
        var s = 0
        for i in 0..<4 {
            async let q = pair(i)
            if i == 1 { continue }
            if i == 3 { break }
            s += await q.1.id
        }
        return await s + a + b.id
    }
}
func generic<T: Sendable>(_ f: @escaping @Sendable () async -> T) async -> [T] { async let x = f(); async let y = f(); return await [x, y] }
func run(_ rounds: Int) async -> String {
    var s = 0
    for r in 0..<rounds { s += await shape(r % 12); s += await generic({ Probe(2) }).reduce(0) { $0 + $1.id } }
    return "\(s)"
}
