final class Node {
    unowned var parent: Node?
    weak var peer: Node?
    var root: Node { parent! }
    var neighbor: Node { peer! }
}
let root = Node()
let leaf = Node()
leaf.parent = root
leaf.peer = root
print(leaf.root === root, leaf.neighbor === root)
func replace(_ node: inout Node, with value: Node) { node = value }
replace(&leaf.peer!, with: leaf)
print(leaf.neighbor === leaf)
