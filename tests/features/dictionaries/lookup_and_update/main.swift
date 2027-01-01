var stock = filled()
print(stock.listing(), stock.kinds, stock.isEmpty)
print(stock.count(of: "bolt"), stock.count(of: "screw"))
print(stock.remove("nut") ?? -1, stock.remove("nut") ?? -1)
print(stock.replace("bolt", with: 8) ?? -1, stock.replace("cog", with: 9) ?? -1)
print(stock.listing(), Stock().isEmpty)
print(spell("cab"), spell("bed"), separator: ", ")
let numbers = inverted([10: "ten", -4: "minus four", 300: "three hundred"])
for key in numbers.keys.sorted() {
    print(key, numbers[key]!)
}
