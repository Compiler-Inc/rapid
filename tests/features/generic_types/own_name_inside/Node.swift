class Node<Key> {
    let key: Key
    var next: Node?
    init(_ key: Key) { self.key = key }
    func push(_ key: Key) -> Node { let first = Node(key); first.next = self; return first }
}
final class Named<Key>: Node<Key> { func count() -> Node<Int> { let plain = Node(3); return plain } }
enum Tree<Leaf> { case leaf(Leaf); indirect case pair(Tree, Tree)
    init(_ leaf: Leaf) { self = .leaf(leaf) }
    func twice(_ leaf: Leaf) -> Tree { let other = Tree(leaf); return .pair(self, other) }
    var size: Int { switch self { case .leaf: 1; case .pair(let a, let b): a.size + b.size } } }
func even(_ numbers: Set<Int>) -> [Int] { numbers.filter { $0 % 2 == 0 }.sorted() }
func long(_ words: Set<String>) -> [String] { words.filter { $0.count > 1 }.sorted() }
