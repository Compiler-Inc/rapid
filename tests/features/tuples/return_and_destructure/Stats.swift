func bounds(_ values: [Int]) -> (low: Int, high: Int) {
    var low = values[0]
    var high = values[0]
    for value in values {
        if value < low { low = value }
        if value > high { high = value }
    }
    return (low, high)
}

func divide(_ a: Int, by b: Int) -> (Int, Int) {
    return (a / b, a % b)
}

func mixed(_ n: Int8) -> (Int8, Double, Bool, String) {
    return (n, Double(n) / 4, n > 0, "n\(n)")
}
