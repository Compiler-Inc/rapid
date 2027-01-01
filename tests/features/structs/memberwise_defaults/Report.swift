func summary(of account: Account) -> String {
    return "\(account.id) \(account.owner) \(account.balance) \(account.log.count)"
}

func widened(_ limits: Limits, by n: Int) -> Limits {
    return Limits(low: limits.low - n, high: limits.high + n)
}
