var game = Game()
for (row, column) in [(1, 1), (1, 1), (0, 0), (0, 2), (3, 0), (0, 1), (2, 0), (2, 2)] {
    let accepted = game.play(row, column)
    print(row, column, accepted, text(game.outcome))
}
for line in drawing(game.board) {
    print(line)
}
print(game.board.moves)
var full = Game()
for (row, column) in [(0, 0), (0, 1), (0, 2), (1, 1), (1, 0), (1, 2), (2, 1), (2, 0), (2, 2)] {
    _ = full.play(row, column)
}
print(text(full.outcome), drawing(full.board))
