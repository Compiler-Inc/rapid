struct Marked: ExpressibleByStringInterpolation {
    struct StringInterpolation: StringInterpolationProtocol {
        var text = "<"
        init(literalCapacity: Int, interpolationCount: Int) {}
        mutating func appendLiteral(_ literal: String) { text += literal }
        mutating func appendInterpolation(_ n: Int, in base: Int = 10) { text += String(n, radix: base) }
    }
    var text: String
    init(stringLiteral value: String) { text = "literal " + value }
    init(stringInterpolation: StringInterpolation) { text = stringInterpolation.text + ">" }
}

struct Path: ExpressibleByStringInterpolation, Hashable {
    var text: String
    init(stringLiteral value: String) { text = value }
}

func made<T: ExpressibleByStringInterpolation>(_ n: Int, as type: T.Type = T.self) -> T
where T.StringInterpolation == DefaultStringInterpolation {
    let first: T = "made \(n)"
    return n > 0 ? first : "none \(n)"
}

func show(_ n: Int) -> [String] {
    let part: Substring = "part \(n)"
    let known: [Path: Int] = ["k\(n)": n, "z": 0]
    return [String(part), String(Substring("sub \(n)")), Marked("m\(n)").text, Marked("plain").text,
            Path("p\(n)").text, "\(known["k\(n)"] ?? -1)", made(n), String(made(-n, as: Substring.self)),
            Marked("\(255, `in`: 16) \(5, in: 2)").text]
}
