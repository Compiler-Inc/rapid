func ask<Items: Bag>(_ items: Items) -> [String] where Items.Element == Int {
    let mapped = items.map { $0 + 1 }
    return ["\(items.contains(1))", "\(items.sorted())", items.enumerated(), mapped]
}

func lazily<Items: LazySequenceProtocol>(_ items: Items, _ log: (String) -> Void) -> Int {
    let mapped = items.map { _ in 1 }
    log("made")
    var sum = 0
    for one in mapped { sum += one }
    return sum
}

func reversedItems<Items: BidirectionalCollection>(_ items: Items) -> [Items.Element] {
    let all: [Items.Element] = items.reversed()
    return all
}

func above<Items: RangeReplaceableCollection>(_ items: Items, _ limit: Int) -> Items where Items.Element == Int {
    return items.filter { $0 > limit }
}
