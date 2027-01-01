import Foundation

struct Shift {
    let name: String
    let start: Date
    var length: TimeInterval

    var end: Date {
        return start.addingTimeInterval(length)
    }

    func contains(_ moment: Date) -> Bool {
        return moment >= start && moment < end
    }

    func overlap(with other: Shift) -> TimeInterval {
        let from = max(start, other.start)
        let to = min(end, other.end)
        return max(0, to.timeIntervalSince(from))
    }
}
