let table = census()
for entry in table.entries {
    print(entry.key, entry.value.people, entry.value.river ?? "dry", entry.value.area, entry.hits)
}
print(table["moor"]?.people ?? -1, table["none"]?.people ?? -1)
let ages = grouped([(41, "ann"), (-3, "nobody"), (41, "raj"), (7, "eve"), (41, "li")])
for entry in ages.entries {
    print(entry.key, entry.value, entry.hits)
}
