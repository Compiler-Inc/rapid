func numbered(_ lines: [String]) -> [String] {
    var out: [String] = []
    for (index, line) in lines.enumerated() {
        out.append("\(index + 1): \(line)")
    }
    return out
}

func dot(_ a: [Double], _ b: [Double]) -> Double {
    var sum = 0.0
    for (x, y) in zip(a, b) {
        sum += x * y
    }
    return sum
}

func indexOfLargest(_ values: [Int]) -> Int? {
    return values.enumerated().max { $0.element < $1.element }?.offset
}
