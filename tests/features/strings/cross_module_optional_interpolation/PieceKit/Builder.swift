import CoreModel

public protocol LiteralPart {
    func renderPart() -> String
}

extension String: LiteralPart {
    public func renderPart() -> String { "\"\(self)\"" }
}

extension Optional: LiteralPart where Wrapped: LiteralPart {
    public func renderPart() -> String {
        switch self {
        case .some(let value): return value.renderPart()
        case .none: return "nil"
        }
    }
}

public struct PieceBuffer: StringInterpolationProtocol {
    public var text = ""
    public init(literalCapacity: Int, interpolationCount: Int) {
        text.reserveCapacity(literalCapacity)
    }
    public mutating func appendLiteral(_ literal: String) {
        text += literal
    }
    public mutating func appendInterpolation(literal value: some LiteralPart, spaced: Bool = false) {
        text += (spaced ? "s:" : "p:") + value.renderPart()
    }
    public mutating func appendInterpolation<L: LiteralPart>(literal value: L?, spaced: Bool = false) {
        text += (spaced ? "os:" : "o:") + value.renderPart()
    }
}

public protocol TokenLiteralForm: ExpressibleByStringInterpolation where Self.StringInterpolation == PieceBuffer {
    init(stringInterpolation: PieceBuffer)
}

extension TokenLiteralForm {
    public init(stringLiteral value: String) {
        var buffer = PieceBuffer(literalCapacity: value.count, interpolationCount: 0)
        buffer.appendLiteral(value)
        self.init(stringInterpolation: buffer)
    }
}

extension TokenNode: TokenLiteralForm {
    public init(stringInterpolation: PieceBuffer) {
        self.init(text: stringInterpolation.text)
    }
}
