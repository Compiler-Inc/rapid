print(summary(Ring(base: ["a", "b"])), summary(Ring<Int>(base: [])))
print(total(Ring(base: [1, 2, 3])), total(Squares(count: 5)))
print(Array(Squares(count: 4)), Squares(count: 6).last ?? -1, Array(Squares(count: 4).reversed()))
let table = Table(rows: [("x", 3), ("yy", 7)])
print(summary(table), table.map { $0.name }, table.first { $0.size > 3 }?.name ?? "none")
print(both(Books()))
print(Factory().map { $0.id }, Factory().first?.id ?? -1)
for part in Factory() where part.id == 1 { print("found \(part.id)") }
