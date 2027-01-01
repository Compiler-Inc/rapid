public protocol QuotientRing: SignedNumeric where Magnitude: QuotientRing {
    static func /=(a: inout Self, b: Self)
    static func /(a: Self, b: Self) -> Self
}

extension QuotientRing {
    public static func /(a: Self, b: Self) -> Self {
        var result = a
        result /= b
        return result
    }
}

public protocol ScalarValue: FloatingPoint, QuotientRing {}

extension Double: ScalarValue {}
extension Float: ScalarValue {}

@available(macOS 11.0, iOS 14.0, watchOS 7.0, tvOS 14.0, *)
extension Float16: ScalarValue {}

func halfMagnitude<T: QuotientRing>(_ value: T, two: T.Magnitude) -> T.Magnitude {
    value.magnitude / two
}

func ratio<T: ScalarValue>(_ a: T, _ b: T) -> T {
    halfMagnitude(a, two: 2) / b
}
