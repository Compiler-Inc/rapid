public class Link {
    public var steps = 0

    @usableFromInline weak var next: Link? {
        willSet { steps += newValue == nil ? 1 : 2 }
        didSet { steps += oldValue == nil ? 4 : 8 }
    }

    public init() {}
}

public struct Tally {
    public private(set) var writes = 0
    @usableFromInline var value = 0 {
        didSet { writes += 1 }
    }

    public init() {}
}
