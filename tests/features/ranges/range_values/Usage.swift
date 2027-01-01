func covering(_ shifts: [Shift], _ hour: Int) -> [String] {
    return shifts.filter { $0.covers(hour) }.map { $0.name }
}

func overlapText(_ a: Shift, _ b: Shift) -> String {
    guard let range = a.overlap(with: b) else { return "none" }
    return "\(range.lowerBound) to \(range.upperBound) = \(range.count)"
}

func clamp(_ value: Double, _ limits: ClosedRange<Double>) -> Double {
    return min(max(value, limits.lowerBound), limits.upperBound)
}

func matches(_ n: Int) -> [Bool] {
    let from = 5...
    let upTo = ..<5
    let through = ...5
    return [from.contains(n), upTo.contains(n), through.contains(n), 5...9 ~= n]
}
