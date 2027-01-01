struct Runner: Scored {
    let name: String
    let score: Int

    func bonus(_ rounds: Int) -> Int {
        return rounds * 10
    }
}

final class Swimmer: Scored {
    let lane: Int8
    var score: Int

    init(lane: Int8, score: Int) {
        self.lane = lane
        self.score = score
    }

    func bonus(_ rounds: Int) -> Int {
        return Int(lane) - rounds
    }
}

func compareTeams(_ runners: [Runner], _ swimmers: [Swimmer]) -> String {
    let land = totalScore(runners, rounds: 3)
    let water = totalScore(swimmers, rounds: 3)
    return "\(land) \(water) best \(largest([land, water], startingAt: 0))"
}
