public struct SBox {
    public var x: Int
    public init(x: Int) { self.x = x }
    public mutating func bump() { x += 1 }
}

public struct Inner {
    public var box: SBox?
    public init(box: SBox?) { self.box = box }
}

public enum Single<T> {
    case wrap(T)
    case empty
}

public final class ChainClass {
    public let a: String?
    public let b: String?
    public let n: Int
    public init(_ x: String?, _ y: String?) {
        a = x
        b = y
        n = a?.count ?? b?.count ?? -1
    }
    public convenience init(flag: Bool) {
        self.init(flag ? "abcd" : nil, "xy")
        _ = a?.count
    }
}

public struct ChainStruct {
    public var b: SBox?
    public var nested: Inner?
    public init(_ v: SBox?, _ n: Inner?) {
        b = v
        b?.x = 10
        b?.bump()
        nested = n
        nested?.box?.x = 20
        nested?.box?.bump()
    }
    public init(delegating: Int) {
        self.init(SBox(x: delegating), nil)
        b?.bump()
    }
}

public struct ForcedStruct {
    public var b: SBox?
    public let n: Int
    public init(_ v: SBox) {
        b = v
        b!.bump()
        n = b!.x
    }
}

public struct ImplicitNilStruct {
    public var b: SBox?
    public init() {
        b?.x = 5
    }
}

public struct GenericSingle<T> {
    public let s: Single<T>
    public let ok: Bool
    public init(_ v: Single<T>) {
        s = v
        if case .wrap(_) = s { ok = true } else { ok = false }
    }
}

public struct GenericTupleOpt<T> {
    public var opt: (T, Int)?
    public init(_ v: (T, Int)?) {
        opt = v
        opt?.1 = 42
    }
}

public func localDelayedOptional(_ cond: Bool) -> Int {
    let a: String?
    if cond { a = "hello" } else { a = nil }
    var b: SBox?
    if cond { b = SBox(x: 3) } else { b = nil }
    b?.bump()
    return (a?.count ?? 0) + (b?.x ?? 0)
}
