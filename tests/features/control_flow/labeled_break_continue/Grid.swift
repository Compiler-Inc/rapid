struct Position {
    var row: Int
    var column: Int
}

struct Grid {
    var cells: [[Int]]
}

func firstNegative(in grid: Grid) -> Position? {
    var found: Position? = nil
    rows: for row in 0..<grid.cells.count {
        for column in 0..<grid.cells[row].count {
            if grid.cells[row][column] < 0 {
                found = Position(row: row, column: column)
                break rows
            }
        }
    }
    return found
}

func primes(below limit: Int) -> [Int] {
    var result: [Int] = []
    candidates: for n in 2..<limit {
        for p in result {
            if p * p > n { break }
            if n % p == 0 { continue candidates }
        }
        result.append(n)
    }
    return result
}
