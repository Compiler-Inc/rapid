struct Dial {
    var position: Int16
    var locked: Bool
    var turns: Int

    func isFree(_ limit: Int) -> Bool {
        return !locked && turns < limit
    }

    mutating func turn() {
        turns += 1
        locked = turns > 2
    }
}
