struct Bag {
    var values: [Int]
    mutating func find(_ target: Int) -> Int? {
        let match: (Int) -> Bool = { self.values.contains($0) && $0 == target }
        return values.firstIndex(where: match)
    }
}
