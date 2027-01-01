struct Label<Content> {
    let content: Content
}
extension Label: ExpressibleByUnicodeScalarLiteral where Content == String {
    init(unicodeScalarLiteral value: String) { content = value }
}
extension Label: ExpressibleByExtendedGraphemeClusterLiteral where Content == String {
    init(extendedGraphemeClusterLiteral value: String) { content = value }
}
extension Label: ExpressibleByStringLiteral where Content == String {
    init(stringLiteral value: String) { content = value }
}
extension Label: ExpressibleByStringInterpolation where Content == String {
    init(stringInterpolation value: DefaultStringInterpolation) {
        content = "[" + String(stringInterpolation: value) + "]"
    }
}

func first<T>(_ a: @autoclosure () -> T, _ b: @autoclosure () -> T) -> T { a() }

let plain: Label<String> = "abc"
let explicit: Label<String> = "value \(2 + 4)"
let inferred = first("count \(3)", Label<String>(content: ""))
print(plain.content, explicit.content, inferred.content)
