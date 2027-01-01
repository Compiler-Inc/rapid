open class Node: Codable { public var n: Int; public init(_ n: Int) { self.n = n } }
public struct Holder<T: Node>: Codable { public var t: T; public init(_ t: T) { self.t = t } }
