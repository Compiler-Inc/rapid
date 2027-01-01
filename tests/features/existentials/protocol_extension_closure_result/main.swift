protocol Item {
    var value: Int { get }
    var parts: [Item]? { get }
}

extension Item {
    func contents() -> [Item] {
        var result: [Item] = [self]
        if let children = parts {
            result += children.flatMap { $0.contents() }
        }
        return result
    }
}

struct Group: Item {
    let value: Int
    let parts: [Item]?
}

struct Leaf: Item {
    let value: Int
    var parts: [Item]? { return nil }
}

let root = Group(value: 2, parts: [Leaf(value: 4), Group(value: 6, parts: nil)])
for item in root.contents() {
    print(item.value)
}
