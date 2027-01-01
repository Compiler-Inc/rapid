open class Shape {
    public var size: Int
    let inside = "in"
    private var kept = 2
    public init(size: Int) { self.size = size }
    open func area() -> Int { size * size }
    private func own() -> Int { kept }
    public func twice() -> Int { area() * own() }
    deinit { print("gone", inside) }
}
