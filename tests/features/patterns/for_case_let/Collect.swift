func present(_ values: [Int?]) -> [Int] {
    var out: [Int] = []
    for case let value? in values {
        out.append(value)
    }
    return out
}

func tapSum(_ events: [Event]) -> (Int, Int) {
    var sum = (0, 0)
    for case let .tap(x, y) in events {
        sum.0 += x
        sum.1 += y
    }
    return sum
}

func onDiagonal(_ points: [(Int, Int)]) -> Int {
    var count = 0
    for case let (x, y) in points where x == y {
        count += x
    }
    for case (0, let y) in points {
        count += y * 100
    }
    return count
}

func report(_ events: [Event]) -> String {
    return typed(events) + " \(waited(events))"
}
