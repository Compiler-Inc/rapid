func sameShelf(_ first: any Stocked, _ second: any Stocked) -> Bool {
    return first.label == second.label
}

func total(_ items: [any Stocked], in aisle: Aisle) -> Int {
    var sum = 0
    for item in items {
        sum += item.count(in: aisle)
    }
    return sum
}
