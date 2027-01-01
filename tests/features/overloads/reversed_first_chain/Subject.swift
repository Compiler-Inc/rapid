protocol TreeItem {
    var parent: TreeItem? { get }
    var children: ChildSequence { get }
    var position: Int { get }
}

struct ChildSequence: Sequence {
    let items: [TreeItem]
    struct Iterator: IteratorProtocol {
        var index = 0
        let items: [TreeItem]
        mutating func next() -> TreeItem? {
            guard index < items.count else { return nil }
            defer { index += 1 }
            return items[index]
        }
    }
    func makeIterator() -> Iterator { Iterator(items: items) }
    func reversed() -> ReversedChildSequence { ReversedChildSequence(items: items) }
}

struct ReversedChildSequence: Sequence {
    let items: [TreeItem]
    struct Iterator: IteratorProtocol {
        var index: Int
        let items: [TreeItem]
        init(items: [TreeItem]) {
            self.items = items
            self.index = items.count
        }
        mutating func next() -> TreeItem? {
            guard index > 0 else { return nil }
            index -= 1
            return items[index]
        }
    }
    func makeIterator() -> Iterator { Iterator(items: items) }
}

final class BoxNode: TreeItem {
    weak var parentBox: BoxNode?
    var kids: [BoxNode] = []
    let position: Int
    init(position: Int, parent: BoxNode? = nil) {
        self.position = position
        self.parentBox = parent
    }
    var parent: TreeItem? { parentBox }
    var children: ChildSequence { ChildSequence(items: kids) }
}

func lastSiblingIndex(of item: TreeItem) -> Int {
    guard let last = item.parent?.children.reversed().first?.position else { return -1 }
    return last
}

func run() {
    let root = BoxNode(position: 0)
    let a = BoxNode(position: 1, parent: root)
    let b = BoxNode(position: 2, parent: root)
    root.kids = [a, b]
    print(lastSiblingIndex(of: root), lastSiblingIndex(of: a), lastSiblingIndex(of: b))
}
