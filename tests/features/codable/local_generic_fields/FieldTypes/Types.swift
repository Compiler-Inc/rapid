public struct Cell<Owner, Value> {
    public let value: Value

    public init(_ value: Value) {
        self.value = value
    }
}

extension Cell: Encodable where Value: Encodable {
    public func encode(to encoder: any Encoder) throws {
        try value.encode(to: encoder)
    }
}

extension Cell: Decodable where Value: Decodable {
    public init(from decoder: any Decoder) throws {
        self.init(try Value(from: decoder))
    }
}

public typealias Maybe<T> = T?
public typealias Same<T> = T
