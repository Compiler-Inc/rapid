protocol Currency {
    static var symbol: String { get }
    static func rate(for count: Int) -> Int
    var cents: Int { get }
    init(cents: Int)
}

struct Copper: Currency {
    static let symbol = "cu"
    var shiny = true
    var cents: Int

    init(cents: Int) {
        self.cents = cents
    }

    static func rate(for count: Int) -> Int {
        return count * 3
    }
}

final class Silver: Currency {
    static var symbol: String { return "ag" }
    let mint: String
    let cents: Int

    init(cents: Int) {
        self.mint = "old mint"
        self.cents = cents + 1000
    }

    static func rate(for count: Int) -> Int {
        return 70 - count
    }
}
