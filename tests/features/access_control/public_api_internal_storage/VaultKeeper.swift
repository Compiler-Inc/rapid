public final class Keeper {
    let vault: Vault
    var guesses: [Int]

    public init(vault: Vault, guesses: [Int]) {
        self.vault = vault
        self.guesses = guesses
    }

    public func tryAll() -> Int? {
        for guess in guesses where vault.open(with: guess) {
            return guess
        }
        return nil
    }

    public func polish(year: Int) {
        for index in vault.coins.indices {
            vault.coins[index].grams -= 0.25
            vault.coins[index].year = Int16(year)
        }
    }
}

public func inventory(of vault: Vault) -> [String] {
    var lines: [String] = []
    for coin in vault.coins {
        lines.append("\(coin.name) \(coin.grams) \(coin.year) \(coin.isHeavy)")
    }
    return lines
}
