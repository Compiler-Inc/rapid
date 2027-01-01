let orders = [
    Order(code: 4, customer: "Mira", quantity: 3, price: 2.25),
    Order(code: -9, customer: "Jon", quantity: 1, price: 5),
    Order(code: 5, customer: nil, quantity: 1, price: 5),
    Order(code: 5, customer: "", quantity: 1, price: 5),
    Order(code: 6, customer: "Ravi", quantity: -2, price: 5),
    Order(code: 7, customer: "Lena", quantity: 2, price: nil),
    Order(code: 8, customer: "Tom", quantity: 0, price: 1.5),
    Order(code: 8, customer: "Eve", quantity: 1, price: -1.5),
]
for order in orders {
    print(validate(order))
}
let ledger = Ledger()
ledger.recordAll(orders)
print(ledger.entries.count, ledger.skipped)
for entry in ledger.entries {
    print(entry)
}
print(average([]) ?? -1, average([4, 9, 20]) ?? -1)
