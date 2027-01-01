func value(of result: Lookup, fallback: Int) -> Int {
    switch result {
    case .found(let number):
        return number
    case .missing:
        return fallback
    case .blocked:
        return -fallback
    }
}

func shout(_ title: Title) -> String {
    if case .text(let words) = title {
        return words + "!"
    }
    return "(untitled)"
}

func makeTitle(_ words: String) -> Title {
    return words.isEmpty ? .none : .text(words)
}
