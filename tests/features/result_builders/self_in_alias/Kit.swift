@resultBuilder
enum Lines {
    static func buildExpression(_ line: String) -> [String] { [line] }
    static func buildBlock(_ parts: [String]...) -> [String] { parts.flatMap { $0 } }
    static func buildOptional(_ part: [String]?) -> [String] { part ?? [] }
}

struct Inside<Change> {
    let text: String
}

/// The alias names the type that conforms.
protocol Change {
    typealias Content = Inside<Self>
    @Lines func lines(content: Content) -> [String]
}

extension Change {
    func apply(_ text: String) -> [String] { lines(content: Content(text: text)) }
}
