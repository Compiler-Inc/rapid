struct Word: ExpressibleByStringLiteral, CustomStringConvertible {
    let raw: String
    init(stringLiteral value: String) { self.raw = value }
    static func + (lhs: Word, rhs: Word) -> Word { Word(stringLiteral: lhs.raw + rhs.raw) }
    var description: String { raw }
}

let parts = ["a", "b", "c"]
let joined = parts.reduce("", +)
let len = parts.reduce("", +).count
let words: [Word] = ["x", "y"]
let w = words.reduce("", +)
print("\(joined):\(len):\(w)")
