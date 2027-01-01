enum Out: Error { case o }
func t(_ n: Int) throws -> Int {
    enum E: Error { case small(Int), big; var text: String { switch self { case .small(let k): "s\(k)"; case .big: "b" } } }
    do { if n < 3 { throw E.small(n) }; if n > 9 { throw E.big }; return n } catch let e as E { print(e.text); if case .big = e { throw Out.o }; return -1 }
}
func gen() -> Int { final class Node { var v: Int; var next: Node?; init(_ v: Int) { self.v = v } }; let a = Node(1); a.next = Node(2); a.next?.next = Node(3); var s = 0; var c: Node? = a; while let x = c { s += x.v; c = x.next }; return s }
func act() async -> Int { actor Counter { var n = 0; func up() -> Int { n += 1; return n } }; let c = Counter(); _ = await c.up(); return await c.up() }
