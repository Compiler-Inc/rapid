public struct CustomInterp: StringInterpolationProtocol {
    public var parts: [String] = []
    public init(literalCapacity: Int, interpolationCount: Int) {}
    public mutating func appendLiteral(_ literal: String) { parts.append(literal) }
    public mutating func appendInterpolation(_ value: Int) { parts.append(String(value)) }
}

public protocol CustomStringExpr: ExpressibleByStringInterpolation where Self.StringInterpolation == CustomInterp {
    init(stringInterpolation: CustomInterp)
}

public struct Note: CustomStringExpr {
    public let text: String
    public init(stringInterpolation: CustomInterp) {
        self.text = stringInterpolation.parts.joined()
    }
    public init(stringLiteral value: String) {
        self.text = value
    }
}

func makeNote(_ n: Int) -> Note {
    "value=\(n)"
}
