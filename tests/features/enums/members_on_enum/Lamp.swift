enum Lamp {
    case off
    case on(level: Int)

    var level: Int {
        if case .on(let level) = self { return level }
        return 0
    }

    mutating func toggle() {
        switch self {
        case .off: self = .on(level: 70)
        case .on: self = .off
        }
    }

    mutating func dim(by amount: Int) {
        guard case .on(let level) = self else { return }
        self = level > amount ? .on(level: level - amount) : .off
    }
}

func walk(_ degrees: [Int]) -> [Direction] {
    var result: [Direction] = []
    for value in degrees {
        var direction = Direction(degrees: value)
        direction.turnLeft()
        result.append(direction)
    }
    return result
}
