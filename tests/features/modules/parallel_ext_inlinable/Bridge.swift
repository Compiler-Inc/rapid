public struct WrapperBox<Value> {
    public var inner: Box<Value>
    public init(_ values: [Value]) { self.inner = Box(values) }
}

extension WrapperBox where Value == Int {
    @inlinable public func digest() -> String {
        let labels = inner.mappedBoxes(factor: 2)
        return "\(inner.scaledTotal(factor: 3))|\(labels.summary())"
    }
}
