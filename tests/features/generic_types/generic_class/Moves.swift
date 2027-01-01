struct Move {
    var piece: String
    var steps: Int8
    var score: Double
}

final class Game {
    private let undo = Stack<Move>(name: "undo")
    private(set) var score = 0.0

    func play(_ piece: String, steps: Int8) {
        let move = Move(piece: piece, steps: steps, score: Double(steps) * 1.5)
        undo.push(move)
        score += move.score
    }

    func takeBack() -> String {
        guard let move = undo.pop() else {
            return "nothing"
        }
        score -= move.score
        return "\(move.piece) \(move.steps)"
    }

    var summary: String {
        return "\(score) peak \(undo.peak) top \(undo.top?.piece ?? "none")"
    }
}
