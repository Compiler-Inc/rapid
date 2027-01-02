@inline(never)
func sample(_ log: inout [Int], _ value: Int) -> Int {
    log.append(value)
    return value &* 3
}

@inline(never)
func extend(_ values: inout [Int], _ log: inout [Int], _ x: Int) {
    values += [sample(&log, x)]
    let first = values[0]
    values += [sample(&log, x &+ 1), first, sample(&log, x &+ 2), -1, x]
}

var values = [19]
var log: [Int] = []
for i in 0..<25 {
    let before = values
    extend(&values, &log, i)
    precondition(values.count == before.count + 6 && before.count == 1 + 6 * i)
    precondition(Array(values.suffix(6)) == [i * 3, (i + 1) * 3, 19, (i + 2) * 3, -1, i])
    precondition(Array(log.suffix(3)) == [i, i + 1, i + 2])
}
precondition(log.count == 75)

@inline(never)
func build(_ n: Int) -> [Int] {
    var a: [Int] = []
    for i in 0..<n { a += [i, 1, 2, 3, 4] }
    return a
}

var expected: [Int] = []
for i in 0..<20 {
    let part = [i, 1, 2, 3, 4]
    expected.append(contentsOf: part)
    let actual = build(i + 1)
    precondition(actual == expected && actual.capacity == expected.capacity)
}
print(values.count, log.count)
