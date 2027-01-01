struct Token: ExpressibleByStringLiteral {
    let text: String
    init(stringLiteral value: String) { text = value }
}

extension Collection where Element == Token {
    func joined(separator: String = "") -> Token { "typed" }
}

let value = repeatElement("x", count: 3).joined()
let forced: Token = repeatElement("x", count: 3).joined()
print(value, forced.text)
