public struct FirstColl<T>: Collection, RandomAccessCollection {
    public var storage: [T]
    public var startIndex: Int { storage.startIndex }
    public var endIndex: Int { storage.endIndex }
    public subscript(position: Int) -> T { storage[position] }
}

public struct SplitExt<T>: Collection {
    public var storage: [T]
    public var startIndex: Int { storage.startIndex }
    public var endIndex: Int { storage.endIndex }
    public subscript(position: Int) -> T { storage[position] }
}
extension SplitExt: RandomAccessCollection {}

public struct ThreeListed<T>: Collection, BidirectionalCollection, RandomAccessCollection {
    public var storage: [T]
    public var startIndex: Int { storage.startIndex }
    public var endIndex: Int { storage.endIndex }
    public subscript(position: Int) -> T { storage[position] }
}

public func walkBoth<C: RandomAccessCollection>(_ c: C) -> String
where C.Element == Int, C.Index == Int, C.Indices == Range<Int> {
    let next = c.index(after: c.startIndex)
    let prev = c.index(before: c.endIndex)
    let r: Range<Int> = c.indices
    let rev = c.reversed().map { $0 }
    return "\(c.count) \(c[next]) \(c[prev]) \(r.count) \(rev)"
}
