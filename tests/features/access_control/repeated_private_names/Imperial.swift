private final class Entry {
    let count: Int8
    var label: String?

    init(count: Int8, label: String?) {
        self.count = count
        self.label = label
    }
}

private let factor = -3

private func format(_ entry: Entry) -> String {
    return "imperial \(entry.count) \(entry.label ?? "blank")"
}

fileprivate extension Int {
    func scaled() -> Int { self * factor }
}

private func peek(_ report: MetricReport) -> Int {
    return report.lines().count * 100
}

func imperialLines(_ values: [Int], after report: MetricReport) -> [String] {
    var result: [String] = []
    for value in values {
        let label = value > 9 ? "v\(value)" : nil
        result.append(format(Entry(count: Int8(value.scaled()), label: label)))
    }
    result.append("\(peek(report))")
    return result
}
