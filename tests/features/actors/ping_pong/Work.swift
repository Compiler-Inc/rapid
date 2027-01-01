actor Ping {
    var hits = 0
    func ping(_ other: Pong, _ n: Int) async -> Int {
        hits += 1
        return n == 0 ? hits : await other.pong(self, n - 1)
    }
}
actor Pong {
    var hits = 0
    func pong(_ other: Ping, _ n: Int) async -> Int {
        hits += 1
        return n == 0 ? hits : await other.ping(self, n - 1)
    }
}
func run(_ rounds: Int) async -> String {
    var bad = 0
    for _ in 0..<rounds {
        let a = Ping(), b = Pong()
        await withTaskGroup(of: Void.self) { g in for _ in 0..<8 { g.addTask { _ = await a.ping(b, 49) } } }
        let x = await a.hits, y = await b.hits
        if x != 200 || y != 200 { bad += 1 }
    }
    return "bad \(bad)"
}
