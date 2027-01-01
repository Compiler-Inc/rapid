extension FloatingPoint {
    public func closeTo(
        _ other: Self,
        tolerance: Self = Self.ulpOfOne.squareRoot()
    ) -> Bool {
        let scale = max(abs(self), abs(other), .leastNormalMagnitude)
        return abs(self - other) < scale * tolerance
    }

    public func nearZero(
        threshold: Self = Self.ulpOfOne.squareRoot()
    ) -> Bool {
        abs(self) < threshold
    }
}

protocol Measure {
    static var unit: Self { get }
    func doubled() -> Self
}

extension Measure {
    func scaled(by factor: Self = Self.unit.doubled()) -> Self {
        factor
    }
}

struct Meter: Measure {
    let raw: Int
    static var unit: Meter { Meter(raw: 3) }
    func doubled() -> Meter { Meter(raw: raw * 2) }
}
