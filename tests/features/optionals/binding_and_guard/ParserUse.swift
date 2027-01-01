func describe(_ text: String) -> String {
    guard let number = digit(text) else {
        return "\(text): not a digit"
    }
    if let result = half(number) {
        return "\(text): \(number) \(result)"
    } else {
        return "\(text): \(number) has no half"
    }
}

func both(_ first: String, _ second: String) -> Int {
    if let a = digit(first), let b = digit(second), a != b {
        return a * 100 + b
    }
    return -1
}

func countShort(_ names: [String]) -> Int {
    var total = 0
    for name in names {
        guard let name = shortName(name), !name.isEmpty else { continue }
        total += name.count
    }
    return total
}

func drain(_ start: Int?) -> [Int] {
    var current = start
    var seen: [Int] = []
    while let value = current {
        seen.append(value)
        current = value > 3 ? value - 3 : nil
    }
    return seen
}
