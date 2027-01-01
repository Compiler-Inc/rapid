func bounds(_ values: [Int]) -> (low: Int, high: Int)? {
    guard var low = values.first else { return nil }
    var high = low
    for value in values {
        if value < low { low = value }
        if value > high { high = value }
    }
    return (low, high)
}

func divide(_ value: Int, by divisor: Int) -> (Int, Int) {
    return (value / divisor, value % divisor)
}

func profile(_ name: String) -> (name: String, size: Int8, ratio: Double, long: Bool, first: Character?) {
    let count = name.count
    return (name + ".", Int8(count), Double(count) / 4, count > 5, name.first)
}
