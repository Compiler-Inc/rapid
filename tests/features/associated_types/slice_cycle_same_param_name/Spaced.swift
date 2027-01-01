public struct Spaced<Base: Sequence> {
    public let base: Base
    public let sep: Base.Element

    public init(base: Base, sep: Base.Element) {
        self.base = base
        self.sep = sep
    }
}

extension Spaced: Sequence {
    public struct Iterator: IteratorProtocol {
        var base: Base.Iterator
        let sep: Base.Element
        var emitSep = false
        var pending: Base.Element?

        public mutating func next() -> Base.Element? {
            if emitSep {
                guard let next = base.next() else { return nil }
                pending = next
                emitSep = false
                return sep
            }
            if let p = pending {
                pending = nil
                emitSep = true
                return p
            }
            guard let first = base.next() else { return nil }
            emitSep = true
            return first
        }
    }

    public func makeIterator() -> Spaced<Base>.Iterator {
        Iterator(base: base.makeIterator(), sep: sep)
    }
}

extension Spaced: Collection where Base: Collection {
    public struct Index: Comparable {
        enum Representation: Equatable {
            case element(Base.Index)
            case separator(next: Base.Index)
        }

        let representation: Representation

        public static func < (lhs: Index, rhs: Index) -> Bool {
            switch (lhs.representation, rhs.representation) {
            case let (.element(li), .element(ri)),
                 let (.separator(next: li), .separator(next: ri)),
                 let (.element(li), .separator(next: ri)):
                return li < ri
            case let (.separator(next: li), .element(ri)):
                return li <= ri
            }
        }
    }

    public var startIndex: Index {
        base.startIndex == base.endIndex ? endIndex : Index(representation: .element(base.startIndex))
    }

    public var endIndex: Index {
        Index(representation: .separator(next: base.endIndex))
    }

    public func index(after i: Index) -> Index {
        switch i.representation {
        case .element(let idx):
            return Index(representation: .separator(next: base.index(after: idx)))
        case .separator(let next):
            return Index(representation: .element(next))
        }
    }

    public subscript(position: Index) -> Element {
        switch position.representation {
        case .element(let idx): return base[idx]
        case .separator: return sep
        }
    }
}
