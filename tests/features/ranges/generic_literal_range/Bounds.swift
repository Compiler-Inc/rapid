func inSmallRange<IntType>(_ value: IntType) -> Bool
    where IntType: UnsignedInteger & ExpressibleByIntegerLiteral
{
    guard (0..<64).contains(value) else {
        return false
    }
    return true
}

func inClosedRange<T: Comparable & ExpressibleByIntegerLiteral>(_ value: T) -> Bool {
    return (0...64).contains(value)
}

func isZeroBound<T: BinaryInteger>(_ value: T) -> Bool {
    return (0..<64).lowerBound == value
}
