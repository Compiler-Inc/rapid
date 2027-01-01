// The caller owns the nested storage for the whole read.
@inline(never)
func suffixCount(_ rows: [[Int]], _ row: Int, _ start: Int?) -> Int {
    let values = rows[row]
    return values.count - start!
}

// A mutation between initialization and use requires an independent value.
@inline(never)
func previous(_ rows: inout [[Int]], _ row: Int, _ rewrite: (inout [Int]) -> Void) -> Int {
    let original = rows[row]
    rewrite(&rows[row])
    return original.count + original[0]
}

@inline(never)
func lengths(_ rows: [[Int]]) -> Int {
    var result = 0
    for i in rows.indices { result += rows[i].count }
    return result
}

var rows = [[4, 7], [], [10, 3, 8]]
precondition(lengths(rows) == 5)
precondition(suffixCount(rows, 2, 1) == 2)
precondition(suffixCount(rows, 1, 0) == 0)
precondition(previous(&rows, 0) { $0 = [99] } == 6)
precondition(previous(&rows, 2) { $0.removeAll() } == 13)
precondition(lengths(rows) == 1 && rows[0][0] == 99)
