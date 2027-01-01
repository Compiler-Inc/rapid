public protocol FloatProto: FloatingPoint {
    var finiteFlag: Bool { get }
}

extension Double: FloatProto {
    public var finiteFlag: Bool { isFinite }
}

extension Float: FloatProto {
    public var finiteFlag: Bool { isFinite }
}

public struct NumPair<R: FloatProto> {
    public var a: R
    public var b: R
    public init(_ a: R, _ b: R) { self.a = a; self.b = b }
    public static func / (lhs: NumPair<R>, rhs: NumPair<R>) -> NumPair<R> {
        NumPair(lhs.a / rhs.a, lhs.b / rhs.b)
    }
    public var finiteFlag: Bool { a.finiteFlag && b.finiteFlag }
}

func checkIntLiteralFloatProtocol() -> (Bool, Bool, Bool, Bool, Bool) {
    let f = NumPair(Float(1), Float(2))
    let q: NumPair<Float> = NumPair(0, 0)
    return (
        NumPair(0, 0).finiteFlag,
        (NumPair(0, 0) / NumPair(0, 0)).finiteFlag,
        (NumPair(1, 1) / NumPair(0, 0)).finiteFlag,
        (NumPair(0, 0) / f).finiteFlag,
        q.finiteFlag
    )
}
