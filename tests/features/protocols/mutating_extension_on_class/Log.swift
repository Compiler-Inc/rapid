protocol LogProtocol {
    var entries: [String] { get set }
}

extension LogProtocol {
    mutating func append(_ other: LogProtocol) {
        self.entries.append(contentsOf: other.entries)
    }
}

final class Log: LogProtocol {
    var entries: [String] = []
}
