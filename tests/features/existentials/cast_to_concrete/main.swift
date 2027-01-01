let cash = Cash(amount: 35, coins: -4)
let card = Card(amount: 120, digits: "..9921", limit: nil)
let limited = Card(amount: 60, digits: "..0007", limit: 99.5)
let voucher = Voucher(amount: 15, code: "SPRING")
let all: [any Payment] = [cash, card, limited, voucher]
for payment in all {
    print(explain(payment), "/", voucherCode(payment), "/", payment is Cash)
}
print(refunds(all, part: 8))
print(countInts([4, "4", 40, 4.0, cash, true, -1]))
if let forced = all[2] as? Card {
    print(forced.amount, forced.limit ?? 0)
}
