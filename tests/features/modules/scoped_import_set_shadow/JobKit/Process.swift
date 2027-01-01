public final class Process: Hashable {
    public let id: Int
    public init(_ id: Int) { self.id = id }

    public static func == (lhs: Process, rhs: Process) -> Bool {
        lhs.id == rhs.id
    }

    public func hash(into hasher: inout Hasher) {
        hasher.combine(id)
    }
}
