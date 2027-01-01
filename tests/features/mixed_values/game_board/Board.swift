struct Position {
    var row: Int
    var column: Int

    static func + (left: Position, right: (Int, Int)) -> Position {
        return Position(row: left.row + right.0, column: left.column + right.1)
    }
}

enum Piece: Character {
    case cross = "x"
    case circle = "o"

    var other: Piece { self == .cross ? .circle : .cross }
}

struct Board {
    static let size = 3
    private var cells: [Piece?] = Array(repeating: nil, count: Board.size * Board.size)
    private(set) var moves = 0

    subscript(position: Position) -> Piece? {
        get {
            guard Board.contains(position) else { return nil }
            return cells[position.row * Board.size + position.column]
        }
        set {
            guard Board.contains(position) else { return }
            cells[position.row * Board.size + position.column] = newValue
            moves += newValue == nil ? -1 : 1
        }
    }

    static func contains(_ position: Position) -> Bool {
        return (0..<size).contains(position.row) && (0..<size).contains(position.column)
    }
}
