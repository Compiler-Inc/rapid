// Cross empty inner collections, including at either end.
@inline(never)
func verifyPositions(_ rows: [[Int]], _ expected: [Int]) {
    let flat = rows.joined()
    var left = flat.startIndex
    var i = 0
    while true {
        var right = flat.startIndex
        var j = 0
        while true {
            precondition(flat.distance(from: left, to: right) == j - i)
            if right == flat.endIndex { break }
            precondition(flat[right] == expected[j])
            right = flat.index(after: right)
            j += 1
        }
        precondition(j == expected.count)
        if left == flat.endIndex { break }
        left = flat.index(after: left)
        i += 1
    }
    precondition(i == expected.count)
}

verifyPositions([], [])
verifyPositions([[], [], []], [])
verifyPositions([[4]], [4])
verifyPositions([[], [7, 8], [], [2], [9, 2, 0], []], [7, 8, 2, 9, 2, 0])
