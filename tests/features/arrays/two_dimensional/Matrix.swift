struct Matrix {
    var rows: [[Int]]

    init(rows: Int, columns: Int, filledWith value: Int) {
        self.rows = [[Int]](repeating: [Int](repeating: value, count: columns), count: rows)
    }

    init(_ rows: [[Int]]) {
        self.rows = rows
    }

    subscript(row: Int, column: Int) -> Int {
        get { rows[row][column] }
        set { rows[row][column] = newValue }
    }

    var columnCount: Int { rows.first?.count ?? 0 }
}

func transposed(_ m: Matrix) -> Matrix {
    var out = Matrix(rows: m.columnCount, columns: m.rows.count, filledWith: 0)
    for r in 0..<m.rows.count {
        for c in 0..<m.columnCount {
            out[c, r] = m[r, c]
        }
    }
    return out
}
