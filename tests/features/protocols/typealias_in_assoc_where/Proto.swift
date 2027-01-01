protocol EntryBase: Sendable {
    var borrowed: Bool { get }
}

extension EntryBase {
    var borrowed: Bool { false }
}

protocol PairCursor {
    associatedtype Element
    mutating func next() -> Result<Element, any Error>?
}

protocol Container: EntryBase {
    typealias EntryPair = (code: Int, label: String)
    associatedtype Cursor: PairCursor where Cursor.Element == EntryPair
    func cursor() -> Cursor
    func link(to other: any Container)
}

struct SimpleCursor: PairCursor {
    var items: [(code: Int, label: String)]
    var index = 0
    mutating func next() -> Result<(code: Int, label: String), any Error>? {
        guard index < items.count else { return nil }
        defer { index += 1 }
        return .success(items[index])
    }
}

struct SimpleContainer: Container {
    typealias Cursor = SimpleCursor
    let items: [(code: Int, label: String)]
    func cursor() -> SimpleCursor { SimpleCursor(items: items) }
    func link(to other: any Container) {}
}

enum Holder {
    case container(any Container)
    func asBase() -> any EntryBase {
        switch self {
        case .container(let c): return c
        }
    }
}

func drain<C: Container>(_ c: C) throws -> String {
    var cur = c.cursor()
    var out = ""
    while let res = cur.next() {
        var (code, label) = try res.get()
        if !out.isEmpty { out += "," }
        out += "\(code):\(label)"
    }
    return out
}

func runProtocolAlias() -> String {
    let c = SimpleContainer(items: [(1, "a"), (2, "b")])
    let h = Holder.container(c)
    let text = (try? drain(c)) ?? "err"
    return "\(text) \(h.asBase().borrowed)"
}
