struct CustomInterp: StringInterpolationProtocol {
    typealias StringLiteralType = String
    var text: String = ""

    init(literalCapacity: Int, interpolationCount: Int) {}

    mutating func appendLiteral(_ literal: String) {
        text += literal
    }

    mutating func appendInterpolation(_ value: Int) {
        text += "#\(value)"
    }
}

protocol CustomStringForm: ExpressibleByStringInterpolation where Self.StringInterpolation == CustomInterp {
    init(stringInterpolation: CustomInterp)
}

extension CustomStringForm {
    init(stringLiteral value: String) {
        var interp = CustomInterp(literalCapacity: value.count, interpolationCount: 0)
        interp.appendLiteral(value)
        self.init(stringInterpolation: interp)
    }
}

struct Note: CustomStringForm {
    let body: String

    init(stringInterpolation: CustomInterp) {
        self.body = stringInterpolation.text
    }
}
