public protocol Locatable {}
public protocol FormatProto {
    var tag: String { get }
}

public enum Ref<T: Locatable>: Hashable {
    case id(String)

    public enum Inner {
        case named(String)
    }
}

public enum NS {
    public struct Item: Locatable, Hashable {
        public let name: String
        public init(_ name: String) { self.name = name }
    }

    public typealias ItemMap = [String: Item]
    public typealias Req = [Ref<Item>: [String]]
}

public struct Schema {
    public struct Core<F: FormatProto> {
        public let format: F
        public init(format: F) { self.format = format }
    }
}

public struct StrFormat: FormatProto {
    public let tag: String
    public init(_ tag: String) { self.tag = tag }
}
