enum Direction: Int {
    case north, east, south, west

    static let start = Direction.south

    var opposite: Direction {
        switch self {
        case .north: return .south
        case .south: return .north
        case .east: return .west
        case .west: return .east
        }
    }

    var isVertical: Bool {
        return self == .north || self == .south
    }

    func turned(right steps: Int) -> Direction {
        return Direction(rawValue: (rawValue + steps) % 4) ?? .north
    }

    mutating func turnLeft() {
        self = turned(right: 3)
    }

    init(degrees: Int) {
        switch degrees {
        case 45..<135: self = .east
        case 135..<225: self = .south
        case 225..<315: self = .west
        default: self = .north
        }
    }
}
