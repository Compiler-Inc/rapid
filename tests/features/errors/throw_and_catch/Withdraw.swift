enum BankError: Error {
    case locked
    case negative
    case overdrawn
}

struct Purse {
    var coins: Int
    var locked: Bool

    mutating func take(_ amount: Int) throws -> Int {
        if locked { throw BankError.locked }
        guard amount >= 0 else { throw BankError.negative }
        guard amount <= coins else { throw BankError.overdrawn }
        coins -= amount
        return coins
    }
}
