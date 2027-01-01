func countdown(from start: Int) -> [Int] {
    var values: [Int] = []
    times(4) { step in
        values.append(start - step)
    }
    return values
}

func verdict(_ score: Int) -> String {
    return choose(score > 50) {
        "passed with \(score)"
    } no: {
        "failed by \(51 - score)"
    }
}

func numbersAbove(_ floor: Int, in list: [Int]) -> [Int] {
    return keep(list) { $0 > floor }
}
