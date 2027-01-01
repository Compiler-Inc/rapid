protocol Payment {
    var amount: Int { get }
}

protocol Refundable {
    func refund(_ part: Int) -> String
}

struct Cash: Payment {
    var amount: Int
    var coins: Int8
}

struct Card: Payment, Refundable {
    var amount: Int
    var digits: String
    var limit: Double?

    func refund(_ part: Int) -> String {
        return "refund \(part) of \(amount) to \(digits)"
    }
}

final class Voucher: Payment {
    let amount: Int
    let code: String

    init(amount: Int, code: String) {
        self.amount = amount
        self.code = code
    }
}
