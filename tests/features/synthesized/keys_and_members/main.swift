var board = Board()
let corner = Square(column: "a", row: 1)
print(board.place(.tower(moved: false), at: corner) == nil)
print(board.place(.tower(moved: true), at: Square(column: "a", row: 1)) == .tower(moved: false))
for row in 2...6 {
    _ = board.place(.pawn, at: Square(column: "c", row: Int8(row)))
}
_ = board.place(.crowned(name: "queen of the far side"), at: Square(column: "h", row: 8))
_ = board.place(.tower(moved: true), at: Square(column: "h", row: 1))
print(board.visitedNames())
print(board.piece(at: corner) == .tower(moved: true), board.piece(at: Square(column: "b", row: 1)) == nil)
let tally = board.tally()
print(tally.count, tally[.pawn] ?? 0, tally[.tower(moved: true)] ?? 0, tally[.tower(moved: false)] ?? 0)
print(tally[.crowned(name: "queen of the far side")] ?? 0, tally[.crowned(name: "")] ?? 0)
