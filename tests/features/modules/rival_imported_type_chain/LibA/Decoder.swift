public protocol SpecialDecodable {}

public struct Decoder {
    public init() {}
    public func decode<T: SpecialDecodable>(_ type: T.Type, from data: String) -> String {
        return "special:\(data)"
    }
}
