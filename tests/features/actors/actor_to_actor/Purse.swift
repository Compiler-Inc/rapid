enum PurseError: Error {
    case short(Int)
}

actor Purse {
    nonisolated let owner: String
    private var coins: Int
    private let ledger: Ledger

    init(owner: String, coins: Int, ledger: Ledger) {
        self.owner = owner
        self.coins = coins
        self.ledger = ledger
    }

    var balance: Int { coins }

    func receive(_ amount: Int, from other: String) async {
        coins += amount
        let number = await ledger.write("\(owner) got \(amount) from \(other)")
        if number % 2 == 0 {
            coins += 1
        }
    }

    func give(_ amount: Int, to other: Purse) async throws -> Int {
        guard amount <= coins else { throw PurseError.short(amount - coins) }
        coins -= amount
        await other.receive(amount, from: owner)
        return coins
    }
}
