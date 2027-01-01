enum Outcome {
    case playing(next: Piece)
    case won(by: Piece, from: Position)
    case draw
}

struct Game {
    private(set) var board = Board()
    private(set) var outcome = Outcome.playing(next: .cross)

    mutating func play(_ row: Int, _ column: Int) -> Bool {
        let position = Position(row: row, column: column)
        guard case .playing(let piece) = outcome, Board.contains(position), board[position] == nil else {
            return false
        }
        board[position] = piece
        if let start = winningStart(for: piece) {
            outcome = .won(by: piece, from: start)
        } else if board.moves == Board.size * Board.size {
            outcome = .draw
        } else {
            outcome = .playing(next: piece.other)
        }
        return true
    }

    private func winningStart(for piece: Piece) -> Position? {
        let steps = [(0, 1), (1, 0), (1, 1), (1, -1)]
        for row in 0..<Board.size {
            for column in 0..<Board.size {
                let start = Position(row: row, column: column)
                for step in steps {
                    let second = start + step
                    let third = second + step
                    if board[start] == piece && board[second] == piece && board[third] == piece {
                        return start
                    }
                }
            }
        }
        return nil
    }
}

func drawing(_ board: Board) -> [String] {
    var lines: [String] = []
    for row in 0..<Board.size {
        var line = ""
        for column in 0..<Board.size {
            line.append(board[Position(row: row, column: column)]?.rawValue ?? ".")
        }
        lines.append(line)
    }
    return lines
}

func text(_ outcome: Outcome) -> String {
    switch outcome {
    case .playing(let next): return "next \(next.rawValue)"
    case let .won(piece, start): return "won \(piece.rawValue) at \(start.row),\(start.column)"
    case .draw: return "draw"
    }
}
