func explain(_ payment: any Payment) -> String {
    switch payment {
    case let cash as Cash:
        return "cash \(cash.amount) with \(cash.coins) coins"
    case let card as Card where card.limit != nil:
        return "limited card \(card.digits) up to \(card.limit ?? -1)"
    case is Card:
        return "card"
    default:
        return "other \(payment.amount)"
    }
}

func voucherCode(_ payment: any Payment) -> String {
    guard let voucher = payment as? Voucher else {
        return "no code"
    }
    return voucher.code
}

func refunds(_ payments: [any Payment], part: Int) -> [String] {
    var lines: [String] = []
    for payment in payments {
        if let refundable = payment as? any Refundable {
            lines.append(refundable.refund(part))
        }
    }
    return lines
}

func countInts(_ values: [Any]) -> Int {
    return values.reduce(0) { $0 + (($1 as? Int) ?? 0) }
}
