struct Empty {}

enum Node {
    case leaf(Int)
    indirect case empty(Empty)
}

func describe(_ node: Node) -> Int {
    switch node {
    case .leaf(let n): return n
    case .empty: return -1
    }
}

print(MemoryLayout<Node>.size > 0)
print(describe(.leaf(4)))
print(describe(.empty(Empty())))
