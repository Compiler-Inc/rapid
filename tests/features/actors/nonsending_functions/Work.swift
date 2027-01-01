final class Plain { var n = 0; var p: Probe? = Probe(3) }
nonisolated(nonsending) func stays(_ k: Plain) async { k.n += 1; await Task.yield(); k.n += 1 }
@concurrent func leaves(_ i: Int) async -> Int { await Task.yield(); return i + 1 }
actor Owner {
    let k = Plain()
    func go() async -> Int { await stays(k); k.n += await leaves(1); preconditionIsolated(); return k.n }
}
func run(_ rounds: Int) async -> String {
    var bad = 0
    for _ in 0..<rounds {
        let o = Owner()
        if await o.go() != 4 { bad += 1 }
        let k = Plain()
        await stays(k)
        if k.n != 2 { bad += 1 }
    }
    return "bad \(bad)"
}
