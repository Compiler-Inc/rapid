final class Node { let id: Int; var next: Node?;
init(id: Int, next: Node?) { self.id = id; self.next = next }
deinit { let gone = id; print("bye", gone) }
func count() -> Int { var n = 1; var at = next; while let node = at { n += 1; at = node.next }; return n } }
@main struct M { static func main() { let a = Node(id: 1, next: Node(id: 2, next: nil)); print(a.count()) } }
