import Foundation

final class Coin: NSObject {
    let cents: Int
    let mint: String

    init(cents: Int, mint: String) {
        self.cents = cents
        self.mint = mint
    }

    override var description: String {
        return "\(mint):\(cents)"
    }

    override func isEqual(_ object: Any?) -> Bool {
        guard let other = object as? Coin else { return false }
        return cents == other.cents && mint == other.mint
    }

    override var hash: Int {
        return cents * 31 + mint.utf8.count
    }
}
