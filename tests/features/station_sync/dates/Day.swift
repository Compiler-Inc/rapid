import Foundation

struct Day: Hashable, Comparable, Codable, Sendable {
    let year: Int
    let month: Int
    let number: Int

    static var utc: Calendar {
        var calendar = Calendar(identifier: .gregorian)
        calendar.timeZone = TimeZone(secondsFromGMT: 0) ?? .current
        return calendar
    }

    init(year: Int, month: Int, number: Int) {
        self.year = year
        self.month = month
        self.number = number
    }

    init(_ date: Date, in calendar: Calendar) {
        let parts = calendar.dateComponents([.year, .month, .day], from: date)
        year = parts.year ?? 0
        month = parts.month ?? 0
        number = parts.day ?? 0
    }

    init?(text: String) {
        let parts = text.split(separator: "/")
        guard parts.count == 3, let year = Int(parts[0]), let month = Int(parts[1]), let number = Int(parts[2]) else {
            return nil
        }
        self.init(year: year, month: month, number: number)
    }

    var text: String {
        let tail = number < 10 ? "0\(number)" : "\(number)"
        return "\(year)/\(month)/\(tail)"
    }

    static func < (lhs: Day, rhs: Day) -> Bool {
        if lhs.year != rhs.year {
            return lhs.year < rhs.year
        }
        if lhs.month != rhs.month {
            return lhs.month < rhs.month
        }
        return lhs.number < rhs.number
    }
}
