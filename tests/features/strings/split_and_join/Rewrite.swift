func reversedWords(_ text: String) -> String {
    return words(text).reversed().joined(separator: " ")
}

func swappedColumns(_ lines: String) -> String {
    var out: [String] = []
    for line in lines.split(separator: "\n") {
        let record = Record(line: String(line))
        out.append(record.fields.reversed().joined(separator: ";"))
    }
    return out.joined(separator: " / ")
}

func numberSum(_ text: String) -> Int {
    var sum = 0
    for part in text.split(whereSeparator: { !$0.isNumber && $0 != "-" }) {
        sum += Int(part) ?? 1000
    }
    return sum
}

func initials(_ name: String) -> String {
    return words(name).compactMap { $0.first }.map { String($0) }.joined()
}
