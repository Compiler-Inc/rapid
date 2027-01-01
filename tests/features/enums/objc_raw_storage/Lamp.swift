import Foundation

@objc protocol LampOwner {
    func lamp(_ name: String, changedTo signal: Signal, level: Level)
    @objc optional func allowed(_ signal: Signal) -> Only
}

final class Lamp: NSObject {
    @objc dynamic var signal: Signal = .amber
    @objc var level: Level = .middle
    var before: Signal?
    var plain = Plain.b
    weak var owner: LampOwner?

    @objc func turn(to signal: Signal) -> Signal {
        before = self.signal
        self.signal = signal
        owner?.lamp("lamp", changedTo: signal, level: level)
        return before!
    }

    @objc static func brighter(_ level: Level) -> Level {
        level == .high ? .low : .high
    }
}

final class Street: NSObject, LampOwner {
    var log: [String] = []
    func lamp(_ name: String, changedTo signal: Signal, level: Level) {
        log.append("\(name) \(word(signal)) \(describe(level))")
    }
    func allowed(_ signal: Signal) -> Only { .one }
}
