func sumUInts(_ xs: [UInt]) -> UInt {
    var total: UInt = 0
    for x in xs { total += x }
    return total
}

func run() {
    let rows: [[UInt]] = (0..<4).map { [1, $0] }
    let sums = (0..<4).map { sumUInts([10, $0]) }
    let ints = (0..<4).map { $0 + 2 }
    print(rows.count)
    print(rows[3][1])
    print(sums[2])
    print(ints[3])
}
