public protocol Model: Codable { var n: Int { get } }
open class Base: Codable { public var n: Int; public init(_ n: Int) { self.n = n } }
public final class Item: Base, Model { }
