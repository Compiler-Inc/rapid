func total(_ values: [Int]) -> Int {
    var sum = 0
    for v in values {
        sum += v
    }
    return sum
}

func last(_ values: [Int]) -> Int {
    return values[values.count - 1]
}
