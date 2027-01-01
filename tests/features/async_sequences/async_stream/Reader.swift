func readTicks(_ count: Int) async -> [String] {
    var lines: [String] = []
    for await tick in ticks(count) {
        lines.append("\(tick.number) \(tick.name ?? "unnamed") \(tick.level)")
    }
    lines.append("end \(count)")
    return lines
}

func joined(_ words: [String]) async -> String {
    var text = ""
    for await word in echo(words) {
        text = text.isEmpty ? word : word + "-" + text
    }
    return text
}
