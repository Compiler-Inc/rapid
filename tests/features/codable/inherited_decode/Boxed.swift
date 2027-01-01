public class Base { public var a = 1; public init() {}
    public required init(from d: any Decoder) throws { a = try d.singleValueContainer().decode(Int.self) * 10 } }
public final class Sub: Base, Decodable { public var b = 2 }
