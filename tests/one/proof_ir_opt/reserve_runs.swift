@inline(never)
func repeats(_ length: Int, _ lo: Int, _ hi: Int) -> Int {
    let block = repeatElement(-7, count: length)
    var values = [Int]()
    for _ in lo..<hi { values += block }
    return values.count
}

@inline(never)
func steps(_ end: Int, _ step: Int, _ rounds: Int) -> Int {
    let block = stride(from: 2, to: end, by: step)
    var values = [Int]()
    for _ in 0..<rounds { values.append(contentsOf: block) }
    return values.count
}

@inline(never)
func retain(_ n: Int) -> [Int] {
    let block = repeatElement(n, count: 3)
    var values = [Int]()
    for _ in 0..<n { values += block }
    return values
}

for i in 0...12 {
    precondition(repeats(i, -3, 5) == 8 * i)
    precondition(repeats(13, i, i) == 0)
    precondition(steps(7, 1, i) == 5 * i)
    precondition(steps(7, 2, i) == 3 * i)
    precondition(steps(-5, -2, i) == 4 * i)
    precondition(steps(-5, 1, i) == 0)
    precondition(retain(i) == Array(repeating: i, count: 3 * i))
}
print(repeats(11, -3, 4), steps(31, 1, 17))
