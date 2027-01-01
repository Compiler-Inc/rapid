print(Unit.longest, Unit.all.count, precision)
print(Weight.heavy.grams, Weight.feather.grams, Weight(amount: 2).grams)
print(unit(named: "g")?.factor ?? -1, unit(named: "lb")?.factor ?? -1)
print(defaultUnit.symbol, Weight.feather.unit.symbol)
