let budget = Budget(rent: 700)
print(budget.total().text)
print(addFee(12).text, addFee(12, fee: -30).text)
print(isFree(0), isFree(9), isFree(Money(currency: 1, cents: 0)))
let mixed: [Money] = [1, Money(currency: -4, cents: 55)]
print(mixed.map { $0.text })
print((mixed[1] + 10).text)
