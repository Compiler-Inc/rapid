func negate(_ value: inout Int16) {
    value = -value
}

func paint(_ grid: inout Grid) {
    grid[0, 1] = 500
    grid[1, 2] += 30
    negate(&grid[1, 0])
}

func copyRow(_ grid: Grid, from source: Int, to target: Int) -> Grid {
    var result = grid
    result[row: target] = grid[row: source]
    return result
}
