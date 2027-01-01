func attempt(_ purse: inout Purse, _ amount: Int) -> String {
    do {
        let left = try purse.take(amount)
        return "left \(left)"
    } catch BankError.locked {
        return "locked"
    } catch BankError.negative {
        return "negative"
    } catch {
        return "other error: \(error)"
    }
}

func takeTwice(_ purse: inout Purse, _ amount: Int) throws -> Int {
    let first = try purse.take(amount)
    let second = try purse.take(amount)
    return first * 100 + second
}
