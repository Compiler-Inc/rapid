public struct Coin {
    public let name: String
    public internal(set) var grams: Double
    var year: Int16

    public init(name: String, grams: Double) {
        self.name = name
        self.grams = grams
        self.year = 1987
    }

    public var isHeavy: Bool { grams > 10 }
}

public class Vault {
    var coins: [Coin] = []
    public private(set) var openings = 0
    private let code: Int

    public init(code: Int) {
        self.code = code
    }

    public func open(with attempt: Int) -> Bool {
        openings += 1
        return attempt == code
    }

    public func store(_ coin: Coin) {
        coins.append(coin)
    }

    public var weight: Double {
        var total = 0.0
        for coin in coins {
            total += coin.grams
        }
        return total
    }
}
