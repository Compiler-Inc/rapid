@_frozen public struct Point {
    public let x: Int
    public let y: Int
}

@_frozen public enum Position {
    case origin
    case at(Point)
}

func evaluate(_ body: @Sendable @escaping () -> Int) -> Int {
    body()
}

func measure(_ offset: Point, from position: Position) -> Int {
    evaluate {
        switch position {
        case .origin: return offset.x
        case .at(let point): return offset.y + point.x
        }
    }
}
