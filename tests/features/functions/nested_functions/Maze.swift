func countPaths(rows: Int, columns: Int, blocked: [Int]) -> (paths: Int, visits: Int) {
    var visits = 0

    func isBlocked(_ row: Int, _ column: Int) -> Bool {
        return blocked.contains(row * columns + column)
    }

    func walk(_ row: Int, _ column: Int) -> Int {
        visits += 1
        if row >= rows || column >= columns || isBlocked(row, column) { return 0 }
        if row == rows - 1 && column == columns - 1 { return 1 }
        return walk(row + 1, column) + walk(row, column + 1)
    }

    let paths = walk(0, 0)
    return (paths, visits)
}
