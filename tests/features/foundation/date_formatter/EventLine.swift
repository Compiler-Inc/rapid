import Foundation

struct EventLine {
    let title: String
    let date: Date
}

func render(_ event: EventLine, day: Stamp, time: Stamp) -> String {
    return "\(day.text(event.date)) at \(time.text(event.date)): \(event.title)"
}

func parseLine(_ line: String, with stamp: Stamp) -> EventLine? {
    let parts = line.split(separator: "|", maxSplits: 1)
    guard parts.count == 2, let date = stamp.date(String(parts[0])) else { return nil }
    return EventLine(title: String(parts[1]), date: date)
}
