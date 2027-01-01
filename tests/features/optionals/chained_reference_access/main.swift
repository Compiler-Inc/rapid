final class Node {
    var next: Node?
    var value = 0
}

func detach(_ node: Node) -> Int {
    node.next = nil
    return 12
}

let root = Node(), leaf = Node()
root.next = Node()
root.next?.next = leaf
root.next?.next?.value = detach(root)
print(root.next == nil, leaf.value)
