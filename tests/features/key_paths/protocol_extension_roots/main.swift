protocol Element {
    var title: String? { get }
    var children: [Element] { get }
}

extension Element {
    var labels: [String] {
        guard let title else { return [] }
        return children.compactMap(\.title) + [title]
    }
}

struct Leaf: Element {
    let title: String?
    var children: [Element] { [] }
}

struct Branch: Element {
    let title: String?
    let children: [Element]
}

let first = Leaf(title: "leaf")
let none = Leaf(title: nil)
let other = Branch(title: "twig", children: [])
let tree = Branch(title: "root", children: [first, none, other])
print(tree.labels.joined(separator: "/"))
print(none.labels.count)
