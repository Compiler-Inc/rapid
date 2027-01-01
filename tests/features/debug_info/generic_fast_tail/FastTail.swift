// Generic tail-forwarding thunks skip allocating a saved-argument array in frame planning;
// debug info emission must still complete without dereferencing missing plan tables.

@inlinable
public var flagEnabled: Bool {
    return true
}

public struct Ring<Element> {
    public static var isCheckingEnabled: Bool {
        flagEnabled
    }
}

extension Numeric where Magnitude: FloatingPoint {
    @inlinable
    public func isClose(
        to other: Self,
        absoluteTolerance: Magnitude,
        relativeTolerance: Magnitude = 0
    ) -> Bool {
        self.isClose(
            to: other,
            absoluteTolerance: absoluteTolerance,
            relativeTolerance: relativeTolerance,
            measure: \.magnitude
        )
    }
}

extension AdditiveArithmetic {
    @inlinable
    public func isClose<Magnitude: FloatingPoint>(
        to other: Self,
        absoluteTolerance: Magnitude,
        relativeTolerance: Magnitude = 0,
        measure: (Self) -> Magnitude
    ) -> Bool {
        if self == other { return true }
        let delta = measure(self - other)
        let scale = max(measure(self), measure(other))
        return delta <= max(absoluteTolerance, scale * relativeTolerance)
    }
}

@inlinable
public func forwardCheck<T>(_ value: T, using check: (T) -> Bool = { _ in false }) -> Bool {
    check(value)
}
