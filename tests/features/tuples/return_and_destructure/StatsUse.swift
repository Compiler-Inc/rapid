func spread(_ values: [Int]) -> Int {
    let (low, high) = bounds(values)
    return high - low
}

func swapped(_ pair: (Int, String)) -> (String, Int) {
    return (pair.1, pair.0)
}

func fibonacci(_ count: Int) -> [Int] {
    var result: [Int] = []
    var (a, b) = (0, 1)
    for _ in 0..<count {
        result.append(a)
        (a, b) = (b, a + b)
    }
    return result
}

func ending(_ n: Int8) -> String {
    let (_, quarter, _, name) = mixed(n)
    return "\(name):\(quarter)"
}
