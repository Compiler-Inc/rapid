let table: [Int: String] = { var t: [Int: String] = [:]; for i in 0..<100 { t[i] = "\(i)" }; return t }()
enum Shared { static let probe = Probe(77); static let list = (0..<50).map { $0 * 2 } }
final class Owner: @unchecked Sendable { let p = Probe(1); weak var other: Owner? }
func run(_ rounds: Int) async -> String {
    var bad = 0
    for r in 0..<rounds {
        let n = await withTaskGroup(of: Int.self) { g -> Int in
            for i in 0..<20 { g.addTask { table[i]!.count + Shared.list[i] + (r >= 0 ? 0 : Shared.probe.id) } }
            var s = 0
            while let v = await g.next() { s += v }
            return s
        }
        if n != 410 { bad += 1 }
        var strong: Owner? = Owner()
        weak let seen = strong
        let ts = (0..<8).map { _ in Task { [weak strong] in await Task.yield(); return strong.map { $0.p.id } ?? 1 } }
        strong = nil
        for t in ts { if await t.value != 1 { bad += 1 } }
        if seen != nil { bad += 1 }
    }
    return "bad \(bad)"
}
