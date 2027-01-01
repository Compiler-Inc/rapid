// library
class Node {
  weak var up: Node?
  unowned var root: Node
  var next: Node?
  var name: Int { get { return 1 } set { log(newValue) } }
  var seen: Int = 0 { didSet { log(seen) } }
  init(_ r: Node) { root = r }
  func run() {}
  func log(_ x: Int) {}
}
struct Table {
  static var size: Int { return 8 }
  var rows: [Int]
  subscript(row: Int, by step: Int = 2) -> Int { get { return rows[row] } nonmutating set { } }
}
func weakRead(_ n: Node) -> Node? { return n.up }
func weakWrite(_ n: Node, _ m: Node) { n.up = m }
func unownedRead(_ n: Node) -> Node { return n.root }
func unownedWrite(_ n: Node, _ m: Node) { n.root = m }
func chain(_ n: Node?) { n?.next?.run() }
func forcedCall(_ n: Node) { n.next!.run() }
func setter(_ n: Node) { n.name = 5 }
func observed(_ n: Node) { n.seen += 5 }
func size() -> Int { return Table.size }
func withDefault(_ t: Table) -> Int { return t[3] }
func setThrough(_ t: Table) { t[3, by: 4] = 5 }
func local(_ a: Int) -> Int { let b: Int = a; var c: Int; c = b; return c }
func pairs(_ a: Int) -> (Int, x: Int) { return (a, x: a) }
func isSame(_ a: Node) -> Bool { return a is Node }
func lift(_ x: Int) -> Any { return x as Any }
func wrapped(_ x: Int) -> Int? { return x as Int? }
func pick(_ f: Bool, _ a: Node, _ b: Node) -> Node { return f ? a : b }
func twice(_ x: Int) -> Int { return x + x }
func nothing(_ x: Int) { _ = (x, x) }
