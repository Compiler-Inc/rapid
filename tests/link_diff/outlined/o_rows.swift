public final class Owner {
    public let id: Int
    public init(id: Int) { self.id = id }
}

public struct Row {
    public var tags: [Int]
    public var name: String
    public var owner: Owner?
    public init(tags: [Int], name: String, owner: Owner?) {
        self.tags = tags
        self.name = name
        self.owner = owner
    }
}
