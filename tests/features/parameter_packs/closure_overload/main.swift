protocol Token {}
extension Int: Token {}
extension String: Token {}

struct Note { var label: String? }
struct Reply { var text: String }

struct Dispatcher {
    var log: [String] = []
    mutating func register(_ path: String, _ handler: @Sendable @escaping (Note) async throws -> Reply) {
        log.append("plain:\(path)")
    }
    mutating func register<each T: Token>(_ path: String, _ handler: @Sendable @escaping (Note, repeat each T) async throws -> Reply) {
        log.append("lead:\(path)")
    }
    mutating func register<each T: Token>(_ path: String, _ handler: @Sendable @escaping (repeat each T) async throws -> Reply) {
        log.append("pack:\(path)")
    }
}

var d = Dispatcher()
d.register("/a") { note in Reply(text: note.label ?? "none") }
d.register("/b") { (note: Note, tag: String) in Reply(text: tag) }
d.register("/c") { (n: Int, kind: String, unit: String) -> Reply in Reply(text: "\(n) \(kind) \(unit)") }
for line in d.log {
    print(line)
}
