struct Player {
    let team: String
    let points: Int
}

func byTeam(_ players: [Player]) -> [String: [Player]] {
    Dictionary(grouping: players, by: { $0.team })
}

func points(_ players: [Player]) -> [String: Int] {
    byTeam(players).mapValues { $0.reduce(0) { $0 + $1.points } }
}
