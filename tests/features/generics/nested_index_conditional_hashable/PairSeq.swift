public struct PairSeq<Base1: Sequence, Base2: Collection> {
    public let b1: Base1
    public let b2: Base2

    public init(b1: Base1, b2: Base2) {
        self.b1 = b1
        self.b2 = b2
    }
}

extension PairSeq: Sequence {
    public struct Iterator: IteratorProtocol {
        public mutating func next() -> (Base1.Element, Base2.Element)? { nil }
    }
    public func makeIterator() -> Iterator { Iterator() }
}

extension PairSeq: Collection where Base1: Collection {
    public struct Index: Comparable {
        let i1: Base1.Index
        let i2: Base2.Index

        public static func < (lhs: Index, rhs: Index) -> Bool {
            (lhs.i1, lhs.i2) < (rhs.i1, rhs.i2)
        }
    }

    public var startIndex: Index { Index(i1: b1.startIndex, i2: b2.startIndex) }
    public var endIndex: Index { Index(i1: b1.endIndex, i2: b2.endIndex) }
    public func index(after i: Index) -> Index {
        Index(i1: b1.index(after: i.i1), i2: b2.index(after: i.i2))
    }
    public subscript(position: Index) -> (Base1.Element, Base2.Element) {
        (b1[position.i1], b2[position.i2])
    }
}

extension PairSeq.Index: Hashable where Base1.Index: Hashable, Base2.Index: Hashable {}
