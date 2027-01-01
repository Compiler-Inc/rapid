func middle(_ values: [Int]) -> ArraySlice<Int> {
    return values[1..<(values.count - 1)]
}

func sum(_ slice: ArraySlice<Int>) -> Int {
    var total = 0
    for value in slice { total += value }
    return total
}

func halves(_ values: [Int]) -> (ArraySlice<Int>, ArraySlice<Int>) {
    let split = values.count / 2
    return (values[..<split], values[split...])
}
