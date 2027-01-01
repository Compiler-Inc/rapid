public struct Packet {
    public let tag: String

    public init<S: AsyncSequence>(_ seq: S) where S.Element == ArraySlice<UInt8> {
        _ = seq
        self.tag = "async"
    }

    public init<S: Sequence>(_ seq: S) where S.Element == ArraySlice<UInt8> {
        var total = 0
        for chunk in seq { total += chunk.count }
        self.tag = "sync:\(total)"
    }

    public init<S: Sequence>(_ seq: S) where S.Element == [UInt8] {
        self.init(seq.lazy.map { ArraySlice($0) })
    }

    public init<S: Sequence>(_ seq: S, filtered: Bool) where S.Element == ArraySlice<UInt8> {
        _ = filtered
        self.init(seq.lazy.filter { !$0.isEmpty })
    }
}

public struct Selector {
    public let kind: String
    public init<S: Sequence>(_ s: S) where S.Element == Int {
        self.kind = "ints:\(Array(s).count)"
    }
    public init<S: Sequence>(_ s: S) where S.Element == String {
        self.kind = "strings:\(Array(s).joined(separator: ","))"
    }
}

public func run() {
    let p1 = Packet([[1, 2], [3, 4, 5]] as [[UInt8]])
    let p2 = Packet([ArraySlice<UInt8>([]), ArraySlice<UInt8>([9, 8])], filtered: true)
    let p3 = Packet(CollectionOfOne(ArraySlice<UInt8>([4, 5, 6, 7])))
    let s1 = [[1, 2, 3]].map(Selector.init)
    let s2 = [["a", "b"]].map(Selector.init)
    print(p1.tag, p2.tag, p3.tag)
    print(s1.map(\.kind), s2.map(\.kind))
}
