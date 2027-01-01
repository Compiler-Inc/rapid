print(Copper.symbol, Silver.symbol)
print(quote(Copper.self, count: 11))
print(quote(Silver.self, count: 11))
print(quote(mint(Copper.self, cents: 45)))
print(quote(mint(Silver.self, cents: 45)))
let kinds: [any Currency.Type] = [Silver.self, Copper.self, Silver.self]
for (index, kind) in kinds.enumerated() {
    print(index, quote(kind.init(cents: index * 7)))
}
