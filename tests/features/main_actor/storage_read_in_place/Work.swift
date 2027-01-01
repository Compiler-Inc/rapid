@MainActor struct Point: Equatable {
    let x: Int
    var y: Int
    var name: String = "p"
}
@MainActor final class Desk {
    let title = "desk"
    let parts: [String]
    var count = 0
    init(_ parts: [String]) { self.parts = parts }
    func add() -> Int { count += 1; return count }
}
nonisolated func sum(_ p: Point) -> Int { p.x * 10 + p.y }
nonisolated func moved(_ p: Point) -> Point {
    var q = p
    q.y += 5
    q.name += "!"
    return q
}
nonisolated func label(_ d: Desk) -> String { d.title + ":" + d.parts.joined(separator: "-") }
actor Room {
    let number: Int
    init(_ n: Int) { number = n }
    func look(_ d: Desk) async -> String { "\(number) \(d.title) \(d.parts.count) \(await d.add())" }
}
func elsewhere(_ d: Desk, _ p: Point) async -> [String] {
    var out = [label(d), "\(sum(p))", "\(sum(moved(p)))", moved(p).name]
    out.append(await Room(7).look(d))
    out.append("\(await d.count) \(d.parts[0]) \(p.name)")
    return out
}
