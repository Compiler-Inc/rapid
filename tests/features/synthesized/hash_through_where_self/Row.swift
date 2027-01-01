public protocol Keyed: Hashable { var id: Int { get } }
extension Keyed {
    public static func == (a: Self, b: Self) -> Bool { a.id == b.id }
    public func hash(into h: inout Hasher) { h.combine(id) }
}
public protocol Row where Self: Keyed { var title: String { get } }
public struct Line: Row, Sendable {
    public var id: Int, title: String
    public init(_ i: Int, _ t: String) { id = i; title = t }
}
