final class Lamp { let name: String; init(_ name: String) { self.name = name }; deinit { print("\(name) off") } }
struct Pair { var left: Lamp?; var word: String?; var isEmpty: Bool { word == nil }; mutating func drain() -> Bool { left = nil; return true }; func plain() -> Bool { word == nil } }
func say(_ a: Bool, _ b: Bool, _ s: Int) { print("said", s) }
func local() { var pair = Pair(left: Lamp("l1"), word: nil); say(pair.isEmpty, pair.drain(), 1); var q = Pair(left: Lamp("l2"), word: nil); say(q.plain(), q.drain(), 2) }
nonisolated(unsafe) var g = Pair(left: Lamp("g1"), word: nil)
func global() { say(g.isEmpty, g.drain(), 3); g.left = Lamp("g2"); say(g.plain(), g.drain(), 4) }
final class Box { var p = Pair(left: Lamp("b1"), word: nil) }
func boxed() { let b = Box(); say(b.p.isEmpty, b.p.drain(), 5); b.p.left = Lamp("b2"); say(b.p.plain(), b.p.drain(), 6) }
