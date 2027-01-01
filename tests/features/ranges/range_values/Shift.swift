struct Shift {
    var name: String
    var hours: Range<Int>

    func covers(_ hour: Int) -> Bool {
        return hours.contains(hour)
    }

    func overlap(with other: Shift) -> Range<Int>? {
        guard hours.overlaps(other.hours) else { return nil }
        return hours.clamped(to: other.hours)
    }
}

func closed(_ a: Double, _ b: Double) -> ClosedRange<Double> {
    return a < b ? a...b : b...a
}
