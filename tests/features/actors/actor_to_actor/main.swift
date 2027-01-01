let ledger = Ledger()
let rosa = Purse(owner: "rosa", coins: 90, ledger: ledger)
let finn = Purse(owner: "finn", coins: 5, ledger: ledger)
print(await trade([20, 65, 40, 3], from: rosa, to: finn))
print(await trade([50], from: finn, to: rosa))
print(await rosa.balance, await finn.balance)
for line in await ledger.all() {
    print(line)
}
