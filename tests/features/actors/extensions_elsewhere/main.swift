let vault = Vault()
for line in await Task.detached(operation: { await report(vault) }).value {
    print(line)
}
