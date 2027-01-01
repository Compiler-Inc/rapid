struct Budget {
    var food: Money = 45
    var rent: Money
    var extras: [Money] = [3, 8, -2]

    func total() -> Money {
        var sum: Money = 0
        for extra in extras {
            sum = sum + extra
        }
        return sum + food + rent
    }
}

func addFee(_ money: Money, fee: Money = 5) -> Money {
    return money + fee
}

func isFree(_ money: Money) -> Bool {
    return money == 0
}
