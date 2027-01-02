@inline(never)
func copies(_ start: [Int], _ count: Int, _ x: Int) -> [Int] {
    var result = start
    for _ in 0..<count { result.append(x) }
    return result
}

@inline(never)
func indices(_ lo: Int, _ hi: Int, _ size: Int) -> [Int] {
    var result = [13, 17]
    result.reserveCapacity(size)
    for i in lo..<hi { result.append(i) }
    return result
}

@inline(never)
func repeated(_ n: Int) -> [Int] {
    var result = [Int]()
    result.reserveCapacity(n)
    for _ in 0..<n { result.append(-7) }
    return result
}

@inline(never)
func prefix(_ n: Int, _ stop: Int) -> [Int] {
    var result = [Int]()
    for i in 0..<n {
        if i == stop { break }
        result.append(i ^ 5)
    }
    return result
}

var initial = [3, 1, 4]
initial.reserveCapacity(80)
for n in 0...35 {
    let saved = initial
    let full = copies(initial, n, 81)
    precondition(initial == [3, 1, 4] && saved == initial)
    precondition(full == [3, 1, 4] + Array(repeating: 81, count: n))
    precondition(repeated(n) == Array(repeating: -7, count: n))
    for lo in [Int.min, -9, 8, Int.max - 35] {
        var expected = [13, 17]
        var i = 0
        while i < n {
            expected.append(lo + i)
            i += 1
        }
        precondition(indices(lo, lo + n, n + 2) == expected)
        precondition(indices(lo, lo + n, 3) == expected)
    }
}
precondition(prefix(9, 3) == [5, 4, 7])
print(copies([], 5, -3), indices(-3, 2, 10))
