func squares(_ values: [Int]) -> [Int] {
    return values.map { $0 * $0 }
}

func large(_ values: [Int]) -> [Int] {
    return values.filter { $0 > 10 }
}
