public protocol Producer {
    associatedtype Item: Sendable
}

public struct IntProducer: Producer {
    public typealias Item = Int
}

public struct Box<P: Producer> {
    public enum Source {
        case closure(@Sendable () -> P.Item)
        case value(P.Item)
        case empty
    }
    public var source: Source
    public init(_ source: Source) { self.source = source }
}

func describe<P: Producer>(_ box: Box<P>) -> String {
    switch box.source {
    case .closure(let fn):
        return "closure:\(fn())"
    case .value(let v):
        return "value:\(v)"
    case .empty:
        return "empty"
    }
}
