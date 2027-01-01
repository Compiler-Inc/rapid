public protocol PlainDecodable {}

public struct Decoder {
    public init() {}
    public func decode<T: PlainDecodable>(_ type: T.Type, from data: String) -> String {
        return "plain:\(data)"
    }
}
