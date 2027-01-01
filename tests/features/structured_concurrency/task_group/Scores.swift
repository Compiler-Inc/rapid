struct Score {
    var player: String
    var points: Int
    var bonus: Double?
}

func score(of player: String, rounds: Int) async -> Score {
    var points = player.count
    for round in 0..<rounds {
        await Task.yield()
        points += round * 10
    }
    return Score(player: player, points: points, bonus: rounds > 2 ? Double(rounds) / 4 : nil)
}
