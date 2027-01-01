struct Basket {
    var items: [Int]

    var total: Int {
        var sum = 0
        for item in items {
            sum += item
        }
        return sum
    }

    mutating func add(_ item: Int) {
        items.append(item)
    }
}
