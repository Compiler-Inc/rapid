public struct TinySet<Element: Hashable>: ExpressibleByArrayLiteral {
    public struct View: ExpressibleByArrayLiteral {
        public let count: Int
        public init(arrayLiteral elements: Element...) { self.count = elements.count }
    }

    public let tag: String

    public init(arrayLiteral elements: Element...) { self.tag = "lit:\(elements.count)" }
    public init(_ elements: some Sequence<Element>) { self.tag = "seq" }
    public init(_ elements: some RandomAccessCollection<Element>) { self.tag = "rac" }
    public init(_ elements: TinySet<Element>) { self.tag = "self" }
    public init(_ elements: Set<Element>) { self.tag = "set" }
    public init(_ elements: View) { self.tag = "view" }

    public func keep(_ pred: (Element) -> Bool) -> String { tag }
}

public struct TinyPairMap<Key: Hashable, Value> {
    public let tag: String

    public init(entries: some Sequence<(key: Key, value: Value)>) { self.tag = "labeled" }
    public init(entries: some Sequence<(Key, Value)>) { self.tag = "unlabeled" }
}
