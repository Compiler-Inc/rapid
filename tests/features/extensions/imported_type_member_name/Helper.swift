extension Slice {
    internal var _bounds: Range<Index> {
        Range(uncheckedBounds: (startIndex, endIndex))
    }
}

func sliceBoundsCheck() -> String {
    let items = [10, 20, 30, 40]
    let s = Slice(base: items, bounds: 1..<3)
    let b = s._bounds
    return "\(b.lowerBound) \(b.upperBound) \(s.count)"
}
