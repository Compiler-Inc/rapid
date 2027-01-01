import Foundation

func clockText(seconds total: Int) -> String {
    let sign = total < 0 ? "-" : ""
    let value = abs(total)
    if value >= 3600 {
        return sign + String(format: "%ld:%02ld:%02ld", value / 3600, value / 60 % 60, value % 60)
    }
    return sign + String(format: "%ld:%02ld", value / 60, value % 60)
}

func table(_ entries: [Entry]) -> String {
    let total = entries.reduce(0) { $0 + $1.amount }
    let lines = entries.map { "\($0.line) \($0.tag)" }
    return lines.joined(separator: "\n") + "\n" + String(format: "sum %+.2f of %ld (%.0f%%)", total, entries.count, 62.5)
}
