func receipt(_ payment: Payment) -> String {
    switch payment {
    case .cash(let amount) where amount < 0:
        return "cash back \(-amount)"
    case .cash(amount: let amount):
        return "cash \(amount)"
    case .card(number: _, expiresIn: 0):
        return "card expired"
    case let .card(number, expiresIn):
        return "card \(number) \(expiresIn)"
    case .transfer(let from, let to, let note):
        return "transfer \(from)->\(to) \(note ?? "no note")"
    case .split(first: let first, second: let second):
        return "split \(first) \(second)"
    }
}
