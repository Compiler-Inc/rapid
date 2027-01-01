func sources(_ paths: [FilePath]) -> [String] {
    return paths.filter { $0.has("txt") && !$0.name.hasPrefix(".") }.map { $0.name }
}

func shortened(_ text: String, _ limit: Int) -> String {
    if text.count <= limit { return text }
    return String(text.prefix(limit - 2)) + ".." + String(text.suffix(1))
}

func mentions(_ text: String, _ word: String) -> Bool {
    return text.lowercased().contains(word.lowercased())
}

func withoutPrefix(_ text: String, _ prefix: String) -> String {
    guard text.hasPrefix(prefix) else { return text }
    return String(text.dropFirst(prefix.count))
}
