private struct Entry {
    var value: Double
    var name: String
}

private let factor = 2.5

private func format(_ entry: Entry) -> String {
    return "metric \(entry.name) \(entry.value)"
}

fileprivate extension Int {
    func scaled() -> Double { Double(self) * factor }
}

final class MetricReport {
    private var entries: [Entry] = []
    fileprivate var hidden = 11

    func add(_ name: String, _ value: Int) {
        entries.append(Entry(value: value.scaled(), name: name))
        hidden += 1
    }

    func lines() -> [String] {
        return entries.map { format($0) } + ["\(peek(self))"]
    }
}

private func peek(_ report: MetricReport) -> Int {
    return report.hidden
}
