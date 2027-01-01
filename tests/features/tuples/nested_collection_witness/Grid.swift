public struct GridSlice<Outer: Hashable, Inner: Hashable, Value> {
    public typealias KeyPair = (Outer, Inner)
    public typealias Element = (KeyPair, Value)
    private var items: [(KeyPair, Value)] = []

    public init(_ items: [(KeyPair, Value)] = []) {
        self.items = items
    }
}

extension GridSlice: Collection {
    public typealias Index = Int
    public var startIndex: Int { 0 }
    public var endIndex: Int { items.count }
    public func index(after i: Int) -> Int { i + 1 }
    public subscript(position: Int) -> Element {
        return (key: items[position].0, value: items[position].1)
    }
}

public struct EditableGrid<K1: Hashable, K2: Hashable, V: Equatable>: MutableCollection {
    public typealias KeyPair = (K1, K2)
    public typealias Element = (KeyPair, V)
    public typealias Index = Int
    private var storage: [((K1, K2), V)] = []

    public init(_ storage: [((K1, K2), V)] = []) {
        self.storage = storage
    }

    public var startIndex: Int { 0 }
    public var endIndex: Int { storage.count }
    public func index(after i: Int) -> Int { i + 1 }
    public subscript(position: Int) -> Element {
        get { storage[position] }
        set { storage[position] = newValue }
    }
}

func readFirst<C: Collection>(_ c: C) -> C.Element {
    return c[c.startIndex]
}
