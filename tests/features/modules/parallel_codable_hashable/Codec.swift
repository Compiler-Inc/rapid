public struct FlagSet: Codable, Equatable, Hashable {
    public var raw: Int
    public init(raw: Int) { self.raw = raw }
}

public enum Tag: String, Codable, Equatable, Hashable, CaseIterable {
    case alpha
    case beta
    case gamma
}

public func uniqueCount(_ items: [Envelope]) -> Int {
    Set(items).count
}
