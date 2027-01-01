extension String {
    var firstWord: String {
        var result = ""
        for character in self {
            if character == " " { break }
            result.append(character)
        }
        return result
    }

    func repeated(_ times: Int) -> String {
        var result = ""
        for _ in 0..<times.clampedTo(0, Int.dozen) {
            result += self
        }
        return result
    }
}

extension Bool {
    var word: String { self ? "yes" : "no" }
}

func summary(_ text: String, _ percent: Int) -> String {
    return text.firstWord + " " + percent.isEvenNumber.word + " \(Double(percent: percent).halved)"
}
