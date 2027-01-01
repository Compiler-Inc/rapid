public struct EntryKey: Hashable {
    public let text: String
    public init(_ text: String) { self.text = text }
}

public typealias EntryMap = [EntryKey: String]
