public struct Header: Codable, Equatable, Hashable {
    public var id: Int
    public var name: String
    public var flags: FlagSet

    public init(id: Int, name: String, flags: FlagSet) {
        self.id = id
        self.name = name
        self.flags = flags
    }
}

public enum Payload: Codable, Equatable, Hashable {
    case empty
    case count(Int)
    case label(String, FlagSet)
}
