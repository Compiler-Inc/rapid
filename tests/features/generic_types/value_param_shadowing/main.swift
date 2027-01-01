@available(macOS 26, iOS 26, *)
struct Counter<let count: Int> {
    var count: Int
    var items: [Int]

    init(make: (Int) -> Int) {
        self.items = (0..<count).map { i in i < count ? make(i) : -1 }
        self.count = count
    }
}

if #available(macOS 26, iOS 26, *) {
    let c = Counter<3> { $0 * 2 }
    print(c.count, c.items)
}
