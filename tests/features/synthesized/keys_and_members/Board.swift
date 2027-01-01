struct Board {
    private var pieces: [Square: Piece] = [:]
    private var visited: Set<Square> = []

    init() {}

    mutating func place(_ piece: Piece, at square: Square) -> Piece? {
        visited.insert(square)
        return pieces.updateValue(piece, forKey: square)
    }

    func piece(at square: Square) -> Piece? {
        return pieces[square]
    }

    func visitedNames() -> [String] {
        return visited.map { "\($0.column)\($0.row)" }.sorted()
    }

    func tally() -> [Piece: Int] {
        var result: [Piece: Int] = [:]
        for piece in pieces.values {
            result[piece, default: 0] += 1
        }
        return result
    }
}
