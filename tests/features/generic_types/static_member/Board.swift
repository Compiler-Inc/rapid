func checkers(size: Int) -> Grid<Bool> {
    var board = Grid<Bool>.filled(with: false, columns: size, rows: size)
    for row in 0..<size {
        for column in 0..<size where (row + column) % 2 == 0 {
            board[column, row] = true
        }
    }
    return board
}

func names() -> Grid<String> {
    var grid = Grid<String>.filled(with: "-", columns: 3, rows: 1)
    grid[1, 0] = "centre"
    return grid + Grid<String>.filled(with: "below", columns: 3, rows: 1)
}

func strides() -> [Int] {
    return [Grid<Int8>.bytesPerCell, Grid<Double>.bytesPerCell, Grid<String>.bytesPerCell]
}
