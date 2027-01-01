struct Score {
    private(set) var points: Int
    private(set) var history: [Int] = []
    fileprivate(set) var level: Int8 = 1
    private var secret = 13

    init(points: Int) {
        self.points = points
    }

    mutating func award(_ amount: Int) {
        history.append(points)
        points += amount
        secret += 1
    }

    var code: Int { secret * 1000 + points }
}

func promote(_ score: inout Score) {
    score.level += 5
}
