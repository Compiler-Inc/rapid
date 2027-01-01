final class WatchedDial: Dial {
    var history: [Int] = []

    override var level: Int {
        willSet { print("will set \(level) to \(newValue)") }
        didSet {
            history.append(oldValue)
            print("did set \(oldValue) to \(level)")
        }
    }

    override var name: String {
        didSet { print("sub name \(oldValue) -> \(name)") }
    }
}

func adjust(_ dial: Dial) -> Int {
    dial.level = 40
    dial.turn(by: -13)
    dial.name += "!"
    return dial.level
}
