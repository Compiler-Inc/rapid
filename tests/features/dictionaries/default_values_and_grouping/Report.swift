func mostCommon(_ text: String, _ n: Int) -> [String] {
    let ordered = letterCounts(text).sorted { a, b in
        a.value != b.value ? a.value > b.value : a.key < b.key
    }
    return ordered.prefix(n).map { "\($0.key)\($0.value)" }
}

func describe(_ groups: [Int: [String]]) -> [String] {
    var lines: [String] = []
    for length in groups.keys.sorted() {
        lines.append("\(length): " + groups[length]!.joined(separator: "+"))
    }
    return lines
}

func bySign(_ values: [Int]) -> [String: [Int]] {
    return Dictionary(grouping: values) { $0 < 0 ? "negative" : $0 == 0 ? "zero" : "positive" }
}
