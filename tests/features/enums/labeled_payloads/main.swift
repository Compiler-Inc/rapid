let payments: [Payment] = [
    .cash(amount: 12.5),
    .card(number: "4-digit", expiresIn: 1),
    .card(number: "other", expiresIn: 300),
    .transfer(from: 81, to: -92, note: nil),
    .transfer(from: 5, to: 6, note: "rent for the month of march"),
    .split(first: 0.75, second: 100),
]
for payment in payments {
    print(receipt(payment), "|", receipt(refund(payment)))
}
