struct Cart {
    var names: [String]
    var price = 3
    mutating func total() async -> Int {
        async let sum = names.count * price
        async let first = names.first ?? "none"
        let all = await sum + (await first).count
        price += 1
        return all
    }
}
func twice(_ n: inout Int) async -> Int {
    async let a = n + 1
    async let b = slow(n)
    let both = await a + b
    n = both
    return both
}
func slow(_ n: Int) async -> Int { await Task.yield(); return n * 10 }
func left(_ s: inout String) async -> Int {
    async let unread = slow(s.count)
    _ = 0
    return s.count
}
func work() async -> [String] {
    var cart = Cart(names: ["ab", "c", "def"]), n = 2, s = "four"
    let first = await cart.total(), second = await cart.total()
    let t = await twice(&n), l = await left(&s)
    return ["\(first) \(second) \(cart.price)", "\(t) \(n)", "\(l) \(s)"]
}
