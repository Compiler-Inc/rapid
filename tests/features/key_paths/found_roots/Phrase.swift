struct Phrase<Subject>: ExpressibleByStringInterpolation {
    let text: String
    init(stringLiteral value: String) { text = value }
    init(stringInterpolation pieces: StringInterpolation) { text = pieces.text }

    struct StringInterpolation: StringInterpolationProtocol {
        var text = ""
        init(literalCapacity: Int, interpolationCount: Int) {}
        mutating func appendLiteral(_ literal: String) { text += literal }
        mutating func appendInterpolation(_ token: Token) { text += "{\(token.name)}" }
        mutating func appendInterpolation<Value, Path: KeyPath<Subject, Value>>(_ path: Path) { text += "<\(Value.self)>" }
    }
}

struct Token {
    let name: String
    static var app: Token { Token(name: "app") }
}

struct Summary<Subject> {
    let text: String
    init(_ phrase: Phrase<Subject>) { text = phrase.text }
}

func phrases() {
    let summary: Summary<Walk> = Summary("Start at \(\.start) in \(.app)")
    print(summary.text)
    let all: [Phrase<Sleep>] = ["Slept \(\.depth)", "Open \(.app)", "Nothing"]
    print(all.map(\.text))
}
