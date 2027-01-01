// One stored property: the runtime has the value witnesses of such a struct.
struct Meter {
    var count: Int

    init(from start: Int) {
        count = start * 2
    }

    func plus(_ other: Meter) -> Int {
        return count + other.count
    }

    mutating func add(_ n: Int) {
        count = count + n
    }
}

func metered(_ n: Int) -> Meter {
    var m = Meter(from: n)
    m.add(1)
    return m
}
