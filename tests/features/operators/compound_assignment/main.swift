var wallet = Wallet(
    main: Money(cents: 100),
    pockets: [Money(cents: 20), Money(cents: -3), Money(cents: 7, edits: 4)],
    owner: "kim"
)
wallet.collect()
print(wallet.main.cents, wallet.main.edits)
for pocket in wallet.pockets {
    print(pocket.cents, pocket.edits)
}
fee(&wallet.main, 24)
print(wallet.main.cents, wallet.main.edits, wallet.owner)
fee(&wallet.pockets[1], -50)
print(wallet.pockets[1].cents, wallet.pockets[1].edits)
