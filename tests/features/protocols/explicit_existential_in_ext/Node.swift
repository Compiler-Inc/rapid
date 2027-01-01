protocol Node {
    var kids: [any Node] { get }
}

extension Node {
    func collect() -> [any Node] {
        var out = [any Node]()
        for k in kids { out.append(k) }
        return out
    }
}

struct Leaf: Node {
    var kids: [any Node] { [] }
}

struct Branch: Node {
    var kids: [any Node]
}
