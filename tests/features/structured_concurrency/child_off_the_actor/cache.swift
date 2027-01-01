actor Cache {
    var hits = 0
    let name = "cache"
    func fetch(_ k: String) -> String { hits += 1; return k + "!" }
    func both() async -> Int {
        async let a = fetch("x")
        async let b = fetch("y")
        async let c = hits
        _ = await (a, b)
        let n = await c
        return n >= 0 ? hits : -1
    }
    func to(_ s: Screen) async -> Int {
        async let a = s.load(1)
        async let b = s.count
        let v = await (a, b)
        return v.0 > 0 && v.1 >= 0 ? 1 : 0
    }
}
