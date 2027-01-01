func product(_ a: Matrix, _ b: Matrix) -> Matrix {
    var out = Matrix(rows: a.rows.count, columns: b.columnCount, filledWith: 0)
    for r in 0..<a.rows.count {
        for c in 0..<b.columnCount {
            for k in 0..<b.rows.count {
                out[r, c] += a[r, k] * b[k, c]
            }
        }
    }
    return out
}

func neighbours(_ m: Matrix, _ row: Int, _ column: Int) -> Int {
    var sum = 0
    for r in (row - 1)...(row + 1) {
        for c in (column - 1)...(column + 1) {
            if r == row && c == column { continue }
            if m.rows.indices.contains(r) && m.rows[r].indices.contains(c) {
                sum += m[r, c]
            }
        }
    }
    return sum
}

func bump(_ m: inout Matrix) {
    m.rows[1].append(-5)
    m.rows[0][0] *= 9
    m.rows.append([42])
}
