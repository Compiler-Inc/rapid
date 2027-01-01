import Foundation

extension Day {
    func start(in calendar: Calendar) -> Date? {
        calendar.date(from: DateComponents(year: year, month: month, day: number))
    }

    func moved(by days: Int, in calendar: Calendar) -> Day? {
        guard let start = start(in: calendar), let moved = calendar.date(byAdding: .day, value: days, to: start) else {
            return nil
        }
        return Day(moved, in: calendar)
    }

    static func between(_ start: Date, _ end: Date, in calendar: Calendar) -> [Day] {
        var days = [Day(start, in: calendar)]
        let last = Day(max(start, end), in: calendar)
        while let current = days.last, current < last, let next = current.moved(by: 1, in: calendar) {
            days.append(next)
        }
        return days
    }

    static func groups(of days: Set<Day>, limit: Int, in calendar: Calendar) -> [[Day]] {
        let newestFirst = days.sorted(by: >)
        var groups: [[Day]] = []
        var current: [Day] = []
        for day in newestFirst {
            var continues = false
            if let previous = current.last, let before = previous.moved(by: -1, in: calendar) {
                continues = before == day
            }
            if !current.isEmpty && (!continues || current.count == limit) {
                groups.append(current)
                current = []
            }
            current.append(day)
        }
        if !current.isEmpty {
            groups.append(current)
        }
        return groups
    }

    static func noon(of day: Day, in calendar: Calendar) -> Date? {
        guard let midnight = day.start(in: calendar) else {
            return nil
        }
        return calendar.date(bySettingHour: 12, minute: 0, second: 0, of: midnight)
    }

    private static func ends(_ days: [Day], in calendar: Calendar) -> (start: Date, end: Date)? {
        guard let newest = days.first, let oldest = days.last else {
            return nil
        }
        guard let before = oldest.moved(by: -1, in: calendar),
              let start = noon(of: before, in: calendar),
              let end = noon(of: newest, in: calendar)
        else {
            return nil
        }
        return (start, end)
    }

    static func seconds(_ days: [Day], in calendar: Calendar) -> Int {
        guard let ends = ends(days, in: calendar) else { return -1 }
        return Int(ends.end.timeIntervalSince(ends.start))
    }
}
