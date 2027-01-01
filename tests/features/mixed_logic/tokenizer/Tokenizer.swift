enum Token: Equatable {
    case number(Double)
    case name(String)
    case symbol(Character)
    case text(String)
}

enum TokenError: Error, Equatable {
    case unexpected(Character, offset: Int)
    case unterminated(offset: Int)
}

struct Tokenizer {
    private let input: [Character]
    private var position = 0

    init(_ source: String) {
        input = Array(source)
    }

    private mutating func take(while accept: (Character) -> Bool) -> String {
        let start = position
        while position < input.count, accept(input[position]) {
            position += 1
        }
        return String(input[start..<position])
    }

    mutating func next() throws -> Token? {
        _ = take { $0 == " " || $0 == "\n" }
        guard position < input.count else { return nil }
        let character = input[position]
        switch character {
        case "0"..."9":
            let digits = take { $0.isNumber || $0 == "." }
            return .number(Double(digits) ?? -1)
        case "a"..."z", "A"..."Z", "_":
            return .name(take { $0.isLetter || $0.isNumber || $0 == "_" })
        case "+", "-", "*", "/", "(", ")", "=":
            position += 1
            return .symbol(character)
        case "'":
            let start = position
            position += 1
            let body = take { $0 != "'" }
            guard position < input.count else { throw TokenError.unterminated(offset: start) }
            position += 1
            return .text(body)
        default:
            throw TokenError.unexpected(character, offset: position)
        }
    }
}
