import Foundation

struct Roster {
    let origin: Date
    private(set) var shifts: [Shift] = []

    init(origin: Date) {
        self.origin = origin
    }

    mutating func add(_ name: String, hour: Double, hours: Double) {
        shifts.append(Shift(name: name, start: origin + hour * 3600, length: hours * 3600))
    }

    func ordered() -> [String] {
        return shifts.sorted { $0.start < $1.start }.map { $0.name }
    }

    func name(at moment: Date) -> String? {
        return shifts.first { $0.contains(moment) }?.name
    }

    func latestEnd() -> Date {
        return shifts.map { $0.end }.max() ?? .distantPast
    }
}
