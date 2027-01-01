public protocol Keyed: Equatable { var id: Int { get } }
extension Keyed { public static func == (a: Self, b: Self) -> Bool { a.id == b.id } }
public protocol Row where Self: Keyed { var title: String { get } }
public struct Line: Row { public var id: Int, title: String; public init(_ i: Int, _ t: String) { id = i; title = t } }
