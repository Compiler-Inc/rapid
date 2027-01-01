func filled() -> Stock {
    var stock = Stock()
    stock.add("bolt", 40)
    stock.add("nut", 25)
    stock.add("bolt", -7)
    stock.add("a washer with a very long name", 3)
    return stock
}

let phonetic: [Character: String] = ["a": "alfa", "b": "bravo", "c": "charlie"]

func spell(_ word: String) -> String {
    var parts: [String] = []
    for letter in word {
        parts.append(phonetic[letter] ?? "?")
    }
    return parts.joined(separator: " ")
}

func inverted(_ table: [Int: String]) -> [String: Int] {
    var out: [String: Int] = [:]
    for (key, value) in table {
        out[value] = key
    }
    return out
}
