struct Grid {
    let rows: Int
    let columns: Int
    var cells: [Int16]
    var writes = 0

    init(rows: Int, columns: Int, fill: Int16) {
        self.rows = rows
        self.columns = columns
        cells = Array(repeating: fill, count: rows * columns)
    }

    subscript(row: Int, column: Int) -> Int16 {
        get {
            return cells[row * columns + column]
        }
        set {
            cells[row * columns + column] = newValue
            writes += 1
        }
    }

    subscript(row row: Int) -> [Int16] {
        get {
            return Array(cells[(row * columns)..<((row + 1) * columns)])
        }
        set(values) {
            for column in 0..<columns {
                self[row, column] = values[column]
            }
        }
    }
}
