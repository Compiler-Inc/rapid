struct SlotIndex: Comparable, Hashable {
    let offset: Int
    static func < (lhs: SlotIndex, rhs: SlotIndex) -> Bool {
        lhs.offset < rhs.offset
    }
}

protocol SlotSequence: BidirectionalCollection where Element == Int, Index == SlotIndex {
    var storage: [Int] { get }
}

extension SlotSequence {
    var startIndex: SlotIndex { SlotIndex(offset: 0) }
    var endIndex: SlotIndex { SlotIndex(offset: storage.count) }

    func index(after index: SlotIndex) -> SlotIndex {
        return Index(offset: storage.index(after: index.offset))
    }

    func index(before index: SlotIndex) -> SlotIndex {
        return Index(offset: storage.index(before: index.offset))
    }

    subscript(position: SlotIndex) -> Int {
        return storage[position.offset]
    }
}

struct BagOfSlots: SlotSequence {
    let storage: [Int]
}

func runInitViaSameType() -> String {
    let bag = BagOfSlots(storage: [10, 20, 30])
    let i1 = bag.index(after: bag.startIndex)
    let i2 = bag.index(before: bag.endIndex)
    return "\(bag[i1]) \(bag[i2])"
}
