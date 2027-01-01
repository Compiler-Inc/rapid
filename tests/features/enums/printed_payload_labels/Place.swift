public struct Point {
    public let x: Int
    public init(x: Int) { self.x = x }
}

public enum Place {
    case at(point: Point)
    case near(Point)
    case nowhere
}
