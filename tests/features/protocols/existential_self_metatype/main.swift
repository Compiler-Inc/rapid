protocol Item {}

extension Item {
    func matches<T: Item>(_ type: T.Type) -> Bool {
        self is T
    }
    func matches(_ type: Self.Type) -> Bool {
        true
    }
    func matchesAny(in types: [Item.Type]) -> Bool {
        types.contains { self.matches($0) }
    }
}

protocol SubItem: Item {
    var parent: (any SubItem)? { get }
}

extension SubItem {
    var hasLeafParent: Bool {
        parent?.matches(Leaf.self) ?? false
    }
}

struct Leaf: SubItem {
    let parent: (any SubItem)?
}

struct Branch: SubItem {
    let parent: (any SubItem)?
}

let leaf = Leaf(parent: nil)
let branch = Branch(parent: leaf)
print(leaf.hasLeafParent)
print(branch.hasLeafParent)
print(leaf.matchesAny(in: [Branch.self]))
print(leaf.matchesAny(in: [Leaf.self]))
