enum Payment {
    case cash(amount: Double)
    case card(number: String, expiresIn: Int16)
    case transfer(from: Int, to: Int, note: String?)
    case split(first: Double, second: Double)
}

func refund(_ payment: Payment) -> Payment {
    switch payment {
    case .cash(let amount):
        return .cash(amount: -amount)
    case .card(number: let number, expiresIn: let months):
        return .card(number: number, expiresIn: months - 1)
    case let .transfer(from: source, to: target, note: note):
        return .transfer(from: target, to: source, note: note)
    case let .split(first, second):
        return .split(first: -second, second: -first)
    }
}
