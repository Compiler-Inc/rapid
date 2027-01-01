func triple(_ value: Int) -> Int {
    return value * 3
}

struct Offset {
    let amount: Int

    func apply(_ value: Int) -> Int {
        return value + amount
    }

    static func negate(_ value: Int) -> Int {
        return -value
    }
}

class Tally {
    var total: Int

    init(total: Int) {
        self.total = total
    }

    func add(_ value: Int) -> Int {
        total += value
        return total
    }
}

final class DoubleTally: Tally {
    override func add(_ value: Int) -> Int {
        return super.add(value * 2)
    }
}
