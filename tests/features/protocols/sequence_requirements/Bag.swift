protocol Bag: Sequence {
    func contains(_ element: Element) -> Bool
    func sorted() -> [Element]
}

extension Bag {
    func enumerated() -> String { return "mine" }
    func map<Result>(_ change: (Element) -> Result) -> String { return "mapped" }
}

struct Numbers: Bag {
    func makeIterator() -> IndexingIterator<[Int]> { return [2, 1].makeIterator() }
    func contains(_ element: Int) -> Bool { return element == 5 }
    func sorted() -> [Int] { return [0] }
}
