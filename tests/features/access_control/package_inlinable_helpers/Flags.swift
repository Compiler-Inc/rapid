package struct FlagLane: Sendable {
    package init() {}

    @usableFromInline
    private(set) var raw: UInt64 = 0

    @inlinable
    init(raw: UInt64) {
        self.raw = raw
    }

    private static func mask(_ bit: Int) -> UInt64 {
        precondition(bit >= 0 && bit < UInt64.bitWidth)
        return 1 &<< bit
    }

    @inlinable
    package mutating func add(_ bit: Int) {
        raw |= FlagLane.mask(bit)
    }

    @inlinable
    package func has(_ bit: Int) -> Bool {
        raw & FlagLane.mask(bit) != 0
    }

    package struct Index: Comparable {
        fileprivate var slot: UInt8

        package static func < (lhs: Self, rhs: Self) -> Bool {
            lhs.slot < rhs.slot
        }
    }

    @inlinable
    package var firstIndex: Index {
        Index(slot: UInt8(raw.trailingZeroBitCount))
    }

    @inlinable
    package func slotNumber(_ index: Index) -> Int {
        Int(index.slot)
    }

    @inlinable
    package func makeCursor() -> some IteratorProtocol<Int> {
        Cursor(raw: raw)
    }

    private struct Cursor: IteratorProtocol {
        typealias Element = Int
        private var remaining: UInt64

        @inlinable
        init(raw: UInt64) {
            self.remaining = raw
        }

        @inlinable
        mutating func next() -> Int? {
            guard remaining != 0 else { return nil }
            let bit = remaining.trailingZeroBitCount
            remaining &= remaining &- 1
            return bit
        }
    }
}

package struct Tag: Hashable, Sendable {
    fileprivate let code: UInt8
    package init(_ code: UInt8) { self.code = code }
}

package struct TagSet: Sendable {
    private var lane: FlagLane

    private init(lane: FlagLane) {
        self.lane = lane
    }

    @inlinable
    package init() {
        self.lane = .init()
    }

    @inlinable
    package mutating func include(_ tag: Tag) {
        lane.add(Int(tag.code))
    }

    @inlinable
    package func contains(_ tag: Tag) -> Bool {
        lane.has(Int(tag.code))
    }

    @inlinable
    package func merged(with other: TagSet) -> TagSet {
        var next = lane
        var cursor = other.lane.makeCursor()
        while let bit = cursor.next() {
            next.add(bit)
        }
        return Self(lane: next)
    }

    @inlinable
    package func values() -> [Int] {
        var out: [Int] = []
        var cursor = lane.makeCursor()
        while let bit = cursor.next() {
            out.append(bit)
        }
        return out
    }
}
