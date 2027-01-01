var household = Ledger(owner: "household", limit: 50)
var savings = Ledger(owner: "savings")
print(household.post(Entry(kind: .deposit, amount: 120.5, memo: "salary")))
print(text(transfer(150, from: &household, to: &savings)))
print(text(transfer(30, from: &household, to: &savings)))
print(text(transfer(100.25, from: &savings, to: &household)))
print(household.balance, household.lowest, household.entries.count)
print(savings.balance, savings.lowest, savings.limit == nil)
for entry in household.entries {
    print(entry.kind.rawValue, entry.signed, entry.memo ?? "-")
}
let sums = totals(household)
print(sums.paidIn, sums.paidOut)
