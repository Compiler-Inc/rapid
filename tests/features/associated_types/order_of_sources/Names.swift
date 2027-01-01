struct Outer<Element> {
    var items: [Element]
    struct Walk: IteratorProtocol {
        var items: [Element]
        var at = 0
        mutating func next() -> Element? {
            if at == items.count { return nil }
            at += 1
            return items[at - 1]
        }
    }
    struct Back { var items: [Element] }
    func walk() -> Walk { return Walk(items: items) }
    func back() -> Back { return Back(items: items) }
}

extension Outer.Back: IteratorProtocol {
    mutating func next() -> Element? { return items.popLast() }
    func isLast(_ e: Element, _ same: (Element, Element) -> Bool) -> Bool { return same(e, items[0]) }
}

protocol Making { associatedtype Token; func make() -> Token }
struct Maker: Making {
    func make() -> Int { return 3 }
    func read(_ t: Token) -> Int { return t + 1 }
}
