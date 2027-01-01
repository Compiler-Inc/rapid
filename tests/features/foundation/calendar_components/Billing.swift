import Foundation

struct Billing {
    let almanac: Almanac
    let start: Date

    func due(afterMonths months: Int) -> Date {
        return almanac.calendar.date(byAdding: .month, value: months, to: start) ?? start
    }

    func daysUntil(_ date: Date) -> Int {
        return almanac.calendar.dateComponents([.day], from: start, to: date).day ?? -1
    }

    func isWeekend(_ date: Date) -> Bool {
        let weekday = almanac.calendar.component(.weekday, from: date)
        return weekday == 1 || weekday == 7
    }

    func span(to date: Date) -> DateComponents {
        return almanac.calendar.dateComponents([.year, .month, .day], from: start, to: date)
    }
}
