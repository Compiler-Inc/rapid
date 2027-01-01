public final class Boxed {
    public var x: Int
    public init(_ x: Int) { self.x = x }
}

public struct Holder {
    public var a: Int
    public var b: Boxed
}

public func fuzzEntry() -> Int {
    var hs: [Holder] = [Holder(a: 0, b: Boxed(0))]
    let hs2 = hs
    hs[0].b.x = hs[0].b.x &+ 11
    hs[0].a = hs[0].a &+ 99
    return hs[0].a &+ hs2[0].a
}

print(fuzzEntry())
