func firstSquares(divisibleBy n: Int, _ count: Int) -> [Int] {
    return Array((1...).lazy.map { $0 * $0 }.filter { $0 % n == 0 }.prefix(count))
}

func powers(below limit: Int) -> [Int] {
    return Array(sequence(first: 3, next: { $0 * 3 }).prefix(while: { $0 < limit }))
}

func labels(_ values: [Int]) -> String {
    let chain = values.lazy.filter { $0 != 0 }.map { "<\($0)>" }
    var out = ""
    for label in chain {
        out += label
    }
    return out
}

func compare(_ values: [Int]) -> String {
    let recorder = Recorder()
    let lazyResult = firstBig(values, recorder) ?? -1
    let lazyCalls = recorder.reset()
    let eagerResult = eagerBig(values, recorder) ?? -1
    return "\(lazyResult) \(lazyCalls) \(eagerResult) \(recorder.reset())"
}
