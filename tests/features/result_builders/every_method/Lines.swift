@resultBuilder
struct Lines {
    static func buildBlock(_ parts: String...) -> String { parts.joined(separator: ",") }
    static func buildOptional(_ part: String?) -> String { part ?? "-" }
    static func buildEither(first part: String) -> String { "<" + part }
    static func buildEither(second part: String) -> String { ">" + part }
    static func buildArray(_ parts: [String]) -> String { "[" + parts.joined(separator: "|") + "]" }
    static func buildExpression(_ number: Int) -> String { "\(number)" }
    static func buildExpression(_ text: String) -> String { text }
    static func buildLimitedAvailability(_ part: String) -> String { "new " + part }
    static func buildFinalResult(_ part: String) -> [String] { [part] }
}

enum Size { case small, large(Int), odd }

@Lines
func lines(_ n: Int, _ size: Size) -> [String] {
    "a"
    n
    if n > 1 {
        "big"
        7
    }
    if n == 2 { "two" } else if n == 3 { "three" } else { "other" }
    for i in 0..<n {
        i
        "x"
    }
    if #available(macOS 13, iOS 16, *) { "one" }
    switch size {
    case .small: "small"
    case .large(let by) where by > 9: "huge"
    case .large(let by): by
    case .odd:
        let half = n / 2
        half
        "odd"
    }
    let twice = n * 2
    twice
}

struct Text {
    var parts: [String]
    init(@Lines _ parts: () -> [String]) { self.parts = parts() }
    @Lines var header: [String] { "head"; parts.count }
}
