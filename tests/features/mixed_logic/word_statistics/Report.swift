func report(_ lines: [String]) -> [String] {
    var statistics = Statistics()
    for line in lines {
        guard !line.hasPrefix("#") else { continue }
        statistics.add(line)
    }
    guard let average = statistics.averageLength else {
        return ["nothing to count"]
    }
    var out = ["\(statistics.total) words, \(statistics.counts.count) different, average \(average)"]
    for (place, entry) in statistics.top(3).enumerated() {
        let mark = switch entry.count {
        case 1: "once"
        case 2: "twice"
        default: "\(entry.count) times"
        }
        out.append("\(place + 1). \(entry.word) \(mark)")
    }
    out.append("longest \(statistics.longest)")
    return out
}
