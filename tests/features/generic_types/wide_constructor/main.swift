let entry = assemble(1, 2, 3, 4, 5, 6, 7, 8, "item", 10)
print(entry.source, entry.payload.label, entry.payload.amount)
let swapped = exchange("next", 11)
print(swapped.label, swapped.amount)
