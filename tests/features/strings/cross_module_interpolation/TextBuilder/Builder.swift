import CoreModel

public struct PieceCollector: StringInterpolationProtocol {
    public var text = ""
    public init(literalCapacity: Int, interpolationCount: Int) {
        text.reserveCapacity(literalCapacity)
    }
    public mutating func appendLiteral(_ literal: String) {
        text += literal
    }
    public mutating func appendInterpolation(raw: String) {
        text += raw
    }
}

public protocol CustomPieceLiteral: ExpressibleByStringInterpolation where Self.StringInterpolation == PieceCollector {
    init(stringInterpolation: PieceCollector)
}

extension CustomPieceLiteral {
    public init(stringLiteral value: String) {
        var collector = PieceCollector(literalCapacity: value.count, interpolationCount: 0)
        collector.appendLiteral(value)
        self.init(stringInterpolation: collector)
    }
}

extension Node: CustomPieceLiteral {
    public init(stringInterpolation: PieceCollector) {
        self.init(text: stringInterpolation.text)
    }
}
