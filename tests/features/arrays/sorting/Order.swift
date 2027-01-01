func podium(_ players: [Player]) -> [String] {
    var out: [String] = []
    for player in ranking(players).prefix(3) {
        out.append("\(player.name) \(player.score) \(player.level) \(player.ratio)")
    }
    return out
}

func descending(_ values: [Int]) -> [Int] {
    var copy = values
    copy.sort(by: >)
    return copy
}

func bySize(_ words: [String]) -> [String] {
    var copy = words
    copy.sort { ($0.count, $0) < ($1.count, $1) }
    return copy
}

func hand(_ cards: [Card]) -> String {
    var text = ""
    for card in cards.sorted() { text += "\(card.suit)-\(card.rank) " }
    if let low = cards.min(), let high = cards.max() {
        text += "low \(low.rank) high \(high.rank)"
    }
    return text
}
