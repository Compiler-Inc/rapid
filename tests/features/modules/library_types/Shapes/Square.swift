public protocol Shape {
    var area: Int { get }
}

public struct Square: Shape {
    public var side: Int
    public init(side: Int) { self.side = side }
    public var area: Int { side * side }
}
