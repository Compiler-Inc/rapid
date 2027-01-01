struct Level: Equatable {
    let value: Int

    static let low = Level(value: 1)
    static let high = Level(value: 9)
    static var middle: Level { return Level(value: 5) }
}

enum Signal: Equatable {
    case stop, go(Int)

    static let slow = Signal.go(1)
}

func name(_ level: Level) -> String {
    switch level {
    case .low: return "low"
    case .middle: return "middle"
    case .high: return "high"
    default: return "level \(level.value)"
    }
}
