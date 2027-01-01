func spread(_ values: [Int]) -> Int {
    guard let (low, high) = bounds(values) else { return -1 }
    return high - low
}

func clockText(_ seconds: Int) -> String {
    let (minutes, rest) = divide(seconds, by: 60)
    let (hours, left) = divide(minutes, by: 60)
    return "\(hours)h \(left)m \(rest)s"
}

func profileLine(_ name: String) -> String {
    let result = profile(name)
    let letter = result.first.map { String($0) } ?? "none"
    return "\(result.name) \(result.size) \(result.ratio) \(result.long) \(letter)"
}
