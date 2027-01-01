enum DigitError: Error, Equatable {
    case empty
    case bad(Character, position: Int)
}

func number(from text: String) throws(DigitError) -> Int {
    if text.isEmpty { throw .empty }
    var value = 0
    var position = 0
    for character in text {
        guard let digit = character.wholeNumberValue else {
            throw .bad(character, position: position)
        }
        value = value * 10 + digit
        position += 1
    }
    return value
}

struct Version {
    var major: Int
    var minor: Int

    init(_ major: String, _ minor: String) throws(DigitError) {
        self.major = try number(from: major)
        self.minor = try number(from: minor)
    }
}
