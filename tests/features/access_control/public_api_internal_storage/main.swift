let vault = Vault(code: 4711)
let keeper = Keeper(vault: vault, guesses: [1, 22, 4711, 9])
vault.store(Coin(name: "florin", grams: 10.125))
vault.store(Coin(name: "heavy old crown from the harbour", grams: 28))
print(inventory(of: vault), vault.weight)
print(keeper.tryAll() ?? -1, vault.openings)
keeper.polish(year: 2004)
for line in inventory(of: vault) { print(line) }
keeper.guesses = [5]
print(keeper.tryAll() == nil, vault.openings, vault.weight)
