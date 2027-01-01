import Accelerate

protocol Quotient {
    static func / (lhs: Self, rhs: Self) -> Self
    static func /= (lhs: inout Self, rhs: Self)
}

extension Quotient {
    static func / (lhs: Self, rhs: Self) -> Self {
        var r = lhs
        r /= rhs
        return r
    }
}

protocol QuotientPlain {
    static func / (lhs: Self, rhs: Self) -> Self
}

extension Float: Quotient, QuotientPlain {}
extension Float16: Quotient, QuotientPlain {}
extension Double: Quotient, QuotientPlain {}

struct CustomQuotient: Quotient {
    var value: Int
    static func /= (lhs: inout CustomQuotient, rhs: CustomQuotient) {
        lhs.value /= rhs.value
    }
}
