import Foundation

let almanac = Almanac()
let start = almanac.day(2024, 1, 31, hour: 15)
print(start.timeIntervalSince1970, almanac.text(start))
let billing = Billing(almanac: almanac, start: start)
for months in [1, 2, 13, -2] {
    let due = billing.due(afterMonths: months)
    print(months, almanac.text(due), billing.daysUntil(due), billing.isWeekend(due))
}
let span = billing.span(to: almanac.day(2026, 4, 5, hour: 15))
print(span.year ?? 0, span.month ?? 0, span.day ?? 0, span.hour == nil)
print(almanac.text(almanac.calendar.startOfDay(for: start)))
print(almanac.calendar.isDate(start, inSameDayAs: almanac.day(2024, 1, 31)))
