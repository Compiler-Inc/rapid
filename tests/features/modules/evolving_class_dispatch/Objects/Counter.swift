open class Counter {
    public var value: Int = 10
    public init() {}
    open func result() -> Int { value }
    public func adjusted() -> Int { result() + 1 }
}
