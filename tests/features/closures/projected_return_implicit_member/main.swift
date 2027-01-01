let bin = Bin(items: [Cargo(weight: Tally(value: 3)), Cargo(weight: Tally(value: 5))])
print(bin.fallbackWeight().value)
print(bin.totalWeight().value)
print(bin.directWeight().value)
