extension Box where T == Int {
    @inlinable public func scaledTotal(factor: Int) -> Int {
        var total = 0
        for i in 0..<count {
            total += scaleValue(element(at: i), factor: factor)
        }
        return total
    }

    @inlinable public func mappedBoxes(factor: Int) -> Box<String> {
        let labels = storage.map { formatTag($0, factor: factor) }
        return Box<String>(labels)
    }
}

@usableFromInline
internal func formatTag(_ value: Int, factor: Int) -> String {
    "v\(value * factor)"
}

extension Box: Summarizable where T: CustomStringConvertible {
    public func summary() -> String {
        storage.map { "\($0)" }.joined(separator: ",")
    }
}
