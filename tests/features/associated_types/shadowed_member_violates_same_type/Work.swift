struct Wrapped {
    var items: [Int]
    private var indices: [Int: Int] = [:]
}

extension Wrapped: Collection {
    var isEmpty: Bool { items.isEmpty }
    var startIndex: Int { items.startIndex }
    var endIndex: Int { items.endIndex }
    func index(after i: Int) -> Int { items.index(after: i) }
    subscript(position: Int) -> Int { items[position] }
}

func totalCount<C: Collection>(_ values: C) -> Int {
    var count = 0
    for _ in values.indices { count += 1 }
    return count
}

func checkShadowedIndices() -> Int {
    totalCount(Wrapped(items: [10, 20, 30]))
}
