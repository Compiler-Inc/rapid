let price = PriceHolder(price: 7.25, currency: "crowns")
let named = NamedHolder(value: 31.5, shelf: -2)
named.name = "spare"
print(labels([price, named, Holder(value: 0, shelf: 4)]))
let holders: [Holder<Double>] = [price, named]
for (index, holder) in holders.enumerated() {
    print(holder.replace(with: Double(index) - 0.5), holder.value)
}
print(named.changes, price.label())
let words = CountingHolder(value: "first", shelf: 1)
print(words.replace(with: "second, a good deal longer"), words.value, words.changes, words.label())
print(holders[1] is CountingHolder<Double>, holders[0] is CountingHolder<Double>)
