public struct D0 { public var s: String; public var n: Int }
public struct D1 { public var d: D0 }
public struct D2 { public var d: D1 }
public struct D3 { public var d: D2 }
public struct D4 { public var d: D3 }
public struct D5 { public var d: D4 }
public struct D6 { public var d: D5 }
public struct D7 { public var d: D6 }
public struct D8 { public var d: D7 }
public struct D9 { public var d: D8 }
public struct D10 { public var d: D9 }
public struct D11 { public var d: D10 }
public final class Holder {
    public var d: D11
    public init(d: D11) { self.d = d }
}
