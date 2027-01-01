func mint(_ kind: any Currency.Type, cents: Int) -> any Currency {
    return kind.init(cents: cents)
}

func quote(_ kind: any Currency.Type, count: Int) -> String {
    return "\(kind.symbol) \(kind.rate(for: count))"
}

func quote(_ coin: any Currency) -> String {
    let kind = type(of: coin)
    return "\(coin.cents) in \(kind.symbol)"
}
