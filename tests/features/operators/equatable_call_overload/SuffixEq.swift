struct TokenItem: Equatable {
    let code: Int
}

struct TokenList: Equatable, Collection {
    let items: [TokenItem]
    var startIndex: Int { 0 }
    var endIndex: Int { items.count }
    func index(after i: Int) -> Int { i + 1 }
    subscript(i: Int) -> TokenItem { items[i] }
}

func trailingEqual(_ lhs: TokenList, _ rhs: TokenList, count: Int) -> Bool {
    return lhs.suffix(count) == rhs.suffix(count)
}

func trailingNotEqual(_ lhs: TokenList, _ rhs: TokenList, count: Int) -> Bool {
    return lhs.suffix(count) != rhs.suffix(count)
}

func runEquatableCallOverload() -> String {
    let a = TokenList(items: [TokenItem(code: 1), TokenItem(code: 2), TokenItem(code: 3)])
    let b = TokenList(items: [TokenItem(code: 9), TokenItem(code: 2), TokenItem(code: 3)])
    return "\(trailingEqual(a, b, count: 2)) \(trailingEqual(a, b, count: 3)) \(trailingNotEqual(a, b, count: 3))"
}
