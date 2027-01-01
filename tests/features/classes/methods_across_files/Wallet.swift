class Wallet {
    var cents: Int
    let holder: String

    init(holder: String, cents: Int) {
        self.holder = holder
        self.cents = cents
    }

    func add(_ amount: Int) -> Wallet {
        cents += amount
        return self
    }

    func spend(_ amount: Int, on item: String) -> Bool {
        guard canSpend(amount) else {
            print("\(holder) cannot buy \(item)")
            return false
        }
        cents -= amount
        print("\(holder) bought \(item)")
        return true
    }

    func share(with other: Wallet, percent: Double) -> Double {
        let part = Int(Double(cents) * percent / 100)
        cents -= part
        other.cents += part
        return percent * 2
    }
}
