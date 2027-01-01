class Meter {
    let unit: String
    @Logged var reading: Int

    init(unit: String, start: Int, journal: Journal) {
        self.unit = unit
        self._reading = Logged(wrappedValue: start, unit, journal)
    }

    func advance(_ n: Int) -> Int {
        reading += n
        return reading
    }
}

final class DoubleMeter: Meter {
    override func advance(_ n: Int) -> Int {
        return super.advance(n * 2) + 1000
    }
}

func total(of values: [Int], journal: Journal) -> Int {
    @Logged("sum", journal) var sum: Int = 100
    for value in values where value != 0 {
        sum += value
    }
    return sum
}
