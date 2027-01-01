struct Square: Hashable {
    let column: Character
    let row: Int8
}

enum Piece: Hashable {
    case pawn
    case tower(moved: Bool)
    case crowned(name: String)
}
