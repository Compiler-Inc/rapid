protocol Source: Sendable { var name: String { get async }; func load(_ i: Int) async throws -> Probe; subscript(_ i: Int) -> Int { get async } }
struct Gone: Error {}
class Base: Source, @unchecked Sendable {
    let p = Probe(-1)
    var name: String { get async { await Task.yield(); return "base" } }
    func load(_ i: Int) async throws -> Probe { await Task.yield(); if i == 3 { throw Gone() }; return Probe(i) }
    subscript(_ i: Int) -> Int { get async { await Task.yield(); return i } }
}
final class Derived: Base, @unchecked Sendable {
    override var name: String { get async { await "derived " + super.name } }
    override func load(_ i: Int) async throws -> Probe { let q = try await super.load(i); return Probe(q.id * 2) }
}
func drain<S: Source>(_ s: S) async -> Int { var t = 0; for i in 0..<6 { if let p = try? await s.load(i) { t += p.id } else { t += 100 } }; return await t + s[5] }
func run(_ rounds: Int) async -> String {
    var bad = 0
    for _ in 0..<rounds {
        let all: [any Source] = [Base(), Derived()]
        let r = await withTaskGroup(of: Int.self) { g -> Int in
            for s in all { for _ in 0..<5 { g.addTask { await drain(s) } } }
            var t = 0
            while let v = await g.next() { t += v }
            return t
        }
        if r != 1230 { bad += 1 }
        let x = await all[1].name, y = await all[0].name
        if x != "derived base" || y != "base" { bad += 1 }
    }
    return "bad \(bad)"
}
