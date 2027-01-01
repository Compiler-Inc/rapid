struct Player {
    let name: String
    let score: Int
    let level: Int8
    let ratio: Double
}

struct Card: Comparable {
    let suit: Int
    let rank: Int

    static func < (a: Card, b: Card) -> Bool {
        return a.suit != b.suit ? a.suit < b.suit : a.rank < b.rank
    }
}

func ranking(_ players: [Player]) -> [Player] {
    return players.sorted { a, b in
        if a.score != b.score { return a.score > b.score }
        return a.name < b.name
    }
}
