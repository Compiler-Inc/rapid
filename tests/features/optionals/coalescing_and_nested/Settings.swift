struct Settings {
    var volume: Int?
    var theme: String?
    var overrides: [Int?]
}

final class Log {
    var lines: [String] = []

    func fallback(_ value: Int) -> Int {
        lines.append("fallback \(value)")
        return value
    }
}

func volume(_ user: Settings, _ system: Settings, _ log: Log) -> Int {
    return user.volume ?? system.volume ?? log.fallback(35)
}

func theme(_ user: Settings) -> String {
    return user.theme ?? "a default theme with a long name"
}
