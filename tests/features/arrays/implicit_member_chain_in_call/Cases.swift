public enum Tag: Equatable {
    case end
    case item(Int)
}

public protocol Stream {
    associatedtype Element
    func all() -> [Element]
}

public struct SeqStream<Base: Sequence>: Stream {
    public typealias Element = Base.Element
    public var base: Base
    public func all() -> [Base.Element] { Array(base) }
}

extension Sequence {
    public var asStream: SeqStream<Self> { SeqStream(base: self) }
}

public func merge<S1: Stream, S2: Stream>(_ a: S1, _ b: S2) -> [S1.Element]
    where S1.Element == S2.Element
{
    a.all() + b.all()
}

func runArrayMemberInGenericCall() -> String {
    let first: SeqStream<[Tag]> = [Tag.item(1), Tag.item(2)].asStream
    let combined = merge(first, [.end].asStream)
    let reversed = merge([.end].asStream, first)
    let fmt: (Tag) -> String = { tag in
        switch tag {
        case .end: return "end"
        case .item(let n): return "\(n)"
        }
    }
    return combined.map(fmt).joined(separator: ",") + "|" + reversed.map(fmt).joined(separator: ",")
}
