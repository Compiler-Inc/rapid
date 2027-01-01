public struct OuterBox {
    public struct Item {
        public let value: Int
    }

    internal final class Storage {
        public subscript(position: Int) -> Element {
            OuterBox.Item(value: position + 10)
        }
    }

    private let storage = Storage()
}

extension OuterBox: RandomAccessCollection {
    public subscript(position: Int) -> Item {
        storage[position]
    }

    public var startIndex: Int { 0 }
    public var endIndex: Int { 3 }
}
