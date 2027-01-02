@inline(never)
func countMatches(_ start: Int, _ end: Int, _ skip: Int) -> [Int] {
    var trace: [Int] = []
    let filtered = (start..<end).lazy.filter { value in
        trace.append(value)
        return value != skip
    }
    let a = Array(filtered).count
    let b = Array(filtered).count
    trace += [a, b]
    return trace
}

@inline(never)
func matchingRows(_ rows: [[Int]], _ target: Int) -> Int {
    let selected = rows.lazy.filter { $0.first == target }
    return Array(selected).count
}

precondition(countMatches(-2, 2, 0) == [-2, -1, 0, 1, -2, -1, 0, 1, 3, 3])
precondition(countMatches(9, 9, 7) == [0, 0])
precondition(countMatches(Int.max - 1, Int.max, Int.max - 1) == [Int.max - 1, Int.max - 1, 0, 0])
precondition(matchingRows([[], [4, 1], [8], [4]], 4) == 2)
precondition(matchingRows([], 0) == 0)
print("ok")
