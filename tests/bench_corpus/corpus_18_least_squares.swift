import Darwin

struct Matrix {
    let rows: Int
    let cols: Int
    var values: [Double]

    init(_ rows: Int, _ cols: Int) {
        self.rows = rows
        self.cols = cols
        values = Array(repeating: 0.0, count: rows * cols)
    }

    subscript(row: Int, column: Int) -> Double {
        get { values[row * cols + column] }
        set { values[row * cols + column] = newValue }
    }

    func transposed() -> Matrix {
        var output = Matrix(cols, rows)
        for i in 0..<rows {
            for j in 0..<cols { output[j, i] = self[i, j] }
        }
        return output
    }

    func times(_ rhs: Matrix) -> Matrix {
        precondition(cols == rhs.rows)
        var output = Matrix(rows, rhs.cols)
        for row in 0..<rows {
            for k in 0..<cols {
                let scale = self[row, k]
                for column in 0..<rhs.cols {
                    output[row, column] += scale * rhs[k, column]
                }
            }
        }
        return output
    }

    func cholesky() -> Matrix {
        precondition(rows == cols)
        var lower = Matrix(rows, cols)
        for i in 0..<rows {
            for j in 0...i {
                var x = self[i, j]
                for k in 0..<j { x -= lower[i, k] * lower[j, k] }
                if i == j {
                    precondition(x > 0)
                    lower[i, j] = x.squareRoot()
                } else {
                    lower[i, j] = x / lower[j, j]
                }
            }
        }
        return lower
    }

    // Modified Gram-Schmidt updates the remaining columns after each projection.
    func qr() -> (q: Matrix, r: Matrix) {
        var q = self
        var r = Matrix(cols, cols)
        for j in 0..<cols {
            var sum = 0.0
            for i in 0..<rows { sum += q[i, j] * q[i, j] }
            let norm = sum.squareRoot()
            precondition(norm > 1e-10)
            r[j, j] = norm
            for i in 0..<rows { q[i, j] /= norm }
            for k in (j + 1)..<cols {
                var dot = 0.0
                for i in 0..<rows { dot += q[i, j] * q[i, k] }
                r[j, k] = dot
                for i in 0..<rows { q[i, k] -= dot * q[i, j] }
            }
        }
        return (q, r)
    }

    func solve(_ rhs: Matrix, lower: Bool) -> Matrix {
        precondition(rows == cols && rhs.rows == rows)
        var answer = rhs
        for step in 0..<rows {
            let i = lower ? step : rows - step - 1
            for c in 0..<rhs.cols {
                var x = rhs[i, c]
                for k in 0..<step {
                    let j = lower ? k : rows - k - 1
                    x -= self[i, j] * answer[j, c]
                }
                answer[i, c] = x / self[i, i]
            }
        }
        return answer
    }
}

func design(_ rows: Int, _ columns: Int, seed: UInt32) -> Matrix {
    var matrix = Matrix(rows, columns)
    var random = seed
    for i in matrix.values.indices {
        random = random &* 1664525 &+ 1013904223
        matrix.values[i] = Double(random >> 16) / 32768.0 - 1.0
    }
    return matrix
}

@inline(never)
func fit(_ batches: Int) -> UInt64 {
    var result: UInt64 = 0
    for batch in 0..<batches {
        let x = design(92, 32 + batch % 5, seed: UInt32(batch + 31))
        let y = design(92, 3, seed: UInt32(7 * batch + 19))

        let xt = x.transposed()
        let gram = xt.times(x)
        let l = gram.cholesky()
        let z = l.solve(xt.times(y), lower: true)
        let normal = l.transposed().solve(z, lower: false)

        let factors = x.qr()
        let projection = factors.q.transposed().times(y)
        let direct = factors.r.solve(projection, lower: false)
        for i in direct.values.indices {
            let coefficient = direct.values[i]
            precondition(abs(coefficient - normal.values[i]) < 1e-8)
            let scaled = Int64((coefficient * 1_000_000).rounded())
            result = result &* 65599 ^ UInt64(bitPattern: scaled)
        }
    }
    return result
}

var start = timespec()
var end = timespec()
clock_gettime(CLOCK_MONOTONIC, &start)
let checksum = fit(14)
clock_gettime(CLOCK_MONOTONIC, &end)
let elapsed = (end.tv_sec - start.tv_sec) * 1_000_000_000 + (end.tv_nsec - start.tv_nsec)
print("CHK=\(checksum) NS=\(elapsed)")
