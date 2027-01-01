extension Int {
    var isEvenNumber: Bool {
        return self % 2 == 0
    }

    func clampedTo(_ low: Int, _ high: Int) -> Int {
        return self < low ? low : (self > high ? high : self)
    }

    mutating func triple() {
        self *= 3
    }

    static let dozen = 12
}

extension Double {
    var halved: Double { self / 2 }

    init(percent: Int) {
        self = Double(percent) / 100
    }
}
