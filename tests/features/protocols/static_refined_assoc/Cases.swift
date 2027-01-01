public protocol BaseNum: FloatingPoint { }

public protocol RefinedNum: BinaryFloatingPoint
where Exponent: FixedWidthInteger,
      RawSignificand: FixedWidthInteger { }

public protocol CombinedNum: BaseNum, RefinedNum { }

extension Double: BaseNum, RefinedNum, CombinedNum { }

extension BaseNum where Self: RefinedNum {
    static func pickInRange() -> Self {
        var g = SystemRandomNumberGenerator()
        return Self.random(in: 2 ..< 4, using: &g)
    }

    static func exponentBits() -> Int {
        Self.Exponent.bitWidth
    }
}

extension CombinedNum {
    static func pickCombined() -> Self {
        var g = SystemRandomNumberGenerator()
        return Self.random(in: 2 ..< 4, using: &g)
    }

    static func combinedExponentBits() -> Int {
        Self.Exponent.bitWidth
    }
}
