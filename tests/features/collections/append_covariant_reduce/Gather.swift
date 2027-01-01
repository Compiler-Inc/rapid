protocol Item {
    var visible: Bool { get }
}

class Base: Item {
    let visible: Bool
    init(_ visible: Bool) { self.visible = visible }
}

class Leaf: Base {}

struct Group {
    let rows: [[Item]]
}

func gather(groups: [Group]) -> [Item] {
    return groups.reduce(into: [Item]()) { result, group in
        result.append(
            contentsOf: group.rows.reduce(into: [Leaf]()) { _, row in
                for item in row {
                    if item.visible { result.append(item) }
                }
            }
        )
    }
}

func countSeq<S: Sequence>(_ s: S) -> Int where S.Element == any Item {
    s.reduce(0) { acc, _ in acc + 1 }
}

func countBase<S: Sequence>(_ s: S) -> Int where S.Element == Base {
    s.reduce(0) { acc, _ in acc + 1 }
}

func countOpt<S: Sequence>(_ s: S) -> Int where S.Element == Base? {
    s.reduce(0) { acc, _ in acc + 1 }
}
