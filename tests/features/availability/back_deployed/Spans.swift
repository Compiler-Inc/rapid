import Foundation

struct Span: Sendable {
    let start: Date
    let end: Date

    func holds(_ date: Date) -> Bool { date >= start && date <= end }
    func isEmpty() -> Bool { !(end > start) }
}

func latest(_ dates: [Date], not after: Date) -> Date? {
    var found: Date?
    for date in dates where date <= after {
        if let old = found, old >= date { continue }
        found = date
    }
    return found
}
