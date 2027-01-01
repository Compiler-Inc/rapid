import Foundation

extension NSAttributedString.Key { static let level = NSAttributedString.Key("level"), note = NSAttributedString.Key("note") }

func attributes(_ level: Int) -> [NSAttributedString.Key: Any] { [.level: level, .note: "n\(level)"] }

func keys(_ all: [NSAttributedString.Key: Any]) -> [String] { all.keys.map { $0.rawValue }.sorted() }

func resources() -> Set<URLResourceKey> { [.isDirectoryKey, .nameKey, .isDirectoryKey] }

func isDirectory(_ path: String) -> Bool? {
    let found = try? FileManager.default.attributesOfItem(atPath: path)
    return (found?[.type] as? FileAttributeType).map { $0 == .typeDirectory }
}

func erased(_ key: NSAttributedString.Key) -> AnyHashable { AnyHashable(key) }

func named(_ value: Any) -> String {
    if let key = value as? NSAttributedString.Key { return "key " + key.rawValue }
    if let text = value as? String { return "text " + text }
    return "other"
}
