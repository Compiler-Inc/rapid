struct Statistics {
    private(set) var counts: [String: Int] = [:]
    private(set) var longest = ""
    private(set) var total = 0

    mutating func add(_ text: String) {
        let parts = text.lowercased().split { !$0.isLetter && $0 != "'" }
        for part in parts {
            let word = String(part)
            counts[word, default: 0] += 1
            total += 1
            if word.count > longest.count {
                longest = word
            }
        }
    }

    func top(_ n: Int) -> [(word: String, count: Int)] {
        let ordered = counts.sorted { a, b in
            if a.value != b.value { return a.value > b.value }
            return a.key < b.key
        }
        return ordered.prefix(n).map { (word: $0.key, count: $0.value) }
    }

    var averageLength: Double? {
        guard total > 0 else { return nil }
        let letters = counts.reduce(0) { $0 + $1.key.count * $1.value }
        return Double(letters) / Double(total)
    }
}
