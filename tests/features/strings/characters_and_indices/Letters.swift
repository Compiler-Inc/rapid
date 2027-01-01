func isPalindrome(_ text: String) -> Bool {
    let letters = text.lowercased().filter { $0.isLetter }
    return letters == String(letters.reversed())
}

func character(_ text: String, at offset: Int) -> Character? {
    guard offset >= 0,
          let index = text.index(text.startIndex, offsetBy: offset, limitedBy: text.endIndex),
          index < text.endIndex else { return nil }
    return text[index]
}

func shifted(_ text: String, by amount: UInt8) -> String {
    var out = ""
    for character in text {
        guard let code = character.asciiValue, character.isLowercase else {
            out.append(character)
            continue
        }
        let moved = (code - 97 + amount) % 26 + 97
        out.append(Character(UnicodeScalar(moved)))
    }
    return out
}
