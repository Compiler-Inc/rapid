public struct Caption: ExpressibleByStringInterpolation {
    public var text: String
    public init(stringLiteral value: String) { text = value }
    public init(stringInterpolation parts: StringInterpolation) { text = parts.text }

    public struct StringInterpolation: StringInterpolationProtocol {
        var text = ""
        public init(literalCapacity: Int, interpolationCount: Int) {}
        public mutating func appendLiteral(_ value: String) { text += value }

        public mutating func appendInterpolation<T: CustomStringConvertible>(_ value: T) {
            text += "plain:" + value.description
        }

        public mutating func appendInterpolation<T: TextOutputStreamable & CustomStringConvertible>(_ value: T) {
            text += "stream:"
            value.write(to: &text)
        }
    }
}

public func numberKind<T>(_ value: T) -> String { "other" }
public func numberKind<T: BinaryFloatingPoint>(_ value: T) -> String { "float" }
