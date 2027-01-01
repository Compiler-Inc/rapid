struct Bag {
    var items: [Int]!
    func describe() -> String {
        items.map { $0.description }.joined(separator: ",")
    }
}
print(Bag(items: [1, 2]).describe())
