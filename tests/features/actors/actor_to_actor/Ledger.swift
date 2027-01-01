actor Ledger {
    private var lines: [String] = []

    func write(_ line: String) -> Int {
        lines.append(line)
        return lines.count
    }

    func all() -> [String] {
        return lines
    }
}
