func capitalizedFirst(_ word: String) -> String {
    guard let first = word.first else { return "" }
    return first.uppercased() + word.dropFirst()
}

func between(_ text: String, _ open: Character, _ close: Character) -> String? {
    guard let start = text.firstIndex(of: open) else { return nil }
    let rest = text[text.index(after: start)...]
    guard let end = rest.firstIndex(of: close) else { return nil }
    return String(rest[..<end])
}

func edited(_ text: String) -> String {
    var out = text
    out.insert("[", at: out.startIndex)
    out.insert(contentsOf: "+more]", at: out.endIndex)
    if let space = out.firstIndex(of: " ") {
        out.remove(at: space)
    }
    if let range = out.firstIndex(of: "x") {
        out.replaceSubrange(range...range, with: "<ex>")
    }
    return out
}

func ends(_ text: String) -> String {
    return "\(character(text, at: 0) ?? "?")\(character(text, at: text.count - 1) ?? "?")"
}
