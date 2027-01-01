protocol Field: SignedNumeric {
    static func / (lhs: Self, rhs: Self) -> Self
    static func /= (lhs: inout Self, rhs: Self)
}

extension Field {
    static func / (lhs: Self, rhs: Self) -> Self {
        var r = lhs
        r /= rhs
        return r
    }
}

protocol RefinedFloat: FloatingPoint {
    static func / (lhs: Self, rhs: Self) -> Self
    static func + (lhs: Self, rhs: Self) -> Self
    static prefix func - (x: Self) -> Self
}

protocol RealLike: Field, FloatingPoint {}

extension Float: RealLike, RefinedFloat {}
extension Float16: RealLike, RefinedFloat {}
extension Double: RealLike, RefinedFloat {}

struct Pair<T: RealLike>: Equatable {
    var a: T
    var b: T

    init(_ a: T, _ b: T) {
        self.a = a
        self.b = b
    }

    static func + (lhs: Pair, rhs: Pair) -> Pair { Pair(lhs.a + rhs.a, lhs.b + rhs.b) }
    static func - (lhs: Pair, rhs: Pair) -> Pair { Pair(lhs.a - rhs.a, lhs.b - rhs.b) }
    static func * (lhs: Pair, rhs: Pair) -> Pair { Pair(lhs.a * rhs.a, lhs.b * rhs.b) }
    static func / (lhs: Pair, rhs: Pair) -> Pair { Pair(lhs.a / rhs.a, lhs.b / rhs.b) }
    static prefix func - (p: Pair) -> Pair { Pair(-p.a, -p.b) }
    static func += (lhs: inout Pair, rhs: Pair) { lhs = lhs + rhs }
    static func /= (lhs: inout Pair, rhs: Pair) { lhs = lhs / rhs }
}

func / <T: RealLike>(lhs: Pair<T>, rhs: T) -> Pair<T> {
    Pair(lhs.a / rhs, lhs.b / rhs)
}

protocol BaseOp {
    static func / (lhs: Self, rhs: Self) -> Self
}

protocol SubOp: BaseOp {
    static func / (lhs: Self, rhs: Self) -> Self
}

struct ValOp: SubOp {
    var v: Int
    static func / (lhs: ValOp, rhs: ValOp) -> ValOp { ValOp(v: lhs.v / rhs.v) }
}

protocol ExtBase {}
protocol ExtSub: ExtBase {}
protocol ExtTag {}

extension ExtBase {
    static func / (lhs: Self, rhs: Self) -> Self { lhs }
}
extension ExtSub {
    static func / (lhs: Self, rhs: Self) -> Self { rhs }
}
extension ExtBase where Self: ExtTag {
    static func + (lhs: Self, rhs: Self) -> Self { rhs }
}
extension ExtBase {
    static func + (lhs: Self, rhs: Self) -> Self { lhs }
}

struct PickExt: ExtSub, ExtTag {
    var v: Int
}
