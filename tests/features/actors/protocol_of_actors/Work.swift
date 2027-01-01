protocol Account: Actor {
    var balance: Int { get }
    func change(_ by: Int) async
    func close() -> Int
}
extension Account { func twice(_ by: Int) async { await change(by); await change(by) } }
actor Plain: Account {
    var balance = 0
    func change(_ by: Int) { balance += by }
    func close() -> Int { defer { balance = 0 }; return balance }
}
actor Slow: Account {
    var balance = 0
    let p = Probe(1)
    func change(_ by: Int) async { await Task.yield(); balance += by }
    func close() -> Int { balance }
}
func use<A: Account>(_ a: A) async -> Int { await a.twice(3); return await a.balance }
func run(_ rounds: Int) async -> String {
    var bad = 0
    for _ in 0..<rounds {
        let all: [any Account] = [Plain(), Slow(), Plain()]
        await withTaskGroup(of: Void.self) { g in
            for a in all { for _ in 0..<10 { g.addTask { await a.change(2) } } }
        }
        for a in all { if await a.balance != 20 { bad += 1 }; if await use(a) != 26 { bad += 1 }; if await a.close() != 26 { bad += 1 } }
    }
    return "bad \(bad)"
}
