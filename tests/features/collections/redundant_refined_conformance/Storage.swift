public struct WithBidi<T>: RandomAccessCollection {
    public var content: [T]
    public var startIndex: Int { content.startIndex }
    public var endIndex: Int { content.endIndex }
    public subscript(position: Int) -> T { content[position] }
}
extension WithBidi: BidirectionalCollection {}

public struct WithColl<T>: RandomAccessCollection {
    public var content: [T]
    public var startIndex: Int { content.startIndex }
    public var endIndex: Int { content.endIndex }
    public subscript(position: Int) -> T { content[position] }
}
extension WithColl: Collection {}
