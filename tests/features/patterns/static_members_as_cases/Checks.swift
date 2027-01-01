func text(_ signal: Signal) -> String {
    switch signal {
    case .stop: return "stop"
    case .slow: return "slow"
    case .go(let speed): return "go \(speed)"
    }
}

func isHigh(_ level: Level) -> Bool {
    if case .high = level { return true }
    return false
}

func maybe(_ signal: Signal?) -> String {
    switch signal {
    case .stop: return "stop"
    case .go(3): return "three"
    case .go: return "go"
    case .none: return "nothing"
    }
}

func inOptional(_ level: Level?) -> String {
    switch level {
    case .low?: return "low"
    case .some(.high): return "high"
    case nil: return "nothing"
    default: return "other"
    }
}

func pair(_ first: Level, _ second: Signal) -> Int {
    switch (first, second) {
    case (.low, .stop): return 1
    case (.high, .slow), (.middle, _): return 2
    default: return 3
    }
}
