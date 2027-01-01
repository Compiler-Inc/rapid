func letterCounts(_ text: String) -> [Character: Int] {
    var counts: [Character: Int] = [:]
    for letter in text where letter != " " {
        counts[letter, default: 0] += 1
    }
    return counts
}

func byLength(_ words: [String]) -> [Int: [String]] {
    var groups: [Int: [String]] = [:]
    for word in words {
        groups[word.count, default: []].append(word)
    }
    return groups
}
