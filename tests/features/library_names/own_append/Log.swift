/// Members with the names of Array members, and other meanings.
struct Log {
    var lines: [String] = []
    var total = 0

    mutating func append(_ value: Int) -> Int {
        total += value * 2
        return total
    }
    mutating func append(_ text: String, times: Int) {
        for _ in 0..<times { lines.append(text) }
    }
    mutating func insert(_ text: String, at place: String) {
        lines.append(place + ":" + text)
    }
    mutating func removeAll() -> String {
        let kept = lines.joined(separator: ",")
        lines = ["removed"]
        return kept
    }
    var count: String { "\(lines.count) lines" }
    var isEmpty: Int { total }
}

func fill() -> [String] {
    var log = Log()
    let first = log.append(4)
    let second = log.append(5)
    log.append("a", times: 2)
    log.insert("b", at: "end")
    let before = log.count
    let kept = log.removeAll()
    return ["\(first) \(second)", before, kept, log.count, "\(log.isEmpty)"]
}
