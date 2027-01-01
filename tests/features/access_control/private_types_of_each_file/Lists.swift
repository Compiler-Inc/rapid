private enum Constants {
    static let width = 10
    static let title = "list"
}

private struct Row {
    let id: Int
    var text: String { "\(Constants.title)-\(id)" }
}

private enum Kind {
    case plain, bold
    var weight: Int { self == .plain ? 1 : 2 }
}

private struct Pair<A, B> {
    var a: A
    var b: B
    func swapped() -> Pair<B, A> { Pair<B, A>(a: b, b: a) }
}

private final class Node {
    let value: Int
    var next: Node?
    init(_ value: Int) { self.value = value }
}

private enum Failure: Error { case code(Int) }

struct List {
    private enum Metrics { static let pad = 4 }
    private var kind = Kind.plain
    private let rows = [Row(id: 1), Row(id: 2)]

    mutating func flip() -> Int {
        kind = kind == .plain ? .bold : .plain
        return kind.weight
    }

    func show() -> String {
        rows.map { $0.text }.joined(separator: ",") + " \(Constants.width + Metrics.pad)"
    }
}

func swappedText() -> String {
    let pair = Pair(a: 1, b: "s").swapped()
    return "\(pair.a)\(pair.b)"
}

func chainSum() -> Int {
    let first = Node(1)
    first.next = Node(2)
    var sum = 0
    var node: Node? = first
    while let here = node {
        sum += here.value
        node = here.next
    }
    return sum
}

func fail() throws { throw Failure.code(4) }
func caughtHere() -> String {
    do { try fail(); return "nothing" } catch Failure.code(let n) { return "code \(n)" } catch { return "other" }
}
