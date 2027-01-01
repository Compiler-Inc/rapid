private enum Constants {
    static let width = 2.5
    static let names = ["x", "y"]
}

private struct Row {
    let name: String
    let width: Double
}

private enum Kind: Hashable {
    case text(String)
    case number(Int)
}

private struct Pair<T> {
    let left: T
    let right: T
}

private final class Node {
    var children: [Node] = []
    func depth() -> Int { 1 + (children.map { $0.depth() }.max() ?? 0) }
}

private enum Failure: Error { case code(Int), none }

private func isSame<T: Equatable>(_ pair: Pair<T>) -> Bool { pair.left == pair.right }

struct Tree {
    private enum Metrics { static let pad = 40 }
    private var kinds: Set<Kind> = [.text("x"), .number(3)]

    func show() -> String {
        let rows = Constants.names.map { Row(name: $0, width: Constants.width) }
        var out = "\(Metrics.pad)"
        for row in rows { out += " \(row.name)\(row.width)" }
        return out
    }

    func hasNumber() -> Bool { kinds.contains(.number(3)) && !kinds.contains(.number(4)) }
}

func pairs() -> Bool { isSame(Pair(left: 3, right: 3)) && !isSame(Pair(left: "a", right: "b")) }

func treeDepth() -> Int {
    let root = Node()
    root.children = [Node(), Node()]
    root.children[1].children.append(Node())
    return root.depth()
}

func caughtThere() -> String {
    do { try fail(); return "nothing" } catch Failure.code(let n) { return "wrong \(n)" } catch { return "other" }
}
