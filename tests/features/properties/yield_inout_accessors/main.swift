var holder = ExistentialHolder(
    combined: ConcreteItem(value: 1, tag: 10),
    narrow: ConcreteItem(value: 2, tag: 20),
    triple: ConcreteItem(value: 3, tag: 30),
    optionalCombined: ConcreteItem(value: 4, tag: 40)
)
holder.asSub.value += 5
holder.asCombined.tag += 6
holder.asAliased.value += 7
holder.asPair.value += 8
holder.asOptSub?.tag += 9
print(holder.combined.value, holder.combined.tag)
print(holder.narrow.value, holder.narrow.tag)
print(holder.triple.value, holder.triple.tag)
print(holder.optionalCombined?.value ?? -1, holder.optionalCombined?.tag ?? -1)

var store = GenericStore<IntKey>(stored: 100)
store[AltIntKey.self] += 23
print(store.stored)

var box = IntBox(item: 50)
box.directInt += 12
print(box.item)
