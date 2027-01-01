func bill(_ items: [Item]) -> Int {
    var total = 0
    for item in items {
        total += item.price
    }
    return total
}
