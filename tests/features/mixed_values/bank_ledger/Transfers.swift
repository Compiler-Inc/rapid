enum TransferResult {
    case done(from: Double, to: Double)
    case refused(missing: Double)
}

func transfer(_ amount: Double, from source: inout Ledger, to target: inout Ledger) -> TransferResult {
    let out = Entry(kind: .withdrawal, amount: amount, memo: "to " + target.owner)
    guard source.post(out) else {
        let available = source.balance + (source.limit ?? 0)
        return .refused(missing: amount - available)
    }
    _ = target.post(Entry(kind: .deposit, amount: amount, memo: nil))
    return .done(from: source.balance, to: target.balance)
}

func text(_ result: TransferResult) -> String {
    switch result {
    case let .done(from, to):
        return "done \(from) \(to)"
    case .refused(let missing):
        return "refused, \(missing) short"
    }
}

func totals(_ ledger: Ledger) -> (paidIn: Double, paidOut: Double) {
    let paidIn = ledger[.deposit].reduce(0) { $0 + $1.amount }
    let paidOut = ledger[.withdrawal].reduce(0) { $0 + $1.amount }
    return (paidIn, paidOut)
}
