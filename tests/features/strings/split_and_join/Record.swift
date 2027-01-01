struct Record {
    let fields: [String]

    init(line: String) {
        fields = line.split(separator: ",", omittingEmptySubsequences: false).map { String($0) }
    }

    var line: String {
        return fields.joined(separator: ",")
    }
}

func words(_ text: String) -> [Substring] {
    return text.split(separator: " ")
}

func keyValue(_ text: String) -> (key: String, value: String)? {
    let parts = text.split(separator: "=", maxSplits: 1)
    guard parts.count == 2 else { return nil }
    return (String(parts[0]), String(parts[1]))
}
