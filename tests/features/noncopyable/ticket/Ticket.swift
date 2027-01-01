struct Ticket: ~Copyable {
    let number: Int
    private var stamps: Int8

    init(number: Int) {
        self.number = number
        self.stamps = 0
        print("issue \(number)")
    }

    deinit {
        print("drop \(number) with \(stamps)")
    }

    borrowing func describe() -> String {
        return "ticket \(number) stamps \(stamps)"
    }

    mutating func stamp(times: Int8) {
        stamps += times
    }

    consuming func redeem() -> Int {
        let value = number * 10 + Int(stamps)
        discard self
        return value
    }
}
