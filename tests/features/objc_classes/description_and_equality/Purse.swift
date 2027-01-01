import Foundation

struct Purse {
    var coins: [Coin]

    var distinct: Int {
        return Set(coins).count
    }

    func position(of coin: Coin) -> Int? {
        return coins.firstIndex(of: coin)
    }

    func listed() -> String {
        return coins.map { "\($0)" }.joined(separator: " ")
    }

    func countOccurrences(of coin: Coin) -> Int {
        let bag = NSCountedSet(array: coins)
        return bag.count(for: coin)
    }
}
