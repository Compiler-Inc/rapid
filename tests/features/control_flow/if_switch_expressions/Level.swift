enum Level: Int {
    case low = 3
    case middle = 20
    case high = 700
}

func level(for value: Int) -> Level {
    if value < 10 { .low } else if value < 100 { .middle } else { .high }
}

func label(_ level: Level) -> String {
    switch level {
    case .low: "low"
    case .middle: "in the middle of the scale"
    case .high: "high"
    }
}

func weight(_ level: Level, doubled: Bool) -> Double {
    let base = switch level {
    case .low: 0.5
    case .middle: 1.25
    case .high: -8.0
    }
    let factor: Double = if doubled { 2 } else { 1 }
    return base * factor
}
