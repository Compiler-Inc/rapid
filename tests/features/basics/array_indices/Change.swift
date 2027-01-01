func doubled(_ values: [Int]) -> [Int] {
    var result = values
    for i in 0..<result.count {
        result[i] = result[i] * 2
    }
    return result
}
