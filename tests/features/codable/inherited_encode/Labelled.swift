public class Base {
    public var a = 1
    public init() {}
    public func encode(to e: any Encoder) throws { var c = e.singleValueContainer(); try c.encode("base") }
}
public final class Sub: Base, Encodable { public var b = 2 }
