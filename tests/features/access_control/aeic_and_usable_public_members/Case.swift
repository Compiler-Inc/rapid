public protocol OffsetIndexable {
    var countValue: Int { get }
    func elementValue(at offset: Int) -> Int
}

extension OffsetIndexable {
    @_alwaysEmitIntoClient @inline(__always)
    internal func _offsetIndex(at offset: Int) -> Int {
        offset
    }

    @_alwaysEmitIntoClient @inline(__always)
    internal subscript(_offsetValue offset: Int) -> Int {
        elementValue(at: _offsetIndex(at: offset))
    }
}

public struct OuterBox {
    @frozen
    @usableFromInline
    internal struct Handle: Equatable, CustomStringConvertible {
        @usableFromInline
        internal var offset: Int

        @inlinable
        internal init(offset: Int) {
            self.offset = offset
        }

        public func shifted(by delta: Int) -> Int {
            offset + delta
        }

        public static func == (lhs: Self, rhs: Self) -> Bool {
            lhs.offset == rhs.offset
        }

        public var description: String {
            "Handle(\(offset))"
        }
    }

    public var base: Int
    public init(base: Int) { self.base = base }

    public func describe() -> String {
        let a = Handle(offset: base)
        let b = Handle(offset: base)
        return "\(a.description):\(a == b):\(a.shifted(by: 5))"
    }
}

extension OuterBox: OffsetIndexable {
    public var countValue: Int { base }
    public func elementValue(at offset: Int) -> Int { base + offset }
    public func readAt(_ offset: Int) -> Int { self[_offsetValue: offset] }
}
