public protocol Named { var name: String { get } }
extension Named { public func encode(to e: any Encoder) throws { var c = e.singleValueContainer(); try c.encode(name) } }
public class Base: Named { public var name = "n"; public init() {} }
public final class Sub: Base, Encodable { public var b = 2 }
