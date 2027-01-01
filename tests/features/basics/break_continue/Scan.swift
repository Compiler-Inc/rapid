func scan(_ values: [Int]) -> Int {
    var sum = 0
    for v in values {
        if v < 0 {
            continue
        }
        if v > 100 {
            break
        }
        sum += v
    }
    return sum
}
