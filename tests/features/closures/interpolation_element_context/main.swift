struct Mark: ExpressibleByStringInterpolation {
    var text: String
    init(stringLiteral value: String) { text = value }
    init(stringInterpolation value: StringInterpolation) { text = value.text }
    struct StringInterpolation: StringInterpolationProtocol {
        var text = ""
        init(literalCapacity: Int, interpolationCount: Int) {}
        mutating func appendLiteral(_ value: String) { text += value }
        mutating func appendInterpolation(id value: String) { text += "<" + value + ">" }
    }
    static func += (lhs: inout Mark, rhs: Mark) { lhs.text += rhs.text }
}
extension Sequence where Element == Mark {
    func joined(separator: String = "") -> Mark {
        var result: Mark = ""
        result.text = map { $0.text }.joined(separator: separator)
        return result
    }
}
func make(_ names: [String]) -> Mark {
    var line: Mark = ""
    line += names.map { "\(id: $0)" }.joined(separator: ",")
    return line
}
print(make(["a","b"]).text)
