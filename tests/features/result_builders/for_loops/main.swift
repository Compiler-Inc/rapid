let times = table(size: 3)
for row in times.rows {
    print(row.label, row.cells)
}
print(times.sum)
let mixed = pairs(["ab", "cde", "f"])
print(mixed.rows.map { $0.label }, mixed.sum)
print(pairs(["alone"]).rows.count)
