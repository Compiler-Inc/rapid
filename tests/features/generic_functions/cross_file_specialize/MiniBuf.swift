struct MiniBuf<Element> {
    var items: [Element] = []

    init() {}

    mutating func push(_ x: Element) {
        items.append(x)
    }

    mutating func withItems<R>(_ body: (inout [Element]) throws -> R) rethrows -> R {
        try body(&items)
    }

    mutating func popLastValue() -> Element {
        precondition(!items.isEmpty)
        return withItems { buf in
            buf.removeLast()
        }
    }

    var count: Int { items.count }
}
