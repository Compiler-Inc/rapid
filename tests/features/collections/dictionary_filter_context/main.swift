enum Key: String {
    case high, low
}

struct Reading {
    let value: Int

    init?(_ number: Int?) {
        guard let number else { return nil }
        value = number
    }
}

struct Chart {
    let entries: [Key: Reading]

    init(entries: [Key: Reading]) {
        self.entries = entries
    }
}

let chart = Chart(entries: [
    .high: Reading(5),
    .low: Reading(nil),
].compactMapValues { $0 })
print(chart.entries.count, chart.entries[.high]?.value ?? 0)
