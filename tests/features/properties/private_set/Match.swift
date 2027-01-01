final class Match {
    private(set) var home = Score(points: 10)
    private(set) var away = Score(points: -10)
    private(set) var rounds = 0
    let place: String

    init(place: String) {
        self.place = place
    }

    func play(_ homePoints: Int, _ awayPoints: Int) {
        home.award(homePoints)
        away.award(awayPoints)
        rounds += 1
        if home.points > away.points {
            promote(&home)
        } else {
            promote(&away)
        }
    }
}

func margin(_ match: Match) -> Int {
    return match.home.points - match.away.points
}
