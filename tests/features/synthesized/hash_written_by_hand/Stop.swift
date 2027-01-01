public struct Place { public var x = 1.5 }

public struct Stop: Hashable {
    public let code: String
    public let place: Place
    public init(code: String, place: Place) { self.code = code; self.place = place }
    public static func == (lhs: Stop, rhs: Stop) -> Bool { lhs.code == rhs.code }
    public func hash(into hasher: inout Hasher) { hasher.combine(code) }
}

public final class Node: Hashable {
    let place = Place()
    public init() {}
    public static func == (lhs: Node, rhs: Node) -> Bool { lhs === rhs }
    public func hash(into hasher: inout Hasher) { hasher.combine(ObjectIdentifier(self)) }
}

public enum Way: Hashable {
    case to(Place), stay
    public static func == (lhs: Way, rhs: Way) -> Bool { lhs.hashValue == rhs.hashValue }
}
extension Way {
    public func hash(into hasher: inout Hasher) {
        if case .to(let p) = self { hasher.combine(p.x) } else { hasher.combine(0) }
    }
}
