import Foundation

@objc enum Signal: Int32 {
    case red = -3
    case amber
    case green = 40
    case blue
}

@objc enum Level: UInt8 {
    case low = 0xF0, middle, high = 0xFF
}

@objc enum Only: Int {
    case one = 9
}

@objc enum Plain: Int {
    case a, b, c
}

enum Mixed {
    case signal(Signal)
    case level(Level)
    case nothing
    case all
}

struct Pair {
    var level: Level
    var signal: Signal?
    var only: Only
}

func word(_ signal: Signal) -> String {
    switch signal {
    case .red: return "red"
    case .amber: return "amber"
    case .green: return "green"
    case .blue: return "blue"
    }
}

func isHigh(_ level: Level) -> Bool {
    if case .high = level { return true }
    return false
}

func describe(_ level: Level) -> String {
    switch level {
    case .low: return "low"
    case .high: return "high"
    default: return "raw \(level.rawValue)"
    }
}

func describe(_ mixed: Mixed) -> String {
    switch mixed {
    case .signal(.green): return "go"
    case .signal(let signal): return word(signal)
    case .level(let level): return describe(level)
    case .nothing: return "nothing"
    case .all: return "all"
    }
}
